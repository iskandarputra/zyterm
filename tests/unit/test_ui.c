/**
 * @file test_ui.c
 * @brief What the operator sees: captures the UI's output through the output
 *        buffer tap, replays it on a tiny screen model, and checks the screen.
 *
 * The model knows just enough of a terminal for what zyterm emits. Writing past
 * the right edge, or addressing a cell off screen, is counted as an overflow.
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
#define SECTION(name) fprintf(stderr, "\n=== %s ===\n", (name))

/* ---- captured bytes ---- */
static unsigned char g_cap[1 << 20];
static size_t        g_len;
static void          tap(const unsigned char *p, size_t n) {
    if (g_len + n < sizeof g_cap) {
        memcpy(g_cap + g_len, p, n);
        g_len += n;
    }
}
static void cap_start(void) {
    ob_flush();
    g_len = 0;
}
static const char *cap_end(void) {
    ob_flush();
    g_cap[g_len] = 0;
    return (const char *)g_cap;
}

/* ---- screen model ---- */
#define MAXR 64
#define MAXC 224
static char g_scr[MAXR + 1][MAXC + 1][5];
static int  g_rows, g_cols, g_overflow;

static void scr_reset(int rows, int cols) {
    g_rows = rows;
    g_cols = cols;
    for (int r = 0; r <= MAXR; r++)
        for (int x = 0; x <= MAXC; x++)
            strcpy(g_scr[r][x], " ");
    g_overflow = 0;
}
static void scr_play(const char *s) {
    static int r = 1, x = 1, sr = 1, sx = 1;
    while (*s) {
        unsigned char b = (unsigned char)*s;
        if (b == 0x1B) {
            s++;
            if (*s == '7') {
                sr = r;
                sx = x;
                s++;
            } else if (*s == '8') {
                r = sr;
                x = sx;
                s++;
            } else if (*s == '[') {
                int a[4] = {0}, n = 0, priv = 0;
                s++;
                if (*s == '?') {
                    priv = 1;
                    s++;
                }
                while ((*s >= '0' && *s <= '9') || *s == ';') {
                    if (*s == ';')
                        n = n < 3 ? n + 1 : 3;
                    else
                        a[n] = a[n] * 10 + (*s - '0');
                    s++;
                }
                if (!priv && *s == 'H') {
                    r = a[0] ? a[0] : 1;
                    x = a[1] ? a[1] : 1;
                    if (r > g_rows || x > g_cols) g_overflow++;
                } else if (*s == 'K') {
                    for (int i = 1; i <= MAXC && r <= MAXR; i++)
                        strcpy(g_scr[r][i], " ");
                } else if (*s == 'J') {
                    int keep = g_overflow;
                    scr_reset(g_rows, g_cols);
                    g_overflow = keep;
                }
                if (*s) s++;
            } else if (*s)
                s++;
            continue;
        }
        if (b == '\r') {
            x = 1;
            s++;
            continue;
        }
        if (b == '\n') {
            if (r < g_rows - 1) r++; /* no scrolling in the model */
            s++;
            continue;
        }
        int k = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
        if (x > g_cols || r > g_rows)
            g_overflow++;
        else {
            memcpy(g_scr[r][x], s, (size_t)k);
            g_scr[r][x][k] = 0;
        }
        x++;
        s += k;
    }
}
/* One screen row as text, trailing blanks removed. */
static const char *row(int r) {
    static char out[4][MAXC * 4 + 1];
    static int  w;
    char       *o = out[w = (w + 1) % 4];
    size_t      n = 0, last = 0;
    for (int i = 1; i <= g_cols; i++) {
        size_t l = strlen(g_scr[r][i]);
        memcpy(o + n, g_scr[r][i], l);
        n += l;
        if (strcmp(g_scr[r][i], " ") != 0) last = n;
    }
    o[last] = 0;
    return o;
}

