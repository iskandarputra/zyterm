/**
 * @file test_ports.c
 * @brief The list of ports, read from a made-up /sys/class/tty and /dev, and the
 *        dialog of the real binary that offers them.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include "test_pty.h"

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_pass, g_fail;
#define ASSERT(cond, msg)                                                                      \
    do {                                                                                       \
        if (cond) {                                                                            \
            g_pass++;                                                                          \
        } else {                                                                               \
            g_fail++;                                                                          \
            fprintf(stderr, "  FAIL  %s (%s:%d)\n", (msg), __FILE__, __LINE__);                \
        }                                                                                      \
    } while (0)

static char g_dir[] = "/tmp/zt_ports_XXXXXX";

static void sh(const char *cmd) {
    char line[1024];
    snprintf(line, sizeof line, "cd %s && %s", g_dir, cmd);
    ASSERT(system(line) == 0, cmd);
}

static void put(const char *path, const char *text) {
    char full[512];
    snprintf(full, sizeof full, "%s/%s", g_dir, path);
    FILE *fp = fopen(full, "w");
    ASSERT(fp != NULL, path);
    if (!fp) return;
    fputs(text, fp);
    fclose(fp);
}

/* One adapter as the kernel shows it: the port hangs under an interface, which
 * hangs under the USB device. NULL leaves an attribute out. */
static void adapter(const char *tty, const char *socket, const char *iface, const char *vid,
                    const char *pid, const char *maker, const char *product,
                    const char *serial) {
    char cmd[512], path[256];
    snprintf(cmd, sizeof cmd,
             "mkdir -p devices/%s/%s:1.%s/%s class/%s && touch dev/%s && "
             "ln -s ../../devices/%s/%s:1.%s/%s class/%s/device",
             socket, socket, iface, tty, tty, tty, socket, socket, iface, tty, tty);
    sh(cmd);
    snprintf(path, sizeof path, "devices/%s/%s:1.%s/bInterfaceNumber", socket, socket, iface);
    put(path, iface[0] == '0' ? "00\n" : "01\n");
    const char *name[] = {"idVendor", "idProduct", "manufacturer", "product", "serial"};
    const char *text[] = {vid, pid, maker, product, serial};
    for (int i = 0; i < 5; i++) {
        if (!text[i]) continue;
        snprintf(path, sizeof path, "devices/%s/%s", socket, name[i]);
        put(path, text[i]);
    }
}

static void test_list(void) {
    sh("mkdir -p dev class devices");
    /* A CH340 has no serial number, a CP2102 often has the same one as the next. */
    adapter("ttyUSB10", "1-4", "0", "1a86\n", "7523\n", NULL, "USB Serial\n", NULL);
    adapter("ttyUSB9", "1-3.2", "0", "10c4\n", "ea60\n", "Silicon Labs\n",
            "CP2102 USB to UART Bridge Controller\n", "0001\n");
    /* Two ports in one adapter, and a product name that repeats the maker's. */
    adapter("ttyUSB0", "1-2", "0", "0403\n", "6010\n", "FTDI\n", "FTDI Dual RS232\n", "FT1\n");
    adapter("ttyUSB1", "1-2", "1", "0403\n", "6010\n", "FTDI\n", "FTDI Dual RS232\n", "FT1\n");
    /* A device that tries to draw on the screen and to leave its folder. */
    adapter("ttyACM0", "1-5", "0", "dead\n", "beef\n", "\033]0;owned\007", "\033[2JHi\xc2\x9b",
            "../../../etc/x\n");
    /* A real port on the board, one that is only reserved, and a console. */
    sh("mkdir -p class/ttyS0/device class/ttyS1/device class/tty0 && "
       "touch dev/ttyS0 dev/ttyS1 dev/tty0 && echo 4 > class/ttyS0/type && "
       "echo 0 > class/ttyS1/type");
    /* Listed by the kernel, but its device file is not there yet. */
    sh("mkdir -p class/ttyUSB3/device");

    char sys[64], dev[64], t[300];
    snprintf(sys, sizeof sys, "%s/class", g_dir);
    snprintf(dev, sizeof dev, "%s/dev", g_dir);
    port_set_roots(sys, dev);
    zt_port p[16];
    int     n = port_list(p, 16);
    ASSERT(n == 6, "six ports: reserved, console and unfinished ones are left out");
    const char *order[] = {"ttyACM0", "ttyUSB0", "ttyUSB1", "ttyUSB9", "ttyUSB10", "ttyS0"};
    for (int i = 0; i < n && i < 6; i++)
        ASSERT(!strcmp(strrchr(p[i].path, '/') + 1, order[i]), order[i]);
    if (n != 6) return;

    ASSERT(!strcmp(port_title(&p[3], t, sizeof t),
                   "CP2102 USB to UART Bridge Controller, Silicon Labs  #0001"),
           t);
    ASSERT(!strcmp(port_title(&p[4], t, sizeof t), "USB Serial"), t);
    ASSERT(!strcmp(port_title(&p[2], t, sizeof t), "FTDI Dual RS232, port 1  #FT1"), t);
    ASSERT(!strcmp(port_title(&p[5], t, sizeof t), ""), t);
    ASSERT(p[3].vid == 0x10c4 && p[3].pid == 0xea60 && p[3].iface == 0, "ids");
    ASSERT(!strcmp(p[3].socket, "1-3.2") && !strcmp(p[4].socket, "1-4"), "socket");
    ASSERT(p[2].iface == 1 && p[5].iface == -1 && p[5].vid == 0, "interface");
    port_title(&p[0], t, sizeof t);
    bool clean = true;
    for (const char *s = t; *s; s++)
        if (*s < 0x20 || *s > 0x7E) clean = false;
    ASSERT(clean && strstr(t, "?[2JHi"), "control characters from the device are gone");

    if (geteuid() != 0) {
        sh("chmod 0 dev/ttyUSB9");
        port_list(p, 16);
        ASSERT(!p[3].usable && p[4].usable, "a port without permission is marked");
    }

    /* A link to a port, as in /dev/serial/by-id, is described like the port. */
    sh("ln -s ttyUSB0 dev/by-id-ftdi");
    char link[96];
    snprintf(link, sizeof link, "%s/by-id-ftdi", dev);
    port_describe(link, &p[0]);
    ASSERT(!strcmp(p[0].path, link) && !strcmp(p[0].serial, "FT1"), "link");
    port_describe("/nowhere/at/all", &p[0]);
    ASSERT(p[0].vid == 0 && !p[0].usable, "a path that does not exist");

    ASSERT(port_list(p, 2) == 2, "a full list stops");
    ASSERT(port_match_vid_pid(link, 0, 0) == 1, "matching still works");
    port_set_roots(NULL, NULL);
}

