/**
 * @file test_text.c
 * @brief Sending text at the board's speed, and pastes.
 *
 * The board is simulated inside the wait callback, so nothing runs in parallel: it
 * has a 16-byte receive buffer, and is busy for a while after each line.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "test_pty.h"
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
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

static int    g_m, g_s; /* the board's end of the port, and ours */
static char   g_got[1 << 16];
static size_t g_n;
static int    g_busy_ms;    /* after each line */
static int    g_stop_after; /* cancel after this many lines, 0 = never */
static int    g_lines, g_lost;

static double ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

static void board(void) {
    static double busy_until;
    static int    fifo;
    unsigned char b[256];
    struct pollfd p = {.fd = g_m, .events = POLLIN};
    while (poll(&p, 1, 0) > 0) {
        ssize_t r = read(g_m, b, sizeof b);
        if (r <= 0) return;
        for (ssize_t i = 0; i < r; i++) {
            if (ms_now() < busy_until) {
                if (++fifo > 16) {
                    g_lost++;
                    continue;
                }
            } else
                fifo = 0;
            if (g_n < sizeof g_got - 1) g_got[g_n++] = (char)b[i];
            if (b[i] == '\r') {
                g_lines++;
                busy_until = ms_now() + g_busy_ms;
            }
        }
    }
}

static int board_wait(zt_ctx *c, struct pollfd *p, size_t n, int ms) {
    (void)c;
    double end = ms_now() + ms;
    for (;;) {
        board();
        if (g_stop_after && g_lines >= g_stop_after) return -1;
        int r = poll(p, (nfds_t)n, 1);
        if (r != 0) return r;
        if (ms_now() >= end) return 0;
    }
}

static zt_ctx *new_ctx(void) {
    zt_ctx *c       = calloc(1, sizeof *c);
    c->log.sb_lines = calloc(ZT_SCROLLBACK_CAP, sizeof(char *));
    c->log.fd = c->net.http_fd = c->net.metrics_fd = c->net.session_fd = -1;
    c->ext.filter_stdin_fd = c->ext.filter_stdout_fd = -1;
    c->serial.fd                                     = g_s;
    c->serial.baud                                   = 115200;
    c->serial.data_bits                              = 8;
    c->tui.rows                                      = 24;
    c->tui.cols                                      = 80;
    loop_wire_sinks(c);
    return c;
}
static void drop_ctx(zt_ctx *c) {
    scrollback_free(c);
    free(c->log.sb_lines);
    free(c->tui.paste);
    free(c);
}

static int send_str(zt_ctx *c, const char *s, size_t n) {
    g_n     = 0;
    g_lines = g_lost = 0;
    FILE *f          = fmemopen((void *)(uintptr_t)s, n, "rb");
    c->core.io_wait  = board_wait;
    c->xfer.err[0]   = '\0';
    c->xfer.done     = 0;
    int rc           = text_send(c, f);
    c->core.io_wait  = NULL;
    fclose(f);
    board();
    g_got[g_n] = '\0';
    return rc;
}

static void test_pace(void) {
    static char text[8192], want[8192];
    size_t      n = 0;
    for (int i = 0; i < 20; i++)
        n += (size_t)snprintf(text + n, sizeof text - n,
                              "setenv var%02d 'a line longer than the receive buffer'\n", i);
    for (size_t i = 0; i <= n; i++)
        want[i] = text[i] == '\n' ? '\r' : text[i];

    zt_ctx *c = new_ctx();
    g_busy_ms = 8;
    ASSERT(send_str(c, text, n) == 0, "sent without a pause");
    ASSERT(g_lost > 0, "and a busy board lost some of it");
    ASSERT(pace_parse(c, "20ms"), "20ms");
    double t0 = ms_now();
    ASSERT(send_str(c, text, n) == 0 && c->xfer.lines == 20, "sent with --pace 20ms");
    ASSERT(g_lost == 0 && !strcmp(g_got, want), "all of it arrived");
    ASSERT(ms_now() - t0 >= 400, "the pauses were made");

    g_busy_ms = 0;
    pace_parse(c, "0,3ms");
    t0 = ms_now();
    ASSERT(send_str(c, "0123456789", 10) == 0 && !strcmp(g_got, "0123456789"), "characters");
    ASSERT(ms_now() - t0 >= 27, "a pause after each character");

    pace_parse(c, "0");
    ASSERT(send_str(c, "a\r\nb\nc\rd\n\ne", 11) == 0 && !strcmp(g_got, "a\rb\rc\rd\r\re"),
           "every kind of line end becomes Enter");
    c->proto.map_out = ZT_EOL_CRLF;
    send_str(c, "a\n", 2);
    ASSERT(strstr(g_got, "\n") != NULL, "--map-out applies");
    c->proto.map_out = ZT_EOL_NONE;

    g_stop_after     = 3;
    pace_parse(c, "10ms");
    ASSERT(send_str(c, text, n) == -1, "can be stopped");
    ASSERT(strstr(c->xfer.err, "stopped after 3 lines") != NULL, c->xfer.err);
    g_stop_after = 0;

    int l        = c->proto.pace_line_ms;
    ASSERT(!pace_parse(c, "") && !pace_parse(c, "x") && !pace_parse(c, "5,") &&
               !pace_parse(c, "-1") && !pace_parse(c, "99999") && !pace_parse(c, "5s") &&
               !pace_parse(c, "5,6,7") && c->proto.pace_line_ms == l,
           "nonsense changes nothing");
    drop_ctx(c);
}

