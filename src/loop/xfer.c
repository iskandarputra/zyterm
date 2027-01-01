/**
 * @file xfer.c
 * @brief Runs a file transfer: waiting, progress, cancelling, the Ctrl+A u / U
 *        prompts and the --send / --receive mode.
 *
 * The protocols are in proto/xmodem.c. They call back into xfer_wait() for every
 * wait, and that serves everything the main loop would.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PROGRESS_MS 100

static struct timespec s_start, s_drawn; /* of the transfer that is running */

static double          since(const struct timespec *t0) {
    struct timespec t;
    now(&t);
    return ts_diff_sec(&t, t0);
}

static void show_progress(zt_ctx *c) {
    if (c->xfer.done == 0) now(&s_start); /* waiting is not part of the speed */
    if (c->xfer.text && zt_g_ui_active) { /* the status bar says it, and the device talks */
        paint_if_due(c);
        ob_flush();
        return;
    }
    if (since(&s_drawn) * 1000.0 < PROGRESS_MS) return;
    now(&s_drawn);
    if (zt_g_ui_active) {
        draw_hud(c);
        draw_xfer_progress(c, since(&s_start));
        ob_flush();
    } else if (isatty(STDERR_FILENO)) {
        char done[32];
        fmt_bytes(c->xfer.done, done, sizeof done);
        if (c->xfer.total)
            fprintf(stderr, "\r%s  %s  %d%% ", c->xfer.name, done,
                    (int)(c->xfer.done * 100 / c->xfer.total));
        else
            fprintf(stderr, "\r%s  %s ", c->xfer.name, done);
    }
}

/* Esc and Ctrl+C cancel. Other keys are dropped: typing into a running transfer
 * would damage it. An escape sequence (arrow, mouse) is not the Esc key. */
static void read_keys(zt_ctx *c, short revents) {
    unsigned char b[256];
    if (!revents) return;
    ssize_t n = revents & POLLIN ? read(STDIN_FILENO, b, sizeof b) : 0;
    if (n < 0) return;
    if (n == 0) { /* the terminal is gone */
        keys_gone(c);
        return;
    }
    if ((n == 1 && b[0] == 0x1B) || memchr(b, 0x03, (size_t)n)) c->xfer.cancel = true;
}

static int xfer_wait(zt_ctx *c, struct pollfd *p, size_t n, int ms) {
    struct timespec t0;
    now(&t0);
    for (;;) {
        if (c->xfer.cancel || zt_g_quit) return -1;
        struct pollfd all[40];
        size_t        k = 0;
        for (; k < n; k++)
            all[k] = p[k];
        all[k++] = (struct pollfd){.fd = zt_g_ui_active ? zt_keys_fd(c) : -1, .events = POLLIN};
        size_t ns   = services_poll_fds(c, all + k, sizeof all / sizeof all[0] - k);
        int    left = ms - (int)(since(&t0) * 1000.0);
        if (left < 0) left = 0;
        int r = zt_poll(all, k + ns, left < PROGRESS_MS ? left : PROGRESS_MS);
        if (r < 0 && errno != EINTR) return -1;
        if (zt_g_winch && zt_g_ui_active) {
            zt_g_winch = 0;
            query_winsize(c);
            apply_layout(c);
        }
        if (r > 0) read_keys(c, all[n].revents);
        services_tick(c);
        show_progress(c);
        int ready = 0;
        for (size_t i = 0; i < n && r > 0; i++) {
            p[i].revents = all[i].revents;
            ready += all[i].revents != 0;
        }
        if (ready) return ready;
        if (since(&t0) * 1000.0 >= ms) return 0;
    }
}

/* Receive one XMODEM file: the protocol carries no name, so the operator's is
 * used. Like YMODEM it arrives as NAME.part and never replaces a file. */
