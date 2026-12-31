/**
 * @file test_regressions.c
 * @brief One check per fixed defect ZT-051 … ZT-073 that can be tested without
 *        the binary. Each section names the ID; run under ASan (CI does) the
 *        memory-safety ones fail on the old code by crashing.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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
#define SECTION(name) fprintf(stderr, "\n=== %s ===\n", (name))

static char g_dir[64];

static void ctx_init(zt_ctx *c) {
    memset(c, 0, sizeof *c);
    c->serial.fd                = -1;
    c->serial.spsc_wake_pipe[0] = c->serial.spsc_wake_pipe[1] = -1;
    c->log.fd                                                 = -1;
    c->log.line_start                                         = true;
    c->net.http_fd = c->net.metrics_fd = c->net.session_fd = -1;
    c->ext.filter_stdin_fd = c->ext.filter_stdout_fd = -1;
    c->tui.rows                                      = 24;
    c->tui.cols                                      = 80;
    c->proto.sgr_passthrough                         = true;
    c->log.sb_lines                                  = calloc(ZT_SCROLLBACK_CAP, sizeof(char *));
    loop_wire_sinks(c);
}
static void ctx_free(zt_ctx *c) {
    scrollback_free(c);
    history_free(c);
}
static void rx(zt_ctx *c, const char *s) {
    render_rx(c, (const unsigned char *)s, strlen(s));
}
/* Newest scrollback line minus @p back, without its timestamp prefix. */
static const char *sb(zt_ctx *c, int back) {
    if (back >= c->log.sb_count) return "";
    int i = (c->log.sb_head + c->log.sb_count - 1 - back) % ZT_SCROLLBACK_CAP;
    return c->log.sb_lines[i] + 15;
}
static size_t slurp(const char *path, char *out, size_t cap) {
    int     fd = open(path, O_RDONLY);
    ssize_t n  = fd >= 0 ? read(fd, out, cap - 1) : 0;
    if (fd >= 0) close(fd);
    if (n < 0) n = 0;
    out[n] = 0;
    return (size_t)n;
}

static unsigned char g_tx[4096];
static size_t        g_txn;
static void          cap_tx(zt_ctx *c, const unsigned char *b, size_t n) {
    (void)c;
    if (g_txn + n <= sizeof g_tx) memcpy(g_tx + g_txn, b, n), g_txn += n;
}
static bool tx_is(const char *s) {
    bool ok = g_txn == strlen(s) && memcmp(g_tx, s, g_txn) == 0;
    g_txn   = 0;
    return ok;
}

static char g_line[256];
static int  g_lines;
static void cap_line(zt_ctx *c, const unsigned char *l, size_t n) {
    (void)c;
    snprintf(g_line, sizeof g_line, "%.*s", (int)n, (const char *)l);
    g_lines++;
}

static void test_startup_strings(void) {
    SECTION("ZT-051: services started with the ctx's own strings");
    zt_ctx c;
    ctx_init(&c);
    c.ext.filter_cmd = strdup("cat");
    ASSERT(filter_start(&c, c.ext.filter_cmd) == 0, "filter_start");
    ASSERT(c.ext.filter_cmd && !strcmp(c.ext.filter_cmd, "cat"), "filter_cmd kept");
    filter_stop(&c);

    char p[96];
    snprintf(p, sizeof p, "%s/m.sock", g_dir);
    c.net.metrics_path = strdup(p);
    ASSERT(metrics_start(&c, c.net.metrics_path) == 0, "metrics_start");
    ASSERT(c.net.metrics_path && !strcmp(c.net.metrics_path, p), "metrics_path kept");
    metrics_stop(&c);
    ASSERT(access(p, F_OK) != 0, "metrics socket removed");

    c.net.session_name = strdup("reg");
    ASSERT(session_detach(&c, c.net.session_name) == 0, "session_detach");
    ASSERT(c.net.session_name && !strcmp(c.net.session_name, "reg"), "session_name kept");
    session_stop(&c);
    snprintf(p, sizeof p, "%s/zyterm.reg.sock", g_dir);
    ASSERT(access(p, F_OK) != 0, "session socket removed");
    free(c.net.session_name);
    ctx_free(&c);
}