static void ctx_init(zt_ctx *c, int rows, int cols) {
    memset(c, 0, sizeof *c);
    c->serial.fd                = -1;
    c->serial.spsc_wake_pipe[0] = c->serial.spsc_wake_pipe[1] = -1;
    c->serial.device                                          = "/dev/ttyUSB0";
    c->serial.baud                                            = 115200;
    c->serial.data_bits                                       = 8;
    c->serial.parity                                          = 'n';
    c->serial.stop_bits                                       = 1;
    c->log.fd                                                 = -1;
    c->log.line_start                                         = true;
    c->net.http_fd = c->net.metrics_fd = c->net.session_fd = -1;
    c->ext.filter_stdin_fd = c->ext.filter_stdout_fd = -1;
    c->tui.rows                                      = rows;
    c->tui.cols                                      = cols;
    c->proto.sgr_passthrough                         = true;
    c->proto.color_on                                = true;
    c->log.sb_lines                                  = calloc(ZT_SCROLLBACK_CAP, sizeof(char *));
    now(&c->core.t_start);
    c->core.t_last_hud = c->core.t_start;
    loop_wire_sinks(c);
    scr_reset(rows, cols);
}
static void ctx_free(zt_ctx *c) {
    scrollback_free(c);
    history_free(c);
}
static void rx(zt_ctx *c, const char *s) {
    render_rx(c, (const unsigned char *)s, strlen(s));
}
static const char *hud(zt_ctx *c) {
    cap_start();
    draw_hud(c);
    scr_play(cap_end());
    return row(1);
}

/* ------------------------------------------------------------------ */

static void test_status_bar(void) {
    SECTION("status bar content");
    zt_ctx c;
    ctx_init(&c, 24, 120);
    const char *h = hud(&c);
    ASSERT(strstr(h, "ttyUSB0") && !strstr(h, "/dev/"), "short device name");
    ASSERT(strstr(h, "115200 8N1") != NULL, "speed and format");
    ASSERT(strstr(h, "\xe2\x96\x81\xe2\x96\x81") != NULL, "sparkline is drawn (ZT-081)");
    ASSERT(strstr(h, "dropped") == NULL, "no drop count while nothing was lost");

    atomic_store(&c.serial.spsc_dropped, 2048ull);
    ASSERT(strstr(hud(&c), "dropped 2.0K") != NULL, "lost bytes are shown (ZT-081)");
    c.tui.disconnected = true;
    ASSERT(strstr(hud(&c), "LINK LOST") != NULL, "lost link has a word, not just a colour");
    c.tui.never_connected = true;
    ASSERT(strstr(hud(&c), "WAITING") != NULL, "cold start says waiting");
    c.core.paused = true;
    ASSERT(strstr(hud(&c), "PAUSED") != NULL, "paused");

    /* The sparkline follows the traffic. */
    c.core.rx_bytes         = 5000;
    c.core.t_last_hud.tv_sec -= 1;
    ASSERT(strstr(hud(&c), "\xe2\x96\x88") != NULL, "a burst raises the sparkline");
    ctx_free(&c);
}