static int receive_to(zt_ctx *c, const char *path) {
    char part[PATH_MAX];
    if (access(path, F_OK) == 0) {
        snprintf(c->xfer.err, sizeof c->xfer.err, "%s already exists", path);
        return -1;
    }
    snprintf(part, sizeof part, "%s.part", path);
    if (xmodem_receive(c, part) != 0) return -1;
    if (zt_rename_noreplace(part, path) != 0) {
        snprintf(c->xfer.err, sizeof c->xfer.err, "%s: %s", path, strerror(errno));
        return -1;
    }
    const char *base = strrchr(path, '/');
    snprintf(c->xfer.name, sizeof c->xfer.name, "%s", base ? base + 1 : path);
    return 0;
}

static const char *const kNames[] = {"YMODEM", "XMODEM", "ZMODEM", "text"};

const char              *xfer_proto_name(zt_xfer_proto p) {
    return kNames[p];
}

static int send_text_file(zt_ctx *c, const char *path) {
    struct stat st;
    FILE       *f = fopen(path, "rb");
    if (!f || fstat(fileno(f), &st) != 0) {
        snprintf(c->xfer.err, sizeof c->xfer.err, "%s: %s", path, strerror(errno));
        if (f) fclose(f);
        return -1;
    }
    const char *base = strrchr(path, '/');
    snprintf(c->xfer.name, sizeof c->xfer.name, "%s", base ? base + 1 : path);
    c->xfer.total = S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
    int rc        = text_send(c, f);
    fclose(f);
    return rc;
}

static int run(zt_ctx *c, zt_xfer_proto proto, bool send, const char *path, FILE *text,
               size_t text_len) {
    if (c->xfer.active) { /* a script, while the operator sends something */
        snprintf(c->xfer.err, sizeof c->xfer.err, "another transfer is running");
        return -1;
    }
    c->xfer.err[0] = '\0';
    c->xfer.text   = proto == ZT_XFER_TEXT;
    if (c->serial.fd < 0) {
        snprintf(c->xfer.err, sizeof c->xfer.err, "no device");
        return -1;
    }
    if (c->proto.can) { /* would write to the adapter past can_tx() */
        snprintf(c->xfer.err, sizeof c->xfer.err, "not with --can");
        return -1;
    }
    if (!c->xfer.text && !c->serial.is_socket && c->serial.data_bits != 8) {
        snprintf(c->xfer.err, sizeof c->xfer.err, "file transfer needs 8 data bits");
        return -1;
    }
    rx_thread_pause(c); /* delivers what the ring still holds */
    /* XON/XOFF would swallow 0x11 and 0x13 out of the file. ZMODEM escapes them. */
    bool soft_flow =
        !c->serial.is_socket && c->serial.flow == 2 && proto != ZT_XFER_ZMODEM && !c->xfer.text;
    if (soft_flow) (void)apply_flow(c->serial.fd, 0);

    c->xfer.active  = true;
    c->xfer.sending = send;
    c->xfer.cancel  = false;
    c->xfer.files   = 0;
    c->xfer.done = c->xfer.total = 0;
    c->xfer.lines                = 0;
    c->core.io_wait              = xfer_wait;
    now(&s_start);
    s_drawn             = (struct timespec){0};
    c->tui.popup_active = zt_g_ui_active && !c->xfer.text;

    int rc;
    if (text) {
        c->xfer.total = text_len;
        snprintf(c->xfer.name, sizeof c->xfer.name, "the paste");
        rc = text_send(c, text);
    } else if (c->xfer.text)
        rc = send_text_file(c, path);
    else if (proto == ZT_XFER_ZMODEM)
        rc = send ? zmodem_send(c, path) : zmodem_receive(c, path);
    else if (proto == ZT_XFER_XMODEM)
        rc = send ? xmodem_send(c, path) : receive_to(c, path);
    else
        rc = send ? ymodem_send(c, path) : ymodem_receive(c, path);

    c->core.io_wait = NULL;
    c->xfer.active  = false;
    if (soft_flow && c->serial.fd >= 0) (void)apply_flow(c->serial.fd, c->serial.flow);
    /* Bytes that came with the end of the transfer, usually the next prompt. */
    size_t left = c->xfer.len - c->xfer.pos;
    if (left) rx_deliver(c, c->xfer.buf + c->xfer.pos, left);
    c->xfer.pos = c->xfer.len = 0;
    c->xfer.text              = false;
    rx_thread_unpause(c);
    return rc;
}

