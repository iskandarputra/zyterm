/**
 * @file port_discover.c
 * @brief USB-serial port discovery and re-discovery for hot-plug.
 *
 * Implements `--port-glob` and `--match-vid-pid`. Walks `/sys/class/tty/<name>`
 * to find the USB ancestor, reads `idVendor` / `idProduct` and checks them
 * against user-supplied filters.
 *
 * The classic minicom workflow on Linux falls apart the moment a USB-serial
 * adapter re-enumerates as a different `/dev/ttyUSBn` after a replug. Udev
 * rules can fix it but they're per-host configuration most users never set
 * up. zyterm solves this directly: the originally-supplied path is a hint;
 * on every reconnect the discovery hints are re-evaluated so the same
 * physical adapter gets reattached even if the kernel renamed it.
 *
 * Pure POSIX + sysfs — no libudev dependency. If a future build needs
 * libudev (for richer attribute matching) it can be `dlopen`-loaded the
 * same way `clipboard.c` loads libxcb.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/serial.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Where the system describes its ports. Only tests change these. */
static const char *s_sys = "/sys/class/tty";
static const char *s_dev = "/dev";

void               port_set_roots(const char *sys, const char *dev) {
    s_sys = sys ? sys : "/sys/class/tty";
    s_dev = dev ? dev : "/dev";
}

/* ── sysfs reader ─────────────────────────────────────────────────────── */

/** Read a single hex u16 from a sysfs attribute file. Returns 0 on failure. */
static uint16_t read_sysfs_hex(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char    buf[16] = {0};
    ssize_t n       = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    return (uint16_t)strtoul(buf, NULL, 16);
}

/** Read a text attribute. The text comes from the device, and it goes to the
 *  terminal and into file names: only printable ASCII gets through. */
static void read_sysfs_text(const char *dir, const char *name, char *out, size_t cap) {
    char path[PATH_MAX];
    out[0] = '\0';
    if ((size_t)snprintf(path, sizeof path, "%s/%s", dir, name) >= sizeof path) return;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, out, cap - 1);
    close(fd);
    while (n > 0 && isspace((unsigned char)out[n - 1]))
        n--;
    out[n > 0 ? n : 0] = '\0';
    for (char *p = out; *p; p++)
        if (*p < 0x20 || *p > 0x7E) *p = '?';
}

/** Resolve `/sys/class/tty/<name>/device` to a canonical path and walk
 *  upward until a directory containing both `idVendor` and `idProduct`
 *  is found (the USB device node). Writes the directory into @c out and
 *  returns 0, or -1 if no such ancestor exists. */
static int find_usb_ancestor(const char *device_path, char *out, size_t out_cap) {
    /* /dev/ttyUSB0 → /sys/class/tty/ttyUSB0/device → readlink to absolute */
    const char *base = strrchr(device_path, '/');
    base             = base ? base + 1 : device_path;

    char link[PATH_MAX];
    int  k = snprintf(link, sizeof link, "%s/%s/device", s_sys, base);
    if (k < 0 || (size_t)k >= sizeof link) return -1;

    char real[PATH_MAX];
    if (!realpath(link, real)) return -1;

    /* Walk upward — at most 8 levels — looking for idVendor/idProduct. */
    for (int hops = 0; hops < 8; hops++) {
        char probe[PATH_MAX];
        if ((size_t)snprintf(probe, sizeof probe, "%s/idVendor", real) >= sizeof probe)
            return -1;
        if (access(probe, R_OK) == 0) {
            if ((size_t)snprintf(out, out_cap, "%s", real) >= out_cap) return -1;
            return 0;
        }
        char *slash = strrchr(real, '/');
        if (!slash || slash == real) return -1;
        *slash = '\0';
    }
    return -1;
}