static void test_wake_pipe(void) {
    SECTION("ZT-052: draining an empty ring clears the wake pipe");
    zt_ctx c;
    ctx_init(&c);
    int sv[2];
    ASSERT(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, sv) == 0, "socketpair");
    c.serial.fd        = sv[0];
    c.serial.is_socket = true;
    ASSERT(rx_thread_start(&c) == 0, "reader start");
    ASSERT(write(c.serial.spsc_wake_pipe[1], "x", 1) == 1, "stale wake byte");
    unsigned char b[64];
    ASSERT(rx_thread_drain(&c, b, sizeof b) == 0, "ring empty");
    struct pollfd p = {.fd = c.serial.spsc_wake_pipe[0], .events = POLLIN};
    ASSERT(poll(&p, 1, 0) == 0, "wake pipe not left readable");

    SECTION("ZT-060: the reader reports a closed peer");
    ASSERT(write(sv[1], "tail", 4) == 4, "last bytes");
    close(sv[1]);
    for (int i = 0; i < 200 && !rx_thread_link_down(&c); i++)
        usleep(5000);
    ASSERT(rx_thread_link_down(&c), "link_down set on EOF");
    ASSERT(rx_thread_drain(&c, b, sizeof b) == 4 && !memcmp(b, "tail", 4), "tail delivered");
    rx_thread_stop(&c);
    close(sv[0]);
    ctx_free(&c);
}

static void test_long_notice(void) {
    SECTION("ZT-053: over-long notice");
    zt_ctx c;
    ctx_init(&c);
    char big[2000];
    memset(big, 'n', sizeof big - 1);
    big[sizeof big - 1] = 0;
    int null = open("/dev/null", O_WRONLY), out = dup(STDOUT_FILENO);
    zt_g_ui_active = true; /* the ob_* path, where the over-read was */
    dup2(null, STDOUT_FILENO);
    log_notice(&c, "%s", big);
    ob_flush();
    dup2(out, STDOUT_FILENO);
    zt_g_ui_active = false;
    close(null);
    close(out);
    ASSERT(true, "no over-read (checked by ASan)");
    ctx_free(&c);
}

static void test_socket_path(void) {
    SECTION("ZT-054: a socket path never deletes a file");
    zt_ctx c;
    ctx_init(&c);
    char f[96], b[16], longp[300];
    snprintf(f, sizeof f, "%s/precious", g_dir);
    int fd = open(f, O_CREAT | O_WRONLY, 0600);
    ASSERT(fd >= 0 && write(fd, "data", 4) == 4, "file made");
    close(fd);
    ASSERT(metrics_start(&c, f) == -1 && errno == EEXIST, "regular file refused");
    metrics_stop(&c);
    ASSERT(slurp(f, b, sizeof b) == 4, "file intact");
    memset(longp, 'p', sizeof longp - 1);
    longp[0]                = '/';
    longp[sizeof longp - 1] = 0;
    ASSERT(metrics_start(&c, longp) == -1 && errno == ENAMETOOLONG, "long path refused");
    ctx_free(&c);
}

static void test_log_formats(void) {
    SECTION("ZT-055: JSON and RAW logs contain only their own format");
    zt_ctx c;
    ctx_init(&c);
    char f[96], b[8192];
    snprintf(f, sizeof f, "%s/log", g_dir);
    c.log.fd                   = open(f, O_CREAT | O_RDWR | O_TRUNC, 0600);
    const unsigned char data[] = "a\xff\xc3\xa9\n";
    c.log.format               = ZT_LOG_JSON;
    log_write(&c, data, 5);
    ASSERT(slurp(f, b, sizeof b) == 0, "log_write adds no text to a JSON log");
    log_json_rx(&c, data, 5);
    slurp(f, b, sizeof b);
    ASSERT(strstr(b, "\"n\":5,\"b\":\"a\\u00ff\xc3\xa9\\n\"}\n") != NULL,
           "invalid byte escaped, valid UTF-8 kept");
    ASSERT(c.log.bytes == strlen(b), "JSON bytes count toward rotation");
    c.proto.tx_ts = true;
    log_write_tx(&c, data, 1);
    slurp(f, b, sizeof b);
    ASSERT(strstr(b, "\"dir\":\"tx\"") != NULL, "TX recorded in a JSON log");

    ASSERT(ftruncate(c.log.fd, 0) == 0 && lseek(c.log.fd, 0, SEEK_SET) == 0, "reset");
    /* a multibyte character across the 1024-byte record boundary stays whole */
    unsigned char seg[1026];
    memset(seg, 'x', sizeof seg);
    seg[1023] = 0xC3;
    seg[1024] = 0xA9;
    log_json_rx(&c, seg, sizeof seg);
    slurp(f, b, sizeof b);
    ASSERT(strstr(b, "\\u00") == NULL && strstr(b, "\"n\":1023") && strstr(b, "\"n\":3"),
           "UTF-8 not cut at a record boundary");

    ASSERT(ftruncate(c.log.fd, 0) == 0 && lseek(c.log.fd, 0, SEEK_SET) == 0, "reset");
    c.log.format = ZT_LOG_RAW;
    log_write(&c, data, 5);
    ASSERT(slurp(f, b, sizeof b) == 5 && !memcmp(b, data, 5), "RAW log is byte-exact");
    close(c.log.fd);
    c.log.fd = -1;
    ctx_free(&c);
}