static void type(zt_ctx *c, const char *s, size_t n, size_t step) {
    for (size_t i = 0; i < n; i += step)
        handle_stdin_chunk(c, (const unsigned char *)s + i, n - i < step ? n - i : step);
}
static const char *arrived(void) {
    g_n = 0;
    usleep(2000);
    board();
    g_got[g_n] = '\0';
    return g_got;
}
static bool line_is(const zt_ctx *c, const char *s) {
    return c->tui.input_len == strlen(s) && !memcmp(c->tui.input_buf, s, strlen(s));
}
#define TYPE(s, step) type(c, s, sizeof(s) - 1, step)

static void test_paste(void) {
    zt_ctx *c = new_ctx();
    g_busy_ms = 0;
    for (size_t step = 1; step < 40; step += 3) { /* however the terminal cuts it */
        if (step == 1) step = 3;                  /* ESC alone is the Esc key */
        TYPE("\033[200~reboot now\n\033[201~", step);
        ASSERT(line_is(c, "reboot now") && !*arrived(), "one line waits for Enter");
        TYPE("\x15", 1);
        TYPE("\033[200~one\r\ntwo\nthr\033[201~ee", step);
        ASSERT(!strcmp(arrived(), "one\rtwo\r"), g_got);
        ASSERT(line_is(c, "three"), "the unfinished line stays, typing goes on");
        TYPE("\033[200~X\nY\033[201~", step);
        ASSERT(!strcmp(arrived(), "threeX\r") && line_is(c, "Y"), "typed text goes first");
        TYPE("\x15", 1);
    }
    /* Nothing in a paste is a command: no Ctrl+A, no Tab completion, no Ctrl+C. */
    TYPE("\033[200~a\x01q\x03\tb\033[201~", 99);
    ASSERT(line_is(c, "aq\tb") && !zt_g_quit && !*arrived(), "control keys");
    TYPE("\x15", 1);
    TYPE("\033[201~", 99);
    ASSERT(line_is(c, ""), "a stray end mark");
    TYPE("\033[200~never ends", 99);
    TYPE("\x03", 1);
    TYPE("ok", 1);
    ASSERT(line_is(c, "ok"), "Ctrl+C gets out of one that never ends");
    TYPE("\x15", 1);

    c->tui.search_mode = true;
    TYPE("\033[200~needle\nrest\033[201~", 99);
    ASSERT(c->tui.search_mode && !strncmp(c->tui.search_buf, "needle", 6) &&
               c->tui.search_len == 6 && !*arrived(),
           "into a prompt: the first line, and no Enter");
    c->tui.search_mode = false;
    c->tui.search_len  = 0;

    c->serial.fd       = -1;
    TYPE("\033[200~a\nb\n\033[201~", 99);
    ASSERT(strstr(c->tui.flash, "not connected") != NULL, c->tui.flash);
    c->serial.fd = g_s;

    /* Longer than the limit: dropped as a whole, and the keys work again. */
    size_t big = (size_t)17 << 20;
    char  *p   = malloc(big);
    memset(p, 'x', big);
    memcpy(p, "\033[200~", 6);
    memcpy(p + big - 8, "\033[201~hi", 8);
    type(c, p, big, 4096);
    free(p);
    ASSERT(line_is(c, "hi") && !*arrived() && strstr(c->tui.flash, "too big"), c->tui.flash);
    drop_ctx(c);
}

int main(void) {
    int null = open("/dev/null", O_RDWR); /* what the screen shows is not the point */
    dup2(null, STDOUT_FILENO);
    dup2(null, STDIN_FILENO);
    ASSERT(openpty(&g_m, &g_s, NULL, NULL, NULL) == 0, "pty");
    struct termios t;
    tcgetattr(g_s, &t);
    cfmakeraw(&t);
    t.c_cc[VMIN] = 0;
    tcsetattr(g_s, TCSANOW, &t);
    fcntl(g_s, F_SETFL, O_NONBLOCK);
    test_pace();
    test_paste();
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