int xfer_run(zt_ctx *c, zt_xfer_proto proto, bool send, const char *path) {
    return run(c, proto, send, path, NULL, 0);
}

int xfer_send_text(zt_ctx *c, const unsigned char *buf, size_t n) {
    FILE *f = fmemopen((void *)(uintptr_t)buf, n, "rb");
    if (!f) {
        snprintf(c->xfer.err, sizeof c->xfer.err, "%s", strerror(errno));
        return -1;
    }
    int rc = run(c, ZT_XFER_TEXT, true, NULL, f, n);
    fclose(f);
    return rc;
}

/* One sentence about the transfer that just ended. */
static void describe(zt_ctx *c, int rc, char *out, size_t cap) {
    if (rc != 0) {
        snprintf(out, cap, "%s failed: %s", c->xfer.sending ? "sending" : "receiving",
                 c->xfer.err[0] ? c->xfer.err : "unknown error");
        return;
    }
    char   size[32];
    double s = since(&s_start);
    fmt_bytes(c->xfer.done, size, sizeof size);
    if (c->xfer.files > 1)
        snprintf(out, cap, "received %d files", c->xfer.files);
    else
        snprintf(out, cap, "%s %s, %s in %.1f s", c->xfer.sending ? "sent" : "received",
                 c->xfer.name[0] ? c->xfer.name : "the files", size, s);
}

int run_transfer(zt_ctx *c, zt_xfer_proto proto, bool send, const char *path) {
    if (proto == ZT_XFER_TEXT)
        fprintf(stderr, "zyterm: sending %s as text\n", path);
    else
        fprintf(stderr, "zyterm: %s with %s, waiting for the device\n",
                send ? "sending" : "receiving", xfer_proto_name(proto));
    now(&c->core.t_start);
    int  rc = xfer_run(c, proto, send, path);
    char msg[400];
    describe(c, rc, msg, sizeof msg);
    fprintf(stderr, "%szyterm: %s\n", isatty(STDERR_FILENO) ? "\r\033[K" : "", msg);
    return rc == 0 ? 0 : 1;
}

/* ------------------------------ prompts ----------------------------------- */

void xfer_prompt(zt_ctx *c, bool send) {
    c->xfer.sending      = send;
    c->xfer.ask          = 1;
    c->xfer.ask_script   = false;
    c->tui.rename_len    = 0; /* the line editor is shared with "rename log" */
    c->tui.rename_buf[0] = '\0';
    apply_layout(c); /* wipes the command menu */
    draw_xfer_bar(c);
}

static void prompt_close(zt_ctx *c) {
    c->xfer.ask         = 0;
    c->tui.popup_active = false;
    apply_layout(c);
}

int xfer_send_file(zt_ctx *c, int proto, const char *path) {
    int rc = xfer_run(c, (zt_xfer_proto)proto, true, path);
    if (zt_g_ui_active) prompt_close(c);
    return rc;
}

void script_prompt(zt_ctx *c) {
    xfer_prompt(c, true);
    c->xfer.ask_script = true;
    draw_xfer_bar(c);
}

static void expand_home(const char *in, char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (in[0] == '~' && (in[1] == '/' || !in[1]) && home)
        snprintf(out, cap, "%s%s", home, in + 1);
    else
        snprintf(out, cap, "%s", in);
}