static void test_render(void) {
    zt_ctx c;
    ctx_init(&c);
    SECTION("ZT-056: UTF-8-encoded C1 controls are inert");
    rx(&c, "a\xc2\x9b" "31mb\n");
    ASSERT(!strcmp(sb(&c, 0), "aM-BM-^[31mb"), "C2 9B (CSI) neutralized");
    rx(&c, "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80\n");
    ASSERT(!strcmp(sb(&c, 0), "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80"), "valid UTF-8 kept");
    rx(&c, "\xe2\x82");
    rx(&c, "\xac|\n");
    ASSERT(!strcmp(sb(&c, 0), "\xe2\x82\xac|"), "character split across reads");
    rx(&c, "\xc0\x9b\xe2(\n");
    ASSERT(!strpbrk(sb(&c, 0), "\xc0\x9b\xe2"), "overlong and truncated forms inert");

    SECTION("ZT-067: colour is closed on a line that hits the length cap");
    char big[ZT_LINEBUF_CAP + 100];
    memset(big, 'z', sizeof big - 1);
    memcpy(big, "\033[31m", 5);
    big[sizeof big - 1] = 0;
    rx(&c, big);
    size_t n = strlen(sb(&c, 0));
    ASSERT(n > 4 && !strcmp(sb(&c, 0) + n - 4, "\033[0m"), "reset stored");
    rx(&c, "\n");

    SECTION("ZT-068: hooks and watches see the line without our timestamp");
    c.core.line_hook = cap_line;
    rx(&c, "DATA,1\n");
    ASSERT(!strcmp(g_line, "DATA,1"), "hook line has no prefix");

    SECTION("ZT-069: --mute-dbg hides lines");
    int before       = c.log.sb_count;
    g_lines          = 0;
    c.log.mute_dbg   = true;
    rx(&c, "<dbg> quiet\n<err> loud\n");
    ASSERT(c.log.sb_count == before + 1 && !strcmp(sb(&c, 0), "<err> loud"), "dbg dropped");
    ASSERT(g_lines == 2, "hooks still see muted lines");
    c.core.line_hook = NULL;

    SECTION("ZT-065: one scrollback line per decoded frame");
    before       = c.log.sb_count;
    c.proto.mode = ZT_FRAME_SLIP;
    framing_reset(&c);
    framing_feed(&c, (const unsigned char *)"\xc0one\xc0two\xc0", 9);
    ASSERT(c.log.sb_count == before + 2 && !strcmp(sb(&c, 1), "one"), "frames separated");

    SECTION("ZT-064: an oversize LENPFX frame is skipped whole");
    c.proto.mode = ZT_FRAME_LENPFX;
    framing_reset(&c);
    size_t         over = sizeof c.proto.buf + 7;
    unsigned char *m    = malloc(over + 7);
    memset(m, 1, over + 7);
    m[0] = (unsigned char)(over & 0xFF);
    m[1] = (unsigned char)(over >> 8);
    memcpy(m + 2 + over, "\x03\x00yes", 5);
    framing_feed(&c, m, 1000);
    framing_feed(&c, m + 1000, over + 7 - 1000);
    ASSERT(over <= 0xFFFF && !strcmp(sb(&c, 0), "yes"), "next frame decoded");
    free(m);
    ctx_free(&c);
}

static void test_scrollback_anchors(void) {
    zt_ctx c;
    ctx_init(&c);
    char l[32];
    for (int i = 0; i < 200; i++) {
        snprintf(l, sizeof l, i % 60 == 5 ? "needle%d\n" : "hay%d\n", i);
        rx(&c, l);
    }
    SECTION("ZT-071: search continues past the current hit");
    strcpy(c.tui.search_buf, "needle");
    c.tui.search_len = 6;
    int want[]       = {185, 125, 65, 5};
    for (int i = 0; i < 4; i++) {
        snprintf(l, sizeof l, "needle%d", want[i]);
        ASSERT(search_scrollback(&c, +1) == 1 && !strcmp(sb(&c, c.tui.search_line - 1), l),
               "next older hit");
    }
    ASSERT(search_scrollback(&c, +1) == 0, "no hit past the oldest");
    ASSERT(search_scrollback(&c, -1) == 1 && !strcmp(sb(&c, c.tui.search_line - 1), "needle65"),
           "newer hit");

    SECTION("ZT-066: anchors follow their text while data arrives");
    c.tui.sb_offset = 50;
    bookmark_add(&c, 50, NULL);
    snprintf(l, sizeof l, "%s", sb(&c, 50));
    rx(&c, "x\ny\nz\n");
    ASSERT(c.log.bookmarks[0] == 53 && !strcmp(sb(&c, 53), l), "bookmark on the same line");
    ASSERT(c.tui.sb_offset == 53, "scrolled view holds still");
    c.tui.sb_offset = 0;
    rx(&c, "w\n");
    ASSERT(c.tui.sb_offset == 0, "live view stays live");
    bookmark_remove(&c, 0);
    ctx_free(&c);
}