static void test_status_bar_fits(void) {
    SECTION("status bar never overflows or overlaps (ZT-080)");
    int bad = 0, lost_device = 0, lost_alert = 0;
    for (int variant = 0; variant < 4; variant++) {
        for (int cols = 20; cols <= 200; cols++) {
            zt_ctx c;
            ctx_init(&c, 24, cols);
            c.core.rx_bytes = 123456789;
            c.core.rx_lines = 1234567;
            if (variant & 1) {
                c.tui.disconnected = true;
                c.log.hex_mode = c.proto.local_echo = c.proto.show_ts = true;
                atomic_store(&c.serial.spsc_dropped, 999999ull);
            }
            if (variant & 2) {
                c.serial.device = "/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A50285BI-if00-port0";
                set_flash(&c, "%s", "a long message that explains \xe2\x80\x94 in full \xe2\x80\x94 "
                                    "what just went wrong here");
            }
            /* A marker on the row below catches text that wraps onto it. */
            const char *h = hud(&c);
            if (g_overflow || strcmp(row(2), "") != 0) bad++;
            if (!strstr(h, variant & 2 ? "seri" : "ttyU")) lost_device++;
            if (variant == 1 && cols >= 40 && !strstr(h, "LINK LOST")) lost_alert++;
            ctx_free(&c);
        }
    }
    ASSERT(bad == 0, "no width from 20 to 200 overflows");
    ASSERT(lost_device == 0, "the device name survives at every width");
    ASSERT(lost_alert == 0, "the lost link is still shown when space is tight");

    zt_ctx c;
    ctx_init(&c, 24, 44);
    const char *h = hud(&c);
    ASSERT(strstr(h, "115200") && !strstr(h, "lines"), "least important items go first");
    ctx_free(&c);

    char t[32];
    strcpy(t, "abcdef");
    clip_text(t, 4);
    ASSERT(!strcmp(t, "abc\xe2\x80\xa6"), "clip keeps width and adds an ellipsis");
    strcpy(t, "a\xe2\x80\x94\xe2\x80\x94z!");
    clip_text(t, 3);
    ASSERT(visible_len(t) == 3, "clip does not split a multibyte character");
}

static void test_geometry(void) {
    SECTION("layout rows agree everywhere");
    for (int rows = 4; rows <= 60; rows++) {
        zt_ctx c;
        ctx_init(&c, rows, 80);
        int top = zt_body_top(&c), n = zt_body_rows(&c);
        if (top + n != rows || n < 1) ASSERT(false, "body ends above the input row");
        for (int i = 0; i < 70; i++) {
            char l[32];
            snprintf(l, sizeof l, "line %d\n", i);
            rx(&c, l);
        }
        cap_start();
        apply_layout(&c);
        redraw_scrollback(&c);
        scr_play(cap_end());
        if (g_overflow) ASSERT(false, "layout stays on screen");
        if (strncmp(row(rows - 1), "line 69", 7) != 0) ASSERT(false, "newest line is last");
        if (top == 3 && strncmp(row(2), "\xe2\x94\x80\xe2\x94\x80", 6) != 0)
            ASSERT(false, "rule under the status bar");
        if (strncmp(row(1), " \xe2\x97\x8f ttyUSB0", 12) != 0) ASSERT(false, "status bar on row 1");

        /* A click on a row selects the text drawn on that row. */
        char want[32];
        int  y = top + n / 2;
        snprintf(want, sizeof want, "%.7s", row(y));
        selection_begin(&c, y, 1);
        selection_extend(&c, y, 7);
        cap_start();
        redraw_scrollback(&c);
        const char *rev = strstr(cap_end(), "\033[7m");
        if (!rev || strncmp(rev + 4, want, 7) != 0) ASSERT(false, "selection is on its row");
        selection_clear(&c);

        /* Scrolled to the very top, the oldest line is the first row. */
        scroll_up(&c, 1000);
        cap_start();
        redraw_scrollback(&c);
        scr_play(cap_end());
        if (n < 70 && strncmp(row(top), "line 0 ", 7) != 0) ASSERT(false, "oldest line on top");
        ctx_free(&c);
    }
    ASSERT(true, "heights 4 to 60 checked");
}

static void test_prompts(void) {
    SECTION("search and rename prompts stay visible (ZT-083)");
    zt_ctx c;
    ctx_init(&c, 24, 80);
    rx(&c, "battery low\n");
    c.tui.search_mode = true;
    memcpy(c.tui.search_buf, "batt", 5);
    c.tui.search_len = 4;
    cap_start();
    draw_input(&c); /* what every repaint calls */
    scr_play(cap_end());
    ASSERT(!strcmp(row(24), " search \xe2\x80\xba batt"), "search text survives a repaint");
    c.tui.search_mode = false;
    c.tui.rename_mode = true;
    memcpy(c.tui.rename_buf, "new.log", 8);
    c.tui.rename_len = 7;
    cap_start();
    draw_input(&c);
    scr_play(cap_end());
    ASSERT(!strcmp(row(24), " rename \xe2\x80\xba new.log"), "rename text survives a repaint");
    ctx_free(&c);
}