int port_match_vid_pid(const char *device_path, uint16_t vid, uint16_t pid) {
    if (!device_path) return -1;
    if (!vid && !pid) return 1; /* nothing to match → trivially OK */

    char usb_dir[PATH_MAX];
    if (find_usb_ancestor(device_path, usb_dir, sizeof usb_dir) < 0) return -1;

    char vpath[PATH_MAX], ppath[PATH_MAX];
    if ((size_t)snprintf(vpath, sizeof vpath, "%s/idVendor", usb_dir) >= sizeof vpath)
        return -1;
    if ((size_t)snprintf(ppath, sizeof ppath, "%s/idProduct", usb_dir) >= sizeof ppath)
        return -1;

    uint16_t got_vid = read_sysfs_hex(vpath);
    uint16_t got_pid = read_sysfs_hex(ppath);

    if (vid && got_vid != vid) return 0;
    if (pid && got_pid != pid) return 0;
    return 1;
}

/* ── glob-based discovery ─────────────────────────────────────────────── */

char *port_discover(const char *glob_pat, uint16_t vid, uint16_t pid) {
    /* If the caller has no glob, fall back to the conventional candidates. */
    static const char *DEFAULTS[] = {
        "/dev/ttyUSB*",
        "/dev/ttyACM*",
        "/dev/serial/by-id/*",
        NULL,
    };
    const char *patterns[2] = {NULL, NULL};
    int         npat        = 0;
    if (glob_pat && *glob_pat) {
        patterns[npat++] = glob_pat;
    } else if (vid || pid) {
        /* No glob, but we have VID/PID — sweep all conventional paths. */
        for (int i = 0; DEFAULTS[i]; i++) {
            glob_t gb = {0};
            int    gr = glob(DEFAULTS[i], 0, NULL, &gb);
            if (gr == 0) {
                for (size_t j = 0; j < gb.gl_pathc; j++) {
                    if (port_match_vid_pid(gb.gl_pathv[j], vid, pid) == 1) {
                        char *out = strdup(gb.gl_pathv[j]);
                        globfree(&gb);
                        return out;
                    }
                }
            }
            globfree(&gb);
        }
        return NULL;
    } else {
        return NULL; /* nothing to look for */
    }

    glob_t gb = {0};
    int    gr = glob(patterns[0], 0, NULL, &gb);
    if (gr != 0) {
        globfree(&gb);
        return NULL;
    }

    char *winner = NULL;
    for (size_t j = 0; j < gb.gl_pathc; j++) {
        if (vid || pid) {
            if (port_match_vid_pid(gb.gl_pathv[j], vid, pid) != 1) continue;
        }
        winner = strdup(gb.gl_pathv[j]);
        break;
    }
    globfree(&gb);
    return winner;
}

/* ── the list of ports ────────────────────────────────────────────────── */

void port_describe(const char *path, zt_port *p) {
    memset(p, 0, sizeof *p);
    snprintf(p->path, sizeof p->path, "%s", path);
    p->usable = access(path, R_OK | W_OK) == 0;
    p->iface  = -1;

    /* /dev/serial/by-id/... is a link to the port the system describes. */
    char        real[PATH_MAX], usb[PATH_MAX], hex[8];
    const char *dev = realpath(path, real) ? real : path;
    if (find_usb_ancestor(dev, usb, sizeof usb) != 0) return;
    read_sysfs_text(usb, "product", p->product, sizeof p->product);
    read_sysfs_text(usb, "manufacturer", p->maker, sizeof p->maker);
    read_sysfs_text(usb, "serial", p->serial, sizeof p->serial);
    read_sysfs_text(usb, "idVendor", hex, sizeof hex);
    p->vid = (uint16_t)strtoul(hex, NULL, 16);
    read_sysfs_text(usb, "idProduct", hex, sizeof hex);
    p->pid            = (uint16_t)strtoul(hex, NULL, 16);
    const char *where = strrchr(usb, '/');
    snprintf(p->socket, sizeof p->socket, "%.31s", where ? where + 1 : usb);

    /* An adapter with several ports has one USB interface for each. It is a
     * folder between the port and the adapter. */
    char link[PATH_MAX], dir[PATH_MAX];
    dev = strrchr(dev, '/') ? strrchr(dev, '/') + 1 : dev;
    if ((size_t)snprintf(link, sizeof link, "%s/%s/device", s_sys, dev) >= sizeof link ||
        !realpath(link, dir))
        return;
    while (strlen(dir) > strlen(usb)) {
        read_sysfs_text(dir, "bInterfaceNumber", hex, sizeof hex);
        if (hex[0]) {
            p->iface = (int)strtol(hex, NULL, 16);
            break;
        }
        *strrchr(dir, '/') = '\0';
    }
}

