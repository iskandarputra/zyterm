/**
 * @file test_fullscreen.c
 * @brief Full-screen mode: the filter, the keys, and the way in and out.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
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

/* Filter a literal, whole and byte by byte, and compare. */
static void is(const char *in, size_t n, const char *want, size_t wn, const char *msg) {
    unsigned char    out[65536];
    zt_screen_parser p = {0};
    size_t           k = screen_filter(&p, (const unsigned char *)in, n, out);
    ASSERT(k == wn && memcmp(out, want, wn) == 0, msg);
    memset(&p, 0, sizeof p);
    k = 0;
    for (size_t i = 0; i < n; i++)
        k += screen_filter(&p, (const unsigned char *)in + i, 1, out + k);
    ASSERT(k == wn && memcmp(out, want, wn) == 0, msg);
}
#define GIVES(in, want) is(in, sizeof(in) - 1, want, sizeof(want) - 1, #in)
#define PASSES(in)      GIVES(in, in)
#define BLOCKED(in)     GIVES("a" in "b", "ab")

static void test_filter(void) {
    SECTION("drawing passes");
    PASSES("plain text\r\n\tx\b\a");
    PASSES("caf\xc3\xa9 \xe2\x94\x80 \xf0\x9f\x98\x80");
    PASSES("\033[H\033[2J\033[K\033[5;10H\033[3;20r\033M\033D\0337\0338");
    PASSES("\033[1;38;2;1;2;3mred\033[0m\033[38:5:9m");
    PASSES("\033[?1049h\033[?25l\033[?1h\033=\033[?1049l");
    PASSES("\033(0lqk\033(B\016x\017");
    PASSES("\033[6n\033[c\033[>c\033[2 q\033[4h\033[4l\033[5P\033[2@\033[3L");

    SECTION("what reaches beyond the screen does not");
    BLOCKED("\033]52;c;ZXZpbA==\a");
    BLOCKED("\033]0;title\033\\");
    BLOCKED("\033]8;;http://x\033\\");
    BLOCKED("\033P+q544e\033\\");
    BLOCKED("\033_Gf=100;AAAA\033\\");
    BLOCKED("\033^pm\033\\");
    BLOCKED("\033Xsos\033\\");
    BLOCKED("\033ktitle\033\\");
    BLOCKED("\033[8;10;10t");
    BLOCKED("\033[3J");
    BLOCKED("\033[5i");
    BLOCKED("\033[>1u");
    BLOCKED("\033[>4;2m");
    BLOCKED("\033[?3h");
    BLOCKED("\033[?2l");
    BLOCKED("\033[2h");
    BLOCKED("\033%@");
    BLOCKED("\033 G");
    BLOCKED("\005");
    BLOCKED("\033[1;2;3;4;5T");
    BLOCKED("\033[999999999b");
    BLOCKED("\033[1?2h");
    GIVES("\033[?3;25;1049h", "\033[?25;1049h");

    SECTION("C1 controls and broken characters");
    GIVES("\x9d"
          "52;c;x\x9c",
          "?52;c;x?");
    GIVES("\xc2\x9d", "?");
    GIVES("\xc3(", "?(");
    GIVES("\xe2\x94\033[H", "?\033[H");
    GIVES("\xc0\xaf", "??");

    SECTION("sequences cut short");
    GIVES("\033[12\nx", "\nx");
    GIVES("\033]0;x\033[1mA", "\033[1mA");
    GIVES("\033[1\030A", "A");
    GIVES("\033[1\033[2mA", "\033[2mA");
    char big[6000];
    memset(big, 'x', sizeof big);
    memcpy(big, "\033]0;", 4);
    unsigned char    out[ZT_SCREEN_OUT_CAP(sizeof big)];
    zt_screen_parser p = {0};
    size_t           k = screen_filter(&p, (unsigned char *)big, sizeof big, out);
    ASSERT(k > 1000 && k < 2000, "an endless string does not hide the output for good");
    memset(big + 1, '1', sizeof big - 1);
    big[1]              = '[';
    big[sizeof big - 1] = 'm';
    memset(&p, 0, sizeof p);
    ASSERT(screen_filter(&p, (unsigned char *)big, sizeof big, out) == 0, "endless CSI");
}

