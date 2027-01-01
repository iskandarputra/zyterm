/**
 * @file profile.c
 * @brief Named config profiles stored as tiny INI files.
 *
 * Profiles live in `$XDG_CONFIG_HOME/zyterm/<name>.conf`, falling back
 * to `~/.config/zyterm/<name>.conf`. Only a handful of well-known keys
 * are recognized:
 *
 *   device       = /dev/ttyUSB0
 *   baud         = 115200
 *   data_bits    = 8
 *   parity       = N
 *   stop_bits    = 1
 *   flow         = none
 *   frame        = raw|cobs|slip|hdlc|lenpfx
 *   crc          = none|ccitt|ibm|crc32
 *   log_format   = text|json|raw|candump (only with --can)
 *   reconnect    = true|false
 *   osc52        = true|false
 *   map_out      = none|cr|lf|crlf|cr_crlf|lf_crlf
 *   map_in       = none|cr|lf|crlf|cr_crlf|lf_crlf
 *   theme        = dark|light|mono
 *   watch_beep   = true|false
 *   watch        = <regex>          (repeatable, up to ZT_WATCH_MAX)
 *   macro<n>     = <string>         (n = 1..12, e.g. `macro1 = AT+RST\r`)
 *
 * Unknown keys are ignored on load; save rewrites the full known set.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/ext.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Resolve "$XDG_CONFIG_HOME/zyterm/<name>.conf" (falling back to
 * "$HOME/.config/zyterm/<name>.conf"). Exposed for ext/profile_watch.c. */
void zt_profile_path(const char *name, char *out, size_t cap) {
    const char *xdg  = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (!home || !*home) home = "."; /* e.g. a bare systemd unit or cron job */
    if (xdg && *xdg)
        snprintf(out, cap, "%s/zyterm/%s.conf", xdg, name);
    else
        snprintf(out, cap, "%s/.config/zyterm/%s.conf", home, name);
}

static void profile_path(const char *name, char *out, size_t cap) {
    zt_profile_path(name, out, cap);
}

static void mkparent(const char *path) {
    char tmp[PATH_MAX];
    strncpy(tmp, path, sizeof tmp - 1);
    tmp[sizeof tmp - 1] = 0;
    char *slash         = strrchr(tmp, '/');
    if (!slash) return;
    *slash = 0;
    /* make each parent */
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0700);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s))
        s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = 0;
    return s;
}

/* Names as written in the file, by enum value. NULL for values no file has. */
static const char *const kFrame[ZT_FRAME__COUNT]  = {"raw", "cobs", "slip", "hdlc", "lenpfx"};
static const char *const kCrc[ZT_CRC__COUNT]      = {"none", "ccitt", "ibm", "crc32"};
static const char *const kLog[ZT_LOG_CANDUMP + 1] = {
    [ZT_LOG_TEXT]    = "text",
    [ZT_LOG_JSON]    = "json",
    [ZT_LOG_RAW]     = "raw",
    [ZT_LOG_CANDUMP] = "candump",
};

/* The index of @p v, or 0 (the default) for a word that is not in the table. */
static int name_index(const char *const *names, int n, const char *v) {
    for (int i = 0; i < n; i++)
        if (names[i] && !strcmp(names[i], v)) return i;
    return 0;
}