/* Tab: extend the path as far as all matching files agree. */
static void complete_path(zt_ctx *c) {
    char   pat[PATH_MAX_LEN * 2 + 2];
    size_t k = 0;
    char   path[PATH_MAX_LEN];
    expand_home(c->tui.rename_buf, path, sizeof path);
    for (const char *s = path; *s; s++) {
        if (strchr("*?[\\", *s)) pat[k++] = '\\';
        pat[k++] = *s;
    }
    pat[k++] = '*';
    pat[k]   = '\0';
    glob_t g;
    if (glob(pat, GLOB_MARK, NULL, &g) != 0) return;
    size_t n = strlen(g.gl_pathv[0]);
    for (size_t i = 1; i < g.gl_pathc; i++)
        for (size_t j = 0; j < n; j++)
            if (g.gl_pathv[i][j] != g.gl_pathv[0][j]) n = j;
    if (n < PATH_MAX_LEN && n > strlen(path)) {
        memcpy(c->tui.rename_buf, g.gl_pathv[0], n);
        c->tui.rename_buf[n] = '\0';
        c->tui.rename_len    = n;
    } else if (g.gl_pathc > 1)
        set_flash(c, "%zu files match", g.gl_pathc);
    globfree(&g);
}

static void path_entered(zt_ctx *c) {
    struct stat st;
    expand_home(c->tui.rename_buf, c->xfer.path, sizeof c->xfer.path);
    if (!c->xfer.path[0]) {
        if (c->xfer.sending) {
            prompt_close(c);
            return;
        }
        snprintf(c->xfer.path, sizeof c->xfer.path, ".");
    }
    bool found = stat(c->xfer.path, &st) == 0;
    if (c->xfer.sending && (!found || S_ISDIR(st.st_mode))) {
        set_flash(c, "%s: %s", c->xfer.path, found ? "is a directory" : strerror(errno));
        return; /* keep the prompt: most likely a typo */
    }
    if (c->xfer.ask_script) {
        prompt_close(c);
        /* Parse errors go to stderr, which is the screen here: only the count of
         * them would fit anyway, so point at the tool that lists them. */
        int keep = dup(STDERR_FILENO), nul = open("/dev/null", O_WRONLY | O_CLOEXEC);
        dup2(nul, STDERR_FILENO);
        int rc = script_start(c, c->xfer.path);
        dup2(keep, STDERR_FILENO);
        close(keep);
        close(nul);
        set_flash(c, rc ? "script has errors: zyterm --script-check %s" : "running %s",
                  c->xfer.path);
        return;
    }
    c->xfer.ask = 2;
    draw_input(c);
    draw_xfer_dialog(c);
}

static void start(zt_ctx *c, zt_xfer_proto proto) {
    c->xfer.ask = 0;
    apply_layout(c);
    int  rc = xfer_run(c, proto, c->xfer.sending, c->xfer.path);
    char msg[400];
    describe(c, rc, msg, sizeof msg);
    prompt_close(c);
    set_flash(c, "%s", msg);
    c->tui.flash_until.tv_sec += 6; /* it may have taken minutes: be readable */
    log_notice(c, "%s", msg);
}

void xfer_key(zt_ctx *c, const unsigned char *buf, size_t n) {
    unsigned char k = buf[0];
    if (n > 1) return;
    if (k == 0x1B) {
        prompt_close(c);
        return;
    }
    if (c->xfer.ask == 2) {
        if (k == 'y') start(c, ZT_XFER_YMODEM);
        if (k == 'x') start(c, ZT_XFER_XMODEM);
        if (k == 'z') start(c, ZT_XFER_ZMODEM);
        if (k == 't' && c->xfer.sending) start(c, ZT_XFER_TEXT);
        return;
    }
    if (k == '\r' || k == '\n') {
        path_entered(c);
        return;
    }
    if (k == '\t')
        complete_path(c);
    else if (k == 0x7F || k == 0x08) {
        if (c->tui.rename_len) c->tui.rename_buf[--c->tui.rename_len] = '\0';
    } else if (k >= 0x20 && c->tui.rename_len + 1 < PATH_MAX_LEN) {
        c->tui.rename_buf[c->tui.rename_len++] = (char)k;
        c->tui.rename_buf[c->tui.rename_len]   = '\0';
    }
    draw_xfer_bar(c);
}