static char   g_cap[1 << 16];
static size_t g_len;
static void   tap(const unsigned char *p, size_t n) {
    if (g_len + n < sizeof g_cap) memcpy(g_cap + g_len, p, n), g_len += n;
    g_cap[g_len] = 0;
}

static const char *sent(int fd) {
    static char b[256];
    ssize_t     n    = recv(fd, b, sizeof b - 1, MSG_DONTWAIT);
    b[n > 0 ? n : 0] = 0;
    return b;
}
#define KEYS(s) handle_stdin_chunk(c, (const unsigned char *)(s), sizeof(s) - 1)

static void test_mode(void) {
    static zt_ctx ctx, *c = &ctx;
    int           sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    c->serial.fd = sv[0];
    c->log.fd = c->net.http_fd = c->net.metrics_fd = c->net.session_fd = -1;
    c->ext.filter_stdin_fd = c->ext.filter_stdout_fd = -1;
    c->tui.rows                                      = 24;
    c->tui.cols                                      = 80;
    c->tui.mouse_tracking                            = true;
    c->proto.sgr_passthrough                         = true;
    c->log.sb_lines = calloc(ZT_SCROLLBACK_CAP, sizeof(char *));
    loop_wire_sinks(c);
    zt_g_ui_active = true;
    int null = open("/dev/null", O_WRONLY), keep = dup(STDOUT_FILENO);
    dup2(null, STDOUT_FILENO);
    ob_set_record_callback(tap);

    SECTION("entering and drawing");
    KEYS("\x01v");
    ASSERT(c->tui.full, "Ctrl+A v enters");
    ASSERT(strstr(g_cap, "\033[?1049l") && strstr(g_cap, "\033[?1000l"),
           "own screen and mouse are released");
    g_len                    = 0;
    const unsigned char vi[] = "\033[?1049h\033[H~\033]0;x\a";
    fullscreen_rx(c, vi, sizeof vi - 1);
    ob_flush();
    ASSERT(!strcmp(g_cap, "\033[?1049h\033[H~"), "device output is filtered and passed");
    g_len    = 0;
    g_cap[0] = 0;
    log_notice(c, "x");
    apply_layout(c);
    render_rx(c, (const unsigned char *)"line\n", 5);
    ob_flush();
    ASSERT(g_len == 0, "zyterm draws nothing itself");

    SECTION("keys");
    (void)sent(sv[1]);
    KEYS("i\033[A\x03q");
    ASSERT(!strcmp(sent(sv[1]), "i\033[A\x03q"), "keys go through as typed");
    KEYS("x\x01\x01y");
    ASSERT(!strcmp(sent(sv[1]), "x\x01y"), "Ctrl+A twice sends one");
    KEYS("\x01");
    ASSERT(!*sent(sv[1]) && c->tui.full, "a single one waits");
    KEYS("V");
    ASSERT(!strncmp(sent(sv[1]), "stty rows ", 10) && c->tui.full, "V sends the window size");

    SECTION("leaving");
    g_len = 0;
    KEYS("\x01v");
    ASSERT(!c->tui.full && !*sent(sv[1]), "Ctrl+A v leaves and sends nothing");
    char *off = strstr(g_cap, "\033[?1049l"), *on = strstr(g_cap, "\033[?1049h");
    ASSERT(off && on && off < on, "the device's alternate screen ends before ours starts");
    static const char *undo[] = {"\033[?1l",    "\033[?1003l", "\033[?2004l", "\033[r",
                                 "\033[?25h",   "\033[4l",     "\033>",       "\033[?6l",
                                 "\033[?1004l", "\033[?2026l", "\033[?66l",   "\033[?69l"};
    for (size_t i = 0; i < sizeof undo / sizeof undo[0]; i++)
        ASSERT(strstr(g_cap, undo[i]) && strstr(g_cap, undo[i]) < on,
               "a device mode is undone");
    ASSERT(strstr(on, ZT_MOUSE_ON) != NULL, "our mouse is back");
    KEYS("\x01v\x01/");
    ASSERT(!c->tui.full && c->tui.search_mode, "another command returns and runs");

    ob_flush();
    ob_set_record_callback(NULL);
    dup2(keep, STDOUT_FILENO);
    zt_g_ui_active = false;
}

int main(void) {
    test_filter();
    test_mode();
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
