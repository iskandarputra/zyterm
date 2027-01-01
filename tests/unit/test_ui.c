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

static void test_search(void) {
    SECTION("search ignores case, and shows a match on the newest line (ZT-089)");
    ASSERT(search_match("Boot FAILED", "failed"), "lower case finds any case");
    ASSERT(search_match("Boot FAILED", "FAIL"), "capitals match exactly");
    ASSERT(!search_match("boot failed", "FAIL"), "capitals do not match lower case");
    ASSERT(!search_match("boot", "booted"), "longer than the line");

    zt_ctx c;
    ctx_init(&c, 24, 80);
    for (int i = 0; i < 60; i++)
        rx(&c, "filler\n");
    rx(&c, "the Newest line\n");
    handle_stdin_chunk(&c, (const unsigned char *)"\001/newest\r", 9);
    cap_start();
    redraw_scrollback(&c);
    draw_input(&c);
    scr_play(cap_end());
    ASSERT(!strncmp(row(23), "the Newest line", 15), "the match is on screen");
    ASSERT(strstr(row(24), "n older match") != NULL, "the bar says what n does");
    handle_stdin_chunk(&c, (const unsigned char *)"n", 1);
    ASSERT(c.tui.input_len == 0, "n looks for the next match, it is not typed");
    rx(&c, "more output\n");
    ASSERT(c.tui.sb_offset == 1, "the match holds still while output arrives");
    handle_stdin_chunk(&c, (const unsigned char *)"\033", 1);
    handle_stdin_chunk(&c, (const unsigned char *)"n", 1);
    ASSERT(c.tui.input_len == 1 && c.tui.sb_offset == 0, "after esc, n is typed again");
    ctx_free(&c);

    ctx_init(&c, 24, 80); /* less than one screen of history */
    rx(&c, "one Alpha\ntwo\nthree alpha\n");
    handle_stdin_chunk(&c, (const unsigned char *)"\001/alpha\rn", 9);
    ASSERT(c.tui.input_len == 0 && c.tui.search_line == 3, "n works with a short history");
    ctx_free(&c);
}