static void test_mouse_rows(void) {
    SECTION("mouse rows follow the layout");
    zt_ctx c;
    ctx_init(&c, 24, 80);
    for (int i = 0; i < 40; i++)
        rx(&c, "some text\n");
    handle_stdin_chunk(&c, (const unsigned char *)"\033[<0;3;2M", 9);
    ASSERT(!c.tui.sel_dragging, "a press on the rule does not start a selection");
    handle_stdin_chunk(&c, (const unsigned char *)"\033[<0;3;3M", 9);
    ASSERT(c.tui.sel_dragging && c.tui.sel_anchor_line == zt_body_rows(&c) - 1,
           "a press on the first output row selects its line");
    ctx_free(&c);
}

static void test_theme(void) {
    SECTION("theme");
    zt_ctx c;
    ctx_init(&c, 24, 80);
    setenv("TERM", "xterm-256color", 1);
    setenv("COLORTERM", "truecolor", 1);
    theme_init(&c);
    ASSERT(c.tui.depth == ZT_DEPTH_TRUE && strstr(th(&c, ZT_ROLE_ACCENT), "38;2;"), "truecolor");
    unsetenv("COLORTERM");
    theme_init(&c);
    ASSERT(c.tui.depth == ZT_DEPTH_256 && strstr(th(&c, ZT_ROLE_ACCENT), "38;5;"), "256 colours");
    setenv("TERM", "linux", 1);
    theme_init(&c);
    ASSERT(c.tui.depth == ZT_DEPTH_16 && !strstr(th(&c, ZT_ROLE_ACCENT), "38;"), "16 colours");
    setenv("TERM", "dumb", 1);
    theme_init(&c);
    ASSERT(c.tui.depth == ZT_DEPTH_NONE, "no colours on a dumb terminal");

    int bad = 0;
    for (int d = 0; d < ZT_DEPTH__COUNT; d++) {
        c.tui.depth = (zt_depth)d;
        for (int r = 0; r < ZT_ROLE__COUNT; r++) {
            const char *s = th(&c, (zt_role)r);
            if (strncmp(s, "\033[0", 3) != 0 || strstr(s, "48;") || visible_len(s) != 0) bad++;
            if (d == ZT_DEPTH_NONE && (strstr(s, ";3") || strstr(s, ";9"))) bad++;
        }
    }
    ASSERT(bad == 0, "every role resets first, sets no background, and has no width");
    ctx_free(&c);
}

static void test_hex(void) {
    SECTION("hex dump");
    zt_ctx c;
    ctx_init(&c, 24, 80);
    c.tui.depth     = ZT_DEPTH_TRUE;
    c.log.hex_mode  = true;
    const char in[] = "AB\x01\x80" "C\x02\x81" "D\x03\x82" "E\x04\x83" "F\x05\x84";
    cap_start();
    ob_cstr("\033[3;1H\0337");
    render_rx(&c, (const unsigned char *)in, 16);
    scr_play(cap_end());
    ASSERT(!strcmp(row(3), "00000000  41 42 01 80 43 02 81 44  03 82 45 04 83 46 05 84  "
                           "|AB..C..D..E..F..|"),
           "row text and columns, with a colour change on every byte");
    ASSERT(g_overflow == 0, "fits 80 columns");
    ctx_free(&c);
}

int main(void) {
    int nul = open("/dev/null", O_WRONLY);
    if (nul < 0 || dup2(nul, STDOUT_FILENO) < 0) return 1;
    ob_set_record_callback(tap);
    test_status_bar();
    test_status_bar_fits();
    test_geometry();
    test_prompts();
    test_mouse_rows();
    test_theme();
    test_hex();
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
