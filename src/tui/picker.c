/**
 * @file picker.c
 * @brief The list of serial ports: `zyterm` without a port, and `--list`.
 *
 * Runs before the main loop, so it has a small loop of its own. The list is read
 * again twice a second: an adapter appears when it is plugged in, which is also how
 * to find out which of several it is.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/tui.h"

#include <errno.h>
#include <grp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_PORTS  64
#define REFRESH_MS 500

/* Shown for a port that says nothing about itself. On macOS that is all of them. */
#if defined(__linux__)
#define PLAIN_PORT "built-in port"
#else
#define PLAIN_PORT "serial port"
#endif

typedef struct {
    zt_port ports[MAX_PORTS];
    bool    fresh[MAX_PORTS]; /* plugged in while the list is open */
    int     n, sel;
    bool    moved; /* the operator chose a row: a new port must not take over */
} picker;

static int find_port(const zt_port *ports, int n, const char *path) {
    for (int i = 0; i < n; i++)
        if (!strcmp(ports[i].path, path)) return i;
    return -1;
}

/* Read the ports again; true if something changed. */
static bool refresh(picker *k, bool first) {
    static zt_port next[MAX_PORTS];
    bool           fresh[MAX_PORTS] = {0};
    memset(next, 0, sizeof next);
    int  n = port_list(next, MAX_PORTS), newest = -1;
    bool changed = n != k->n;
    for (int i = 0; i < n; i++) {
        int old = find_port(k->ports, k->n, next[i].path);
        if (old < 0 && !first) {
            fresh[i] = true;
            newest   = i;
        } else if (old >= 0)
            fresh[i] = k->fresh[old];
        if (old != i || memcmp(&next[i], &k->ports[i], sizeof next[i]) != 0) changed = true;
    }
    int sel = k->n ? find_port(next, n, k->ports[k->sel].path) : -1;
    if (sel < 0) { /* unplugged: what the operator chose is gone */
        sel      = 0;
        k->moved = false;
    }
    if (newest >= 0 && !k->moved) sel = newest;
    memcpy(k->ports, next, sizeof next);
    memcpy(k->fresh, fresh, sizeof fresh);
    k->n   = n;
    k->sel = sel;
    return changed;
}

static void draw(zt_ctx *c, const picker *k) {
    zt_row rows[MAX_PORTS + 3];
    char   key[MAX_PORTS][16], value[MAX_PORTS][256], fix[160];
    int    m = 0, show = c->tui.rows - 11;
    if (show < 1) show = 1;
    int from = k->sel >= show ? k->sel - show + 1 : 0;
    for (int i = from; i < k->n && i < from + show; i++) {
        char title[224];
        snprintf(key[i], sizeof key[i], "%s%s", i == k->sel ? "\xe2\x80\xba " : "  ",
                 i < 9 ? (char[]){(char)('1' + i), 0} : " ");
        port_title(&k->ports[i], title, sizeof title);
        snprintf(value[i], sizeof value[i], "%s%s%s", k->fresh[i] ? "new  " : "",
                 title[0] ? title : PLAIN_PORT, k->ports[i].usable ? "" : "  (no permission)");
        rows[m++] = (zt_row){.key = key[i], .label = k->ports[i].path, .value = value[i]};
    }
    if (k->n == 0) {
        rows[m++] = (zt_row){.label = "no serial ports yet"};
        rows[m++] = (zt_row){.label = "plug in an adapter and it appears here"};
    } else if (!k->ports[k->sel].usable) {
        struct stat   st;
        struct group *g = stat(k->ports[k->sel].path, &st) == 0 ? getgrgid(st.st_gid) : NULL;
        snprintf(fix, sizeof fix, "sudo usermod -aG %s $USER, then log in again",
                 g ? g->gr_name : "dialout");
        rows[m++] = (zt_row){.label = "to get permission", .heading = true};
        rows[m++] = (zt_row){.label = fix};
    }
    ob_cstr("\033[2J");
    c->tui.dialog_page = 0;
    draw_dialog(c, "choose a port", rows, m, 1, 58,
                k->n ? "enter connect   \xe2\x86\x91\xe2\x86\x93 choose   esc quit"
                     : "esc quit");
    ob_flush();
}

/* 1: take the selected port, -1: quit, 0: go on. */
static int on_key(picker *k, const char *b, size_t n) {
    if (n >= 3 && b[0] == 0x1B && (b[1] == '[' || b[1] == 'O')) {
        if (b[2] == 'A' && k->sel > 0) k->sel--;
        if (b[2] == 'B' && k->sel + 1 < k->n) k->sel++;
        k->moved = true;
        return 0;
    }
    switch (b[0]) {
    case '\r':
    case '\n': return k->n ? 1 : 0;
    case 0x1B:
    case 0x03:
    case 0x04:
    case 'q': return -1;
    case 'k':
        if (k->sel > 0) k->sel--;
        k->moved = true;
        return 0;
    case 'j':
        if (k->sel + 1 < k->n) k->sel++;
        k->moved = true;
        return 0;
    default:
        if (b[0] >= '1' && b[0] <= '9' && b[0] - '1' < k->n) {
            k->sel = b[0] - '1';
            return 1;
        }
        return 0;
    }
}

char *port_pick(zt_ctx *c) {
    picker *k = calloc(1, sizeof *k);
    if (!k) return NULL;
    (void)refresh(k, true);
    setup_stdin_raw();
    (void)zt_write_cstr(STDOUT_FILENO, "\033[?1049h");
    zt_g_ui_active = true;

    int  rc = 0, rows = 0, cols = 0;
    bool dirty = true;
    while (rc == 0 && !zt_g_quit) {
        query_winsize(c);
        if (dirty || rows != c->tui.rows || cols != c->tui.cols) draw(c, k);
        rows            = c->tui.rows;
        cols            = c->tui.cols;
        struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
        int           r = zt_poll(&p, 1, REFRESH_MS);
        dirty           = false;
        if (r < 0 && errno != EINTR) break;
        if (r > 0) {
            char    b[32];
            ssize_t n = read(STDIN_FILENO, b, sizeof b);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) break;
            if (n == 1 && b[0] == 0x1B && zt_poll(&p, 1, 50) > 0) { /* a split arrow key */
                ssize_t more = read(STDIN_FILENO, b + 1, sizeof b - 1);
                if (more > 0) n += more;
            }
            if (n > 0) rc = on_key(k, b, (size_t)n);
            dirty = true;
        }
        if (rc == 0 && refresh(k, false)) dirty = true;
    }
    restore_terminal();
    c->tui.popup_active = false;
    char *path          = rc > 0 ? strdup(k->ports[k->sel].path) : NULL;
    free(k);
    return path;
}

int port_print_list(void) {
    static zt_port ports[MAX_PORTS];
    int            n = port_list(ports, MAX_PORTS);
    if (!n) fprintf(stderr, "zyterm: no serial ports\n");
    for (int i = 0; i < n; i++) {
        const zt_port *p      = &ports[i];
        char           id[16] = "";
        if (p->vid) snprintf(id, sizeof id, "%04x:%04x", p->vid, p->pid);
        /* Tabs, and every column always there, for scripts. */
        printf("%s\t%s\t%s\t%s\t%s\n", p->path, id, p->product, p->maker, p->serial);
    }
    return 0;
}