#if defined(__linux__)
/* Is there hardware behind this entry? The kernel lists consoles and 32 legacy
 * ports that do not exist; those have no device, or the type "unknown". */
static bool is_port(const char *name) {
    char dir[PATH_MAX], type[8];
    if ((size_t)snprintf(dir, sizeof dir, "%s/%s/device", s_sys, name) >= sizeof dir ||
        access(dir, F_OK) != 0)
        return false;
    *strrchr(dir, '/') = '\0';
    read_sysfs_text(dir, "type", type, sizeof type);
    return strcmp(type, "0") != 0;
}
#endif

/* USB adapters first, then by name, with ttyUSB10 after ttyUSB9. */
static int by_name(const void *pa, const void *pb) {
    const zt_port *a = pa, *b = pb;
    if (!a->vid != !b->vid) return a->vid ? -1 : 1;
    size_t la = strlen(a->path), lb = strlen(b->path);
    size_t da = la, db = lb;
    while (da && isdigit((unsigned char)a->path[da - 1]))
        da--;
    while (db && isdigit((unsigned char)b->path[db - 1]))
        db--;
    if (da == db && !strncmp(a->path, b->path, da) && la != lb) return la < lb ? -1 : 1;
    return strcmp(a->path, b->path);
}

int port_list(zt_port *out, int max) {
    char path[PATH_MAX];
    int  n = 0;
#if defined(__linux__)
    DIR *d = opendir(s_sys);
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d)) && n < max;) {
        if (e->d_name[0] == '.' || !is_port(e->d_name)) continue;
        if ((size_t)snprintf(path, sizeof path, "%s/%s", s_dev, e->d_name) >= sizeof path ||
            access(path, F_OK) != 0)
            continue;
        port_describe(path, &out[n++]);
    }
    closedir(d);
#else
    /* The names tell the adapter and often its serial number. More than that is
     * only available through IOKit, which zyterm does not link. */
    glob_t g = {0};
    snprintf(path, sizeof path, "%s/cu.*", s_dev);
    if (glob(path, 0, NULL, &g) == 0)
        for (size_t i = 0; i < g.gl_pathc && n < max; i++) {
            const char *p = g.gl_pathv[i];
            if (strstr(p, "Bluetooth") || strstr(p, "debug-console") || strstr(p, "wlan-debug"))
                continue;
            port_describe(p, &out[n++]);
        }
    globfree(&g);
#endif
    qsort(out, (size_t)n, sizeof *out, by_name);
    return n;
}

const char *port_title(const zt_port *p, char *buf, size_t cap) {
    int n = snprintf(buf, cap, "%s", p->product[0] ? p->product : p->vid ? "USB adapter" : "");
    if (p->maker[0] && !strstr(p->product, p->maker) && n >= 0 && (size_t)n < cap)
        n += snprintf(buf + n, cap - (size_t)n, ", %s", p->maker);
    if (p->iface > 0 && n >= 0 && (size_t)n < cap)
        n += snprintf(buf + n, cap - (size_t)n, ", port %d", p->iface);
    if (p->serial[0] && n >= 0 && (size_t)n < cap)
        snprintf(buf + n, cap - (size_t)n, "  #%s", p->serial);
    return buf;
}

/* ── re-resolve current device path ───────────────────────────────────── */

int port_rediscover(zt_ctx *c) {
    if (!c) return -1;
    if (!c->serial.port_glob && !c->serial.match_vid && !c->serial.match_pid)
        return 0; /* no discovery hints → caller keeps current path */

    char *found = port_discover(c->serial.port_glob, c->serial.match_vid, c->serial.match_pid);
    if (!found) return -1;

    if (c->serial.device && !strcmp(c->serial.device, found)) {
        free(found);
        return 0;
    }
    free((void *)c->serial.device);
    c->serial.device = found;
    return 1;
}