int profile_load(zt_ctx *c, const char *name) {
    if (!c || !name) return -1;
    char path[PATH_MAX];
    profile_path(name, path, sizeof path);
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    /* Watches are repeatable, so the first `watch =` line of a load pass clears
     * any existing set before appending — otherwise a profile-watch re-load
     * (or a second profile_load) would accumulate duplicates. */
    bool watch_cleared = false;
    char line[512];
    while (fgets(line, sizeof line, fp)) {
        char *p = trim(line);
        if (!*p || *p == '#' || *p == ';') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq     = 0;
        char *k = trim(p), *v = trim(eq + 1);
        if (!strcmp(k, "device")) {
            free((void *)c->serial.device);
            c->serial.device = strdup(v);
        } else if (!strcmp(k, "baud")) {
            /* Out-of-range values keep the current setting, as an unknown key does:
             * baud 0 is the internal "autobaud" sentinel, not a rate. */
            long b = strtol(v, NULL, 10);
            if (b > 0 && b <= 100000000L) c->serial.baud = (unsigned)b;
        } else if (!strcmp(k, "data_bits")) {
            int d = atoi(v);
            if (d >= 5 && d <= 8) c->serial.data_bits = d;
        } else if (!strcmp(k, "parity")) {
            char p0 = (char)tolower((unsigned char)v[0]);
            if (p0 == 'n' || p0 == 'e' || p0 == 'o') c->serial.parity = p0;
        } else if (!strcmp(k, "stop_bits")) {
            int d = atoi(v);
            if (d == 1 || d == 2) c->serial.stop_bits = d;
        } else if (!strcmp(k, "flow"))
            c->serial.flow = !strcmp(v, "rtscts") ? 1 : !strcmp(v, "xonxoff") ? 2 : 0;
        else if (!strcmp(k, "reconnect"))
            c->core.reconnect = !strcmp(v, "true");
        else if (!strcmp(k, "osc52"))
            c->proto.osc52_enabled = !strcmp(v, "true");
        else if (!strcmp(k, "frame")) {
            c->proto.mode = (zt_frame_mode)name_index(kFrame, ZT_FRAME__COUNT, v);
        } else if (!strcmp(k, "crc")) {
            c->proto.crc_mode = (zt_crc_mode)name_index(kCrc, ZT_CRC__COUNT, v);
        } else if (!strcmp(k, "log_format")) {
            c->log.format = (zt_log_format)name_index(kLog, ZT_LOG_CANDUMP + 1, v);
        } else if (!strcmp(k, "map_out")) {
            (void)eol_parse(v, &c->proto.map_out);
        } else if (!strcmp(k, "map_in")) {
            (void)eol_parse(v, &c->proto.map_in);
        } else if (!strcmp(k, "theme")) {
            zt_theme t;
            if (theme_parse(v, &t)) theme_set(c, t);
        } else if (!strcmp(k, "watch_beep")) {
            c->log.watch_beep = !strcmp(v, "true");
        } else if (!strcmp(k, "watch")) {
            if (!watch_cleared) {
                for (int i = 0; i < c->log.watch_count; i++) {
                    free(c->log.watch[i]);
                    c->log.watch[i] = NULL;
                }
                c->log.watch_count = 0;
                watch_cleared      = true;
            }
            if (*v && c->log.watch_count < ZT_WATCH_MAX)
                c->log.watch[c->log.watch_count++] = strdup(v);
        } else if (!strncmp(k, "macro", 5) && isdigit((unsigned char)k[5])) {
            int n = atoi(k + 5);
            if (n >= 1 && n <= ZT_MACRO_COUNT) {
                free(c->ext.macros[n - 1]);
                c->ext.macros[n - 1] = strdup(v);
            }
        }
    }
    fclose(fp);
    log_notice(c, "profile loaded: %s", name);
    return 0;
}

int profile_save(zt_ctx *c, const char *name) {
    if (!c || !name) return -1;
    char path[PATH_MAX];
    profile_path(name, path, sizeof path);
    mkparent(path);
    /* Into a new file that then takes the name, so a full disk or a crash can't
     * leave half a profile. A link, as dotfile managers make, keeps pointing to
     * its file. */
    char real[PATH_MAX], tmp[PATH_MAX + 8];
    if (realpath(path, real)) snprintf(path, sizeof path, "%s", real);
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int   fd = mkstemp(tmp);
    FILE *fp = fd < 0 ? NULL : fdopen(fd, "w");
    if (!fp) {
        if (fd >= 0) close(fd);
        return -1;
    }
    fprintf(fp, "# zyterm profile: %s\n", name);
    if (c->serial.device) fprintf(fp, "device = %s\n", c->serial.device);
    fprintf(fp, "baud = %u\n", c->serial.baud);
    fprintf(fp, "data_bits = %d\n", c->serial.data_bits);
    fprintf(fp, "parity = %c\n", c->serial.parity);
    fprintf(fp, "stop_bits = %d\n", c->serial.stop_bits);
    fprintf(fp, "flow = %s\n",
            c->serial.flow == 1   ? "rtscts"
            : c->serial.flow == 2 ? "xonxoff"
                                  : "none");
    fprintf(fp, "reconnect = %s\n", c->core.reconnect ? "true" : "false");
    fprintf(fp, "osc52 = %s\n", c->proto.osc52_enabled ? "true" : "false");
    fprintf(fp, "frame = %s\n", kFrame[c->proto.mode]);
    fprintf(fp, "crc = %s\n", kCrc[c->proto.crc_mode]);
    fprintf(fp, "log_format = %s\n", kLog[c->log.format]);
    fprintf(fp, "map_out = %s\n", eol_name(c->proto.map_out));
    fprintf(fp, "map_in = %s\n", eol_name(c->proto.map_in));
    fprintf(fp, "theme = %s\n", theme_name(c->tui.theme));
    fprintf(fp, "watch_beep = %s\n", c->log.watch_beep ? "true" : "false");
    /* --watch patterns (repeatable) and F1..F12 macros. Both are single-line
     * (macros store literal \r/\n/\xNN escapes, resolved at fire time), so they
     * round-trip through the INI value verbatim. */
    for (int i = 0; i < c->log.watch_count; i++)
        if (c->log.watch[i]) fprintf(fp, "watch = %s\n", c->log.watch[i]);
    for (int i = 0; i < ZT_MACRO_COUNT; i++)
        if (c->ext.macros[i]) fprintf(fp, "macro%d = %s\n", i + 1, c->ext.macros[i]);
    /* Buffered writes report a full disk only here. */
    bool bad = ferror(fp) != 0;
    if (fclose(fp) != 0 || bad || rename(tmp, path) != 0) {
        int e = errno;
        unlink(tmp);
        errno = e;
        return -1;
    }
    log_notice(c, "profile saved: %s", name);
    return 0;
}