/* The real binary without a port: the list in a terminal, the help elsewhere. */
static void test_start(void) {
    const char *cand[] = {"../zyterm", "./zyterm"};
    const char *bin    = NULL;
    for (int i = 0; i < 2 && !bin; i++) {
        struct stat st;
        if (stat(cand[i], &st) == 0 && S_ISREG(st.st_mode)) bin = cand[i];
    }
    if (!bin) return;
    for (int key = 0; key < 2; key++) {
        int            m;
        struct winsize ws  = {.ws_row = 24, .ws_col = 80};
        pid_t          pid = forkpty(&m, NULL, NULL, &ws);
        if (pid == 0) {
            setenv("TERM", "xterm-256color", 1);
            execl(bin, bin, (char *)NULL);
            _exit(127);
        }
        static char seen[1 << 16];
        size_t      n    = 0;
        bool        sent = false;
        int         st   = -1;
        for (int i = 0; i < 100; i++) {
            struct pollfd p = {.fd = m, .events = POLLIN};
            if (poll(&p, 1, 50) > 0) {
                ssize_t r = read(m, seen + n, sizeof seen - 1 - n);
                if (r > 0)
                    n += (size_t)r;
                else
                    usleep(20000); /* closed: the process is about to end */
            }
            seen[n] = '\0';
            if (!sent && strstr(seen, "choose a port") && strstr(seen, "esc quit"))
                sent = write(m, key ? "\x03" : "\x1b", 1) == 1;
            if (waitpid(pid, &st, WNOHANG) == pid) break;
            st = -1;
        }
        ASSERT(sent, "plain zyterm shows the list");
        ASSERT(st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0, "Esc and Ctrl+C leave it");
        if (st == -1) {
            kill(pid, SIGKILL);
            waitpid(pid, NULL, 0);
        }
        close(m);
    }
    char cmd[256];
    snprintf(cmd, sizeof cmd, "%s </dev/null 2>&1 | grep -q USAGE", bin);
    ASSERT(system(cmd) == 0, "without a terminal it prints the help");
    snprintf(cmd, sizeof cmd, "%s --list >/dev/null 2>&1", bin);
    ASSERT(system(cmd) == 0, "--list");
}

int main(void) {
    ASSERT(mkdtemp(g_dir) != NULL, "temp dir");
#if defined(__linux__)
    test_list();
#else
    (void)adapter;
    (void)test_list;
#endif
    test_start();
    char cmd[64];
    snprintf(cmd, sizeof cmd, "rm -rf %s", g_dir);
    ASSERT(system(cmd) == 0, "clean up");
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
