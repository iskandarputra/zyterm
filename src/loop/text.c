/**
 * @file text.c
 * @brief Sends text at a speed the board can follow: a file (`--protocol text`) or
 *        a paste of several lines.
 *
 * A console reads its UART one command at a time, and what arrives while it is busy
 * is often lost. So after each line, or each character, there can be a pause
 * (`--pace`). The device's answers are shown all the while.
 *
 * Runs inside xfer_run() and waits only in core.io_wait (INVARIANTS §3).
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define CHUNK 64 /* small, so that Esc stops soon and little waits in the kernel */

typedef struct {
    struct timespec start;
    double          due; /* ms after start when the next byte may go */
    unsigned        lines;
} pacer;

static double ms_since(const struct timespec *t0) {
    struct timespec t;
    now(&t);
    return ts_diff_sec(&t, t0) * 1000.0;
}

static int fail(zt_ctx *c, const char *why) {
    if (!c->xfer.err[0]) snprintf(c->xfer.err, sizeof c->xfer.err, "%s", why);
    return -1;
}

/* Show what the device says. -1 when it is gone. */
static int receive(zt_ctx *c, short revents) {
    if (!(revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) return 0;
    unsigned char buf[4096];
    ssize_t       n = read(c->serial.fd, buf, sizeof buf);
    if (n > 0) {
        pcapng_now(c, false, buf, (size_t)n);
        rx_deliver(c, buf, (size_t)n);
        return 0;
    }
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
    if (n == 0 && !c->serial.is_socket && !(revents & (POLLHUP | POLLERR | POLLNVAL))) return 0;
    return fail(c, "the connection was lost");
}

static int stopped(zt_ctx *c, const pacer *t) {
    char why[64];
    snprintf(why, sizeof why, "stopped after %u line%s", t->lines, t->lines == 1 ? "" : "s");
    return fail(c, why);
}

/* Wait until the next byte may go. */
static int pause_due(zt_ctx *c, const pacer *t) {
    for (double left; (left = t->due - ms_since(&t->start)) > 0;) {
        struct pollfd p = {.fd = c->serial.fd, .events = POLLIN};
        int           r = c->core.io_wait(c, &p, 1, (int)left + 1);
        if (r < 0) return stopped(c, t);
        if (r > 0 && receive(c, p.revents) != 0) return -1;
    }
    return 0;
}

/* Wait until the port takes more. Flow control may hold it for a while. */
static int room(zt_ctx *c, const pacer *t) {
    struct timespec t0;
    now(&t0);
    int limit = c->serial.is_socket || c->serial.flow ? 30000 : 5000;
    for (;;) {
        struct pollfd p    = {.fd = c->serial.fd, .events = POLLIN | POLLOUT};
        int           left = limit - (int)ms_since(&t0);
        int           r    = left > 0 ? c->core.io_wait(c, &p, 1, left) : 0;
        if (r < 0) return stopped(c, t);
        if (r == 0) return fail(c, "the port accepts no data (flow control?)");
        if (receive(c, p.revents) != 0) return -1;
        if (p.revents & POLLOUT) return 0;
    }
}

static int put(zt_ctx *c, pacer *t, const unsigned char *b, size_t n, bool line_end) {
    if (pause_due(c, t) != 0 || room(c, t) != 0) return -1;
    c->core.tx_direct(c, b, n); /* maps line ends, escapes telnet, logs */
    double at = ms_since(&t->start);
    if (t->due < at) t->due = at;
    if (!c->serial.is_socket && c->serial.baud)
        t->due += (double)n * 10000.0 / c->serial.baud; /* a pause starts when it is out */
    t->due += c->proto.pace_char_ms;
    if (line_end) {
        t->due += c->proto.pace_line_ms;
        t->lines++;
    }
    c->xfer.lines = t->lines;
    return 0;
}

int text_send(zt_ctx *c, FILE *in) {
    pacer         t = {0};
    unsigned char b[CHUNK];
    size_t        n = 0, unit = c->proto.pace_char_ms > 0 ? 1 : CHUNK;
    bool          cr = false;
    now(&t.start);
    for (int ch; (ch = getc(in)) != EOF;) {
        c->xfer.done++;
        bool second = cr && ch == '\n'; /* of a CR LF */
        cr          = ch == '\r';
        if (second) continue;
        bool end = ch == '\r' || ch == '\n';
        b[n++]   = end ? '\r' : (unsigned char)ch; /* what Enter sends */
        if (n < unit && !end) continue;
        if (put(c, &t, b, n, end) != 0) return -1;
        n = 0;
    }
    if (ferror(in)) return fail(c, strerror(errno));
    if (n && put(c, &t, b, n, false) != 0) return -1;
    /* Without the interface this was all: give the last answer time to come. */
    if (!zt_g_ui_active)
        t.due = ms_since(&t.start) + (t.due > 0 ? c->proto.pace_line_ms : 0) + 300;
    return pause_due(c, &t);
}