static void test_scrollbar(void) {
    SECTION("scrollbar only while scrolled back (ZT-090)");
    zt_ctx c;
    ctx_init(&c, 24, 80);
    for (int i = 0; i < 60; i++)
        rx(&c, "text\n");
    cap_start();
    redraw_scrollback(&c);
    scr_play(cap_end());
    ASSERT(!strcmp(row(10), "text"), "none in the live view");
    scroll_up(&c, 5);
    cap_start();
    redraw_scrollback(&c);
    scr_play(cap_end());
    ASSERT(strcmp(row(10), "text") != 0, "shown while scrolled back");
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

/* Every pop-up, by number. */
static void open_dialog(zt_ctx *c, int which) {
    c->tui.popup_active = false;
    c->tui.dialog_page  = 0;
    switch (which) {
    case 0: draw_cmd_popup(c); break;
    case 1: draw_keybind_popup(c); break;
    case 2:
    case 3:
    case 4:
    case 5:
        c->tui.settings_page = which - 2;
        draw_settings_page(c);
        break;
    case 6: draw_disconnect_popup(c, 2); break;
    case 7: bookmark_list_draw(c); break;
    default:
        c->tui.fuzzy_mode = true;
        fuzzy_draw(c);
        break;
    }
}
static bool on_screen(const char *s) {
    for (int r = 1; r <= g_rows; r++)
        if (strstr(row(r), s)) return true;
    return false;
}

static void test_dialogs(void) {
    SECTION("pop-ups");
    int bad = 0, broken = 0;
    for (int which = 0; which < 9; which++) {
        for (int rows = 4; rows <= 60; rows += rows < 26 ? 1 : 7) {
            for (int cols = 20; cols <= 200; cols += cols < 84 ? 3 : 29) {
                zt_ctx c;
                ctx_init(&c, rows, cols);
                c.serial.device = "/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A50285BI-port0";
                c.log.path      = "/a/long/path/to/some/log/file/that/does/not/fit/board.log";
                for (int i = 0; i < 40; i++)
                    bookmark_add(&c, i, "a note that is rather long for a narrow screen");
                cap_start();
                open_dialog(&c, which);
                scr_play(cap_end());
                /* Row 1 and the input row belong to somebody else. */
                if (g_overflow || *row(1) || *row(rows)) bad++;
                /* Each side border is intact: text never ran over it. */
                if (rows - 2 >= 3 && cols - 2 >= 12)
                    for (int r = c.tui.dialog_top + 1;
                         r < c.tui.dialog_top + c.tui.dialog_h - 1; r++)
                        if (strcmp(g_scr[r][c.tui.dialog_left + c.tui.dialog_w - 1],
                                   "\xe2\x94\x82") != 0)
                            broken++;
                for (int i = c.log.bookmark_count; i > 0; i--)
                    bookmark_remove(&c, i - 1);
                ctx_free(&c);
            }
        }
    }
    ASSERT(bad == 0, "no pop-up leaves the output area at any size");
    ASSERT(broken == 0, "long text is cut before the border");

    zt_ctx c;
    ctx_init(&c, 24, 80);
    handle_stdin_chunk(&c, (const unsigned char *)"\001", 1);
    cap_start();
    handle_stdin_chunk(&c, (const unsigned char *)"?", 1);
    scr_play(cap_end());
    ASSERT(c.tui.dialog_pages == 1 && on_screen("raw mode") && !on_screen("esc cancel") && on_screen("copy again") &&
               on_screen("F1-F12"),
           "the whole key list fits 80x24 (ZT-085)");
    handle_stdin_chunk(&c, (const unsigned char *)" ", 1);
    ASSERT(!c.tui.keybind_visible && !c.tui.popup_active, "any key closes a one-page list");
    ctx_free(&c);

    /* Smaller screens page through it, and every key turns up. */
    ctx_init(&c, 14, 50);
    handle_stdin_chunk(&c, (const unsigned char *)"\001", 1);
    bool first = false, last = false;
    cap_start();
    handle_stdin_chunk(&c, (const unsigned char *)"?", 1);
    scr_play(cap_end());
    int pages = c.tui.dialog_pages;
    for (int i = 0; i < pages; i++) {
        first |= on_screen("q x");
        last |= on_screen("copy again");
        cap_start();
        handle_stdin_chunk(&c, (const unsigned char *)"\033[C", 3);
        scr_play(cap_end());
    }
    ASSERT(pages > 1 && first && last && c.tui.keybind_visible, "small screens get pages");
    cap_start();
    handle_stdin_chunk(&c, (const unsigned char *)"q", 1);
    const char *out = cap_end();
    ASSERT(!c.tui.keybind_visible && strstr(out, "\033[?25h"),
           "closing a pop-up brings the cursor back (ZT-084)");
    ctx_free(&c);

    ctx_init(&c, 24, 80);
    c.proto.crc_mode = ZT_CRC_CCITT;
    cap_start();
    open_dialog(&c, 2);
    scr_play(cap_end());
    ASSERT(on_screen("ccitt") && !on_screen("CRC-8"), "settings name the CRC correctly (ZT-086)");
    ctx_free(&c);
}

static size_t g_tx;
static void   count_tx(zt_ctx *c, const unsigned char *b, size_t n) {
    (void)c;
    (void)b;
    g_tx += n;
}
static void test_hint(void) {
    SECTION("input hint");
    zt_ctx c;
    ctx_init(&c, 24, 80);
    cap_start();
    draw_input(&c);
    scr_play(cap_end());
    ASSERT(strstr(row(24), "ctrl+a commands") != NULL, "shown while the line is empty");
    ASSERT(c.tui.input_len == 0, "not part of the input");
    c.core.tx_direct = count_tx;
    handle_stdin_chunk(&c, (const unsigned char *)"x", 1);
    cap_start();
    draw_input(&c);
    scr_play(cap_end());
    ASSERT(!strcmp(row(24), " \xe2\x80\xba x"), "gone once something is typed");
    handle_stdin_chunk(&c, (const unsigned char *)"\177", 1);
    c.tui.disconnected = true;
    cap_start();
    draw_input(&c);
    scr_play(cap_end());
    ASSERT(strstr(row(24), "retry now") != NULL, "fits the situation");
    const char *h = history_at(&c, 1);
    ASSERT(!h || !strstr(h, "ctrl"), "never in the history");
    ctx_free(&c);
}

static const char *shown(zt_ctx *c, const char *line) {
    cap_start();
    emit_colored_line(c, (const unsigned char *)line, strlen(line));
    return cap_end();
}
static void test_line_colours(void) {
    SECTION("log colours");
    zt_ctx c;
    ctx_init(&c, 24, 80);
    c.tui.depth = ZT_DEPTH_TRUE;
    char want[256];
    snprintf(want, sizeof want, "[00:01] %s<err>\033[0m i2c: timeout", th(&c, ZT_ROLE_ERR));
    ASSERT(!strcmp(shown(&c, "[00:01] <err> i2c: timeout"), want), "only the tag is coloured");
    snprintf(want, sizeof want, "%sW:\033[0m low", th(&c, ZT_ROLE_WARN));
    ASSERT(!strcmp(shown(&c, "W: low"), want), "short tags too");
    snprintf(want, sizeof want, "%s<dbg> tick\033[0m", th(&c, ZT_ROLE_MUTED));
    ASSERT(!strcmp(shown(&c, "<dbg> tick"), want), "debug lines stand back whole");
    const char *own = "\033[1;33m<wrn> battery\033[0m";
    ASSERT(!strcmp(shown(&c, own), own), "device colours pass byte for byte");
    own = "E: \033[36mcyan\033[0m";
    ASSERT(!strcmp(shown(&c, own), own), "also when the tag itself is plain");
    ASSERT(!strcmp(shown(&c, "plain <err> text"), "plain <err> text"), "no tag, no colour");
    c.log.watch[0]    = "panic";
    c.log.watch_count = 1;
    snprintf(want, sizeof want, "%skernel panic\033[0m", th_watch(&c, 0));
    ASSERT(!strcmp(shown(&c, "kernel panic"), want), "watch highlight survives a redraw (ZT-087)");
    c.proto.color_on  = false;
    c.log.watch_count = 0;
    ASSERT(!strcmp(shown(&c, "<err> x"), "<err> x"), "colour off");
    ctx_free(&c);
}

static void test_sync(void) {
    SECTION("synchronized frames are always closed");
    zt_ctx c;
    ctx_init(&c, 24, 80);
    cap_start();
    apply_layout(&c);
    open_dialog(&c, 1);
    open_dialog(&c, 2);
    int         open = 0, worst = 0;
    const char *p    = cap_end();
    for (; (p = strstr(p, "\033[?2026")); p += 8) {
        open += p[7] == 'h' ? 1 : -1;
        if (open < 0 || open > 1) worst++;
    }
    ASSERT(open == 0 && worst == 0, "begin and end codes alternate");
    ctx_free(&c);
}

/* Any SGR parameter that selects a colour: 30-49, 90-107. */
static bool sends_colour(const char *p) {
    while ((p = strstr(p, "\033["))) {
        p += 2;
        const char *e = p + strspn(p, "0123456789;");
        if (*e == 'm')
            for (const char *q = p; q < e; q++) {
                int v = (int)strtol(q, (char **)&q, 10);
                if ((v >= 30 && v <= 49) || (v >= 90 && v <= 107)) return true;
            }
    }
    return false;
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

    unsetenv("COLORTERM");
    setenv("TERM", "xterm-256color", 1);
    setenv("NO_COLOR", "1", 1);
    theme_init(&c);
    ASSERT(c.tui.theme == ZT_THEME_MONO && c.tui.depth == ZT_DEPTH_NONE, "NO_COLOR means mono");
    theme_set(&c, ZT_THEME_LIGHT);
    ASSERT(c.tui.depth == ZT_DEPTH_256, "an explicit theme wins over NO_COLOR");
    setenv("NO_COLOR", "", 1);
    theme_init(&c);
    ASSERT(c.tui.theme == ZT_THEME_DARK, "an empty NO_COLOR does not count");
    unsetenv("NO_COLOR");
    zt_theme t = ZT_THEME_DARK;
    ASSERT(theme_parse("light", &t) && t == ZT_THEME_LIGHT && !theme_parse("pink", &t),
           "theme names");

    /* A whole session in mono sends no colour of ours; a device's own still pass. */
    theme_set(&c, ZT_THEME_MONO);
    c.log.watch[0]    = "low";
    c.log.watch_count = 1;
    c.proto.show_ts   = true;
    cap_start();
    apply_layout(&c);
    rx(&c, "<err> bad\n<wrn> battery low\n");
    redraw_scrollback(&c);
    for (int i = 0; i < 9; i++)
        if (i != 7) open_dialog(&c, i);
    c.log.hex_mode = true;
    rx(&c, "0123456789abcdef");
    ASSERT(!sends_colour(cap_end()), "mono sends no colour codes");
    c.tui.keybind_visible = c.tui.fuzzy_mode = false;
    c.log.hex_mode    = false;
    c.log.watch_count = 0;
    cap_start();
    c.tui.popup_active = false;
    rx(&c, "\033[32mgreen\033[0m\n");
    ASSERT(strstr(cap_end(), "\033[32mgreen") != NULL, "mono leaves device colours alone");

    /* Settings cycles through the themes. */
    theme_set(&c, ZT_THEME_DARK);
    c.tui.settings_mode = true;
    c.tui.settings_page = 1;
    handle_stdin_chunk(&c, (const unsigned char *)"i", 1);
    ASSERT(c.tui.theme == ZT_THEME_LIGHT, "settings changes the theme");
    c.tui.settings_mode = false;

    int bad = 0;
    for (int d = 0; d < ZT_DEPTH__COUNT * 2; d++) {
        c.tui.theme = d % 2 ? ZT_THEME_LIGHT : ZT_THEME_DARK;
        c.tui.depth = (zt_depth)(d / 2);
        for (int r = 0; r < ZT_ROLE__COUNT; r++) {
            const char *s = th(&c, (zt_role)r);
            if (strncmp(s, "\033[0", 3) != 0 || strstr(s, "48;") || visible_len(s) != 0) bad++;
            if (c.tui.depth == ZT_DEPTH_NONE && (strstr(s, ";3") || strstr(s, ";9"))) bad++;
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
    test_search();
    test_scrollbar();
    test_mouse_rows();
    test_dialogs();
    test_hint();
    test_line_colours();
    test_sync();
    test_theme();
    test_hex();
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