static void test_input(void) {
    SECTION("ZT-070: several keys in one read, and one key across reads");
    zt_ctx c;
    ctx_init(&c);
    c.core.tx_direct = cap_tx;
    history_push(&c, (const unsigned char *)"one", 3);
    history_push(&c, (const unsigned char *)"two", 3);
    handle_stdin_chunk(&c, (const unsigned char *)"\033[A\033[A", 6);
    ASSERT(c.tui.input_len == 3 && !memcmp(c.tui.input_buf, "one", 3), "two arrows acted on");
    handle_stdin_chunk(&c, (const unsigned char *)"\033", 1); /* Esc clears */
    ASSERT(c.tui.input_len == 0, "lone Esc still Esc");
    handle_stdin_chunk(&c, (const unsigned char *)"ab\033[D", 5);
    ASSERT(c.tui.input_len == 2 && c.tui.cursor == 1, "text then arrow");
    handle_stdin_chunk(&c, (const unsigned char *)"\033[<999999999999", 15);
    handle_stdin_chunk(&c, (const unsigned char *)";1;1M", 5);
    ASSERT(c.tui.input_len == 2, "split mouse report not typed as text");

    SECTION("ZT-069: passthrough and its ~. exit");
    c.proto.passthrough = true;
    g_txn               = 0;
    handle_stdin_chunk(&c, (const unsigned char *)"a~.\r~~x\r", 8);
    ASSERT(tx_is("a~.\r~x\r"), "mid-line ~ literal, ~~ sends one");
    handle_stdin_chunk(&c, (const unsigned char *)"~", 1);
    ASSERT(tx_is(""), "~ held at line start");
    handle_stdin_chunk(&c, (const unsigned char *)".", 1);
    ASSERT(!c.proto.passthrough && tx_is(""), "~. leaves passthrough");
    ctx_free(&c);
}

static void test_misc(void) {
    SECTION("ZT-061: XMODEM CRC check value");
    ASSERT(crc16_xmodem((const unsigned char *)"123456789", 9) == 0x31C3, "0x31C3");
    ASSERT(crc_compute(ZT_CRC_CCITT, (const unsigned char *)"123456789", 9) == 0x29B1,
           "CCITT-FALSE unchanged");

    SECTION("ZT-057: worker threads don't take our signals");
    sigset_t old, cur;
    zt_thread_sigmask_begin(&old);
    pthread_sigmask(SIG_SETMASK, NULL, &cur);
    ASSERT(sigismember(&cur, SIGINT) && sigismember(&cur, SIGWINCH), "async blocked");
    ASSERT(!sigismember(&cur, SIGSEGV), "faults still delivered");
    zt_thread_sigmask_end(&old);
    pthread_sigmask(SIG_SETMASK, NULL, &cur);
    ASSERT(!sigismember(&cur, SIGINT), "mask restored");

    SECTION("ZT-060: a bad address is an error, not an exit");
    ASSERT(transport_open("tcp://no-port", NULL) == -1, "returns -1");
    ASSERT(strstr(transport_last_error(), "bad transport URL") != NULL, "says why");
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    snprintf(g_dir, sizeof g_dir, "/tmp/zt_reg_XXXXXX");
    if (!mkdtemp(g_dir)) return 1;
    setenv("XDG_RUNTIME_DIR", g_dir, 1);

    test_startup_strings();
    test_wake_pipe();
    test_long_notice();
    test_socket_path();
    test_log_formats();
    test_render();
    test_scrollback_anchors();
    test_input();
    test_misc();

    char cmd[96];
    snprintf(cmd, sizeof cmd, "%s/precious", g_dir);
    unlink(cmd);
    snprintf(cmd, sizeof cmd, "%s/log", g_dir);
    unlink(cmd);
    rmdir(g_dir);
    fprintf(stderr, "\n========================================\n");
    fprintf(stderr, "%d passed, %d failed\n", g_pass, g_fail);
    fprintf(stderr, "========================================\n");
    return g_fail == 0 ? 0 : 1;
}
