/**
 * @file    ui_hud.c
 * @brief Status bar + input bar + screen layout
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/tui.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------ HUD -------------------------------------- */

void fmt_bytes(uint64_t v, char *out, size_t cap) {
    static const char *u[] = {"B", "K", "M", "G", "T"};
    double             d   = (double)v;
    size_t             i   = 0;
    while (d >= 1024.0 && i < 4) {
        d /= 1024.0;
        i++;
    }
    if (i == 0)
        snprintf(out, cap, "%llu%s", (unsigned long long)v, u[i]);
    else
        snprintf(out, cap, "%.1f%s", d, u[i]);
}
void fmt_hms(double sec, char *out, size_t cap) {
    unsigned long s = (unsigned long)sec;
    snprintf(out, cap, "%02lu:%02lu:%02lu", s / 3600UL, (s / 60UL) % 60UL, s % 60UL);
}
void query_winsize(zt_ctx *c) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 3 && ws.ws_col > 0) {
        c->tui.rows = ws.ws_row;
        c->tui.cols = ws.ws_col;
    } else {
        c->tui.rows = 24;
        c->tui.cols = 80;
    }
}

/* Visible column width, skipping CSI/OSC escape runs. Treats every UTF-8
 * code-point as 1 cell — callers MUST only use single-width glyphs (ASCII
 * plus box-drawing, arrows, chevrons from U+2500..U+27BF etc). Emoji
 * presentation glyphs (e.g. ⚡ U+26A1) are NOT safe here. */
int visible_len(const char *s) {
    int n = 0;
    while (*s) {
        unsigned char ch = (unsigned char)*s;
        if (ch == 0x1B) {
            s++;
            if (*s == '[') {
                s++;
                while (*s && !((*s >= '@' && *s <= '~')))
                    s++;
                if (*s) s++;
            } else if (*s)
                s++;
        } else if (ch < 0x80) {
            n++;
            s++;
        } else {
            /* UTF-8 lead byte: count as 1 cell, then skip its continuation
             * bytes — but stop at NUL so a sequence truncated mid-glyph (e.g.
             * by an snprintf into a fixed buffer) can't step past the
             * terminator into an out-of-bounds read (ZT-042). */
            n++;
            int seq = ((ch & 0xE0) == 0xC0)   ? 2
                      : ((ch & 0xF0) == 0xE0) ? 3
                      : ((ch & 0xF8) == 0xF0) ? 4
                                              : 1;
            s++; /* consume the lead byte */
            for (int k = 1; k < seq && *s; k++)
                s++;
        }
    }
    return n;
}

/* ── Status bar ──
 *
 * The bar is a list of items. Each one is plain text plus a colour role, so its
 * width is known before anything is drawn. When the terminal is too narrow the
 * least important items go first (highest `prio`); what remains is clipped. The
 * two halves can therefore never overlap. */
typedef struct {
    char        text[128];
    const char *lead; /* optional one-cell glyph drawn before the text */
    zt_role     role, lead_role;
    int         prio; /* 1 = never dropped, larger = dropped earlier  */
    bool        right;
} hud_item;

enum { P_DEVICE = 1, P_ALERT, P_LINE, P_RATE, P_SPARK, P_MODE, P_UPTIME, P_FILE, P_TOTALS };

#define HUD_MAX   20
#define HUD_SPARK 16 /* samples shown, newest last (0.25 s each) */
#define HUD_GAP   2

static hud_item *hud_add(hud_item *v, int *n, int prio, bool right, zt_role role,
                         const char *fmt, ...) __attribute__((format(printf, 6, 7)));
static hud_item *hud_add(hud_item *v, int *n, int prio, bool right, zt_role role,
                         const char *fmt, ...) {
    hud_item *it = &v[*n < HUD_MAX ? (*n)++ : HUD_MAX - 1];
    memset(it, 0, sizeof *it);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(it->text, sizeof it->text, fmt, ap);
    va_end(ap);
    it->prio  = prio;
    it->right = right;
    it->role  = role;
    return it;
}

static int hud_item_width(const hud_item *it) {
    return visible_len(it->text) + (it->lead ? 2 : 0);
}

/* Cells needed by every item, the gaps between them and a one-cell margin. */
static int hud_width(const hud_item *v, int n) {
    int w = 2;
    for (int i = 0; i < n; i++)
        w += hud_item_width(&v[i]) + (i ? HUD_GAP : 0);
    return w;
}

void clip_text(char *s, int cells) {
    if (cells < 1) cells = 1;
    if (visible_len(s) <= cells) return;
    char *p = s;
    for (int i = 0; i < cells - 1 && *p; i++) {
        p++;
        while (((unsigned char)*p & 0xC0) == 0x80)
            p++;
    }
    /* A clipped cell may be a single byte with nothing after it: only write the
     * three-byte ellipsis where the old text leaves room for it. */
    if (strlen(p) >= 3)
        memcpy(p, "\xe2\x80\xa6", 4);
    else
        *p = 0;
}

static int hud_fit(hud_item *v, int n, int cols) {
    while (hud_width(v, n) > cols) {
        int worst = 0;
        for (int i = 1; i < n; i++)
            if (v[i].prio >= v[worst].prio) worst = i;
        if (v[worst].prio <= P_ALERT) break;
        memmove(&v[worst], &v[worst + 1], (size_t)(n - worst - 1) * sizeof v[0]);
        n--;
    }
    /* Only the device and alerts are left. Shorten the longest until they fit,
     * favouring the device name, and give up an alert that would be cut down to
     * something unreadable. */
    for (int over; (over = hud_width(v, n) - cols) > 0;) {
        int pick = 0, best = -1;
        for (int i = 0; i < n; i++) {
            int w = visible_len(v[i].text) - (v[i].prio == P_DEVICE ? 8 : 0);
            if (w > best) {
                best = w;
                pick = i;
            }
        }
        int  w = visible_len(v[pick].text), want = w - over;
        bool device = v[pick].prio == P_DEVICE;
        if (device && (n == 1 || w > 8)) {
            clip_text(v[pick].text, n == 1 || want > 8 ? want : 8);
            if (n == 1) break;
            continue;
        }
        if (device) pick = n - 1; /* as short as it gets: an alert has to go */
        if (device || want < 4) {
            memmove(&v[pick], &v[pick + 1], (size_t)(n - pick - 1) * sizeof v[0]);
            n--;
        } else
            clip_text(v[pick].text, want);
    }
    return n;
}

static void hud_paint(zt_ctx *c, const hud_item *v, int n, bool right) {
    bool first = true;
    for (int i = 0; i < n; i++) {
        if (v[i].right != right) continue;
        if (!first) ob_cstr("  ");
        first = false;
        if (v[i].lead) {
            ob_cstr(th(c, v[i].lead_role));
            ob_cstr(v[i].lead);
            ob_cstr(" ");
        }
        ob_cstr(th(c, v[i].role));
        ob_cstr(v[i].text);
    }
    ob_cstr("\033[0m");
}

/* Port name as people say it: "ttyUSB0", not "/dev/ttyUSB0". */
static const char *short_device(const zt_ctx *c) {
    const char *d = c->serial.device ? c->serial.device : "no device";
    return strncmp(d, "/dev/", 5) == 0 && d[5] ? d + 5 : d;
}

void draw_hud(zt_ctx *c) {
    struct timespec t;
    now(&t);
    double dt = ts_diff_sec(&t, &c->core.t_last_hud);
    if (dt >= 0.25) {
        uint64_t d           = c->core.rx_bytes - c->tui.rx_bytes_last;
        double   inst        = (double)d / dt;
        c->tui.rx_bps        = c->tui.rx_bps * 0.6 + inst * 0.4;
        c->tui.rx_bytes_last = c->core.rx_bytes;
        c->core.t_last_hud   = t;
        sparkline_push(c, (uint64_t)inst);
    }

    hud_item v[HUD_MAX];
    int      n    = 0;
    bool     down = c->tui.disconnected;

    /* ── left: what we are connected to, and how busy it is ── */
    hud_item *dev  = hud_add(v, &n, P_DEVICE, false, ZT_ROLE_STRONG, "%s", short_device(c));
    dev->lead      = down ? "\xe2\x97\x8b" : "\xe2\x97\x8f"; /* ○ / ● */
    dev->lead_role = down ? ZT_ROLE_WARN : ZT_ROLE_OK;
    char bus[48];
    if (c->proto.can || c->proto.itm.on) {
        (c->proto.can ? can_status : itm_status)(c, bus, sizeof bus);
        hud_add(v, &n, P_LINE, false, ZT_ROLE_MUTED, "%s", bus);
    } else if (!c->serial.is_socket && !c->core.replay_path)
        hud_add(v, &n, P_LINE, false, ZT_ROLE_MUTED, "%u %d%c%d", c->serial.baud,
                c->serial.data_bits, toupper((unsigned char)c->serial.parity),
                c->serial.stop_bits);
    char spark[ZT_SPARK_HIST * 3 + 4], num[16], num2[16];
    sparkline_render(c, spark, sizeof spark);
    size_t sl = strlen(spark);
    hud_add(v, &n, P_SPARK, false, ZT_ROLE_ACCENT, "%s",
            sl > HUD_SPARK * 3 ? spark + sl - HUD_SPARK * 3 : spark);
    fmt_bytes((uint64_t)c->tui.rx_bps, num, sizeof num);
    hud_add(v, &n, P_RATE, false, ZT_ROLE_TEXT, "%s/s", num);
    fmt_bytes(c->core.rx_bytes, num, sizeof num);
    fmt_bytes(c->core.tx_bytes, num2, sizeof num2);
    hud_add(v, &n, P_TOTALS, false, ZT_ROLE_MUTED, "\xe2\x86\x93%s  \xe2\x86\x91%s  %llu lines",
            num, num2, (unsigned long long)c->core.rx_lines);

    if (c->ext.settings_file[0])
        hud_add(v, &n, P_FILE, false, ZT_ROLE_MUTED, "%s", c->ext.settings_file);

    /* ── right: messages, then states that need attention, then modes ── */
    if (c->tui.flash[0] &&
        (t.tv_sec < c->tui.flash_until.tv_sec ||
         (t.tv_sec == c->tui.flash_until.tv_sec && t.tv_nsec < c->tui.flash_until.tv_nsec)))
        hud_add(v, &n, P_ALERT, true, ZT_ROLE_ACCENT, "%s", c->tui.flash);
    /* Stays visible while the reconnect loop runs, even when its dialog is
     * hidden so the operator can read the history (see run_reconnect_loop). */
    if (down)
        hud_add(v, &n, P_ALERT, true, ZT_ROLE_WARN, "%s",
                c->tui.never_connected ? "WAITING" : "LINK LOST");
    if (c->xfer.active && c->xfer.text) {
        int pct = c->xfer.total ? (int)(c->xfer.done * 100 / c->xfer.total) : 0;
        hud_add(v, &n, P_ALERT, true, ZT_ROLE_ACCENT, "SENDING %d%%", pct);
    }
    if (c->core.paused) hud_add(v, &n, P_ALERT, true, ZT_ROLE_WARN, "PAUSED");
    unsigned long long dropped =
        atomic_load_explicit(&c->serial.spsc_dropped, memory_order_relaxed);
    if (dropped > 0) {
        fmt_bytes(dropped, num, sizeof num);
        hud_add(v, &n, P_ALERT, true, ZT_ROLE_ERR, "dropped %s", num);
    }
    if (c->tui.sb_offset > 0) {
        int max = c->log.sb_count - zt_body_rows(c);
        hud_add(v, &n, P_MODE, true, ZT_ROLE_ACCENT, "SCROLL %d%%",
                max > 0 && c->tui.sb_offset < max ? c->tui.sb_offset * 100 / max : 100);
    }
    if (c->ext.script_at[0])
        hud_add(v, &n, P_MODE, true, ZT_ROLE_ACCENT, "SCRIPT %s", c->ext.script_at);
    if (c->log.hex_mode) hud_add(v, &n, P_MODE, true, ZT_ROLE_MUTED, "HEX");
    if (c->proto.local_echo) hud_add(v, &n, P_MODE, true, ZT_ROLE_MUTED, "ECHO");
    if (c->proto.show_ts) hud_add(v, &n, P_MODE, true, ZT_ROLE_MUTED, "TIME");
    if (c->log.fd >= 0) hud_add(v, &n, P_MODE, true, ZT_ROLE_OK, "LOG");
    char up[32];
    fmt_hms(ts_diff_sec(&t, &c->core.t_start), up, sizeof up);
    hud_add(v, &n, P_UPTIME, true, ZT_ROLE_MUTED, "%s", up);

    n = hud_fit(v, n, c->tui.cols);

    /* NOTE: cursor visibility is not touched here. Toggling it every frame makes
     * it blink on real terminals; mid-frame moves are silent. */
    ob_cstr("\033[1;1H\033[0m\033[2K ");
    hud_paint(c, v, n, false);
    int rw = 0;
    for (int i = 0; i < n; i++)
        if (v[i].right) rw += hud_item_width(&v[i]) + (rw ? HUD_GAP : 0);
    if (rw > 0) {
        char mv[32];
        snprintf(mv, sizeof mv, "\033[1;%dH", c->tui.cols - rw);
        ob_cstr(mv);
        hud_paint(c, v, n, true);
    }
}

/* ------------------------------ input bar -------------------------------- */

/* Build the input prompt. All glyphs are single-cell, so visible_len() — which counts every
 * code-point as 1 — returns the exact display column width used for cursor placement. */
size_t build_prompt(zt_ctx *c, char *buf, size_t cap) {
    snprintf(buf, cap, " %s%s\xe2\x80\xba\033[0m ", th(c, ZT_ROLE_ACCENT),
             c->tui.command_mode ? "command " : ""); /* › */
    return (size_t)visible_len(buf);
}

/* What to press next, shown while the input bar is empty. Only drawn, never put
 * in the input buffer, so it cannot be sent, logged or recalled. */
static const char *input_hint(const zt_ctx *c) {
    if (c->tui.command_mode) return "";
    if (c->xfer.active) return "sending   esc stop";
    if (c->tui.disconnected) return "ctrl+a r retry now   ctrl+a x quit";
    if (c->proto.passthrough) return "raw passthrough   ~. to leave";
    if (c->core.paused) return "ctrl+a p resume";
    if (c->tui.search_nav) return "n older match   N newer   esc done";
    if (c->tui.sb_offset > 0) return "pgdn newer   ctrl+a / search";
    return "ctrl+a commands   ctrl+a / search";
}

void draw_input(zt_ctx *c) {
    if (c->tui.rows < 2) return;
    /* A prompt owns the bar while it is open. Drawing the normal input over it
     * hid what the operator was typing (ZT-083). */
    if (c->tui.search_mode) {
        draw_search_bar(c);
        return;
    }
    if (c->tui.rename_mode) {
        draw_rename_bar(c);
        return;
    }
    if (c->xfer.ask == 1) {
        draw_xfer_bar(c);
        return;
    }
    char head[32];
    int  hn = snprintf(head, sizeof head, "\033[%d;1H\033[2K", c->tui.rows);
    if (hn > 0) ob_write(head, (size_t)hn);

    char   pbuf[256];
    size_t pvis = build_prompt(c, pbuf, sizeof pbuf);
    ob_cstr(pbuf);

    size_t cols       = (size_t)c->tui.cols;
    size_t avail      = (pvis + 2 < cols) ? cols - pvis - 1 : 8;

    size_t cursor_abs = c->tui.sent_len + c->tui.cursor;
    size_t start      = 0;
    if (c->tui.input_len > avail) {
        if (cursor_abs > avail / 2) start = cursor_abs - avail / 2;
        if (start + avail > c->tui.input_len) start = c->tui.input_len - avail;
    }

    if (c->tui.input_len == 0 && avail > 1) {
        char hint[64];
        snprintf(hint, sizeof hint, "%s", input_hint(c));
        clip_text(hint, (int)avail - 1);
        ob_cstr(" "); /* keeps the block cursor off the text */
        ob_cstr(th(c, ZT_ROLE_MUTED));
        ob_cstr(hint);
    }

    bool in_sent = false, in_unsent = false;
    for (size_t i = start; i < c->tui.input_len && (i - start) < avail; i++) {
        unsigned char ch = c->tui.input_buf[i];
        unsigned char r  = (ch >= 0x20 && ch < 0x7f) ? ch : '.';
        if (i < c->tui.sent_len) {
            if (!in_sent) {
                ob_cstr(th(c, ZT_ROLE_MUTED));
                in_sent   = true;
                in_unsent = false;
            }
        } else {
            if (!in_unsent) {
                ob_cstr(th(c, ZT_ROLE_TEXT));
                in_unsent = true;
                in_sent   = false;
            }
        }
        ob_write(&r, 1);
    }
    ob_cstr("\033[0m");

    /* place cursor right after the last displayed char.
     * No \e[?25h here — see draw_hud comment; cursor visibility is
     * managed once at startup/teardown, never per frame. */
    size_t curs_col = pvis + 1;
    if (c->tui.input_len > 0) {
        size_t displayed = c->tui.input_len - start;
        if (displayed > avail) displayed = avail;
        size_t cursor_in_text = cursor_abs - start;
        if (cursor_in_text > displayed) cursor_in_text = displayed;
        curs_col = pvis + cursor_in_text + 1;
    }
    char mv[32];
    int  mvn = snprintf(mv, sizeof mv, "\033[%d;%zuH", c->tui.rows, curs_col);
    if (mvn > 0) ob_write(mv, (size_t)mvn);

    /* Push input state to HTTP peers so the web input bar stays in sync — via
     * the ctx sink (wired to http_notify_input) so tui doesn't name net. */
    if (c->core.input_notify) c->core.input_notify(c);
}

/* Thin rule between the status bar and the output, when there is room. */
void draw_rule(zt_ctx *c) {
    if (zt_body_top(c) < 3) return;
    ob_cstr("\033[2;1H");
    ob_cstr(th(c, ZT_ROLE_FAINT));
    for (int i = 0; i < c->tui.cols; i++)
        ob_cstr("\xe2\x94\x80");
    ob_cstr("\033[0m");
}

void ui_open(zt_ctx *c) {
    setup_stdin_raw();
    /* A session must not be held up by a terminal that stopped reading. The flag
     * is undone by restore_terminal(). */
    if (c->net.background && zt_g_stdin_saved)
        fcntl(STDIN_FILENO, F_SETFL, zt_g_orig_stdin_fl | O_NONBLOCK);
    query_winsize(c);

    /* alt screen + SGR mouse tracking + cursor on (managed once here,
     * never per frame — see draw_hud()/draw_input() comments).
     *   1000 = button events (press/release + wheel)
     *   1002 = also report motion while a button is held (drag)
     *   1006 = SGR extended coords (reliable beyond col 223)
     *   ?25h cursor visible
     *   ?12l stop the cursor from blinking (AT&T 610). On terminals
     *        that ignore ?12l (rare), the DECSCUSR "2 q" below also
     *        forces a steady block. Without these the input-bar caret
     *        flickers at the terminal's default 1–2 Hz blink rate
     *        which the user perceives as UI jitter on every keystroke.
     *   2 q  DECSCUSR steady block style.
     * Mouse tracking is ON by default. zyterm captures every click,
     * drag and wheel event so we can offer:
     *   • wheel-up/down              → scroll scrollback
     *   • left click + drag (body)   → in-app text selection (cells
     *                                   highlighted in reverse video,
     *                                   text copied to system clipboard
     *                                   via OSC 52 on release)
     *   • right click on selection   → re-copy to clipboard
     *   • left drag on right column  → scrollbar jump
     * This is the only way to have wheel scroll AND mouse-driven copy
     * in the same session: with the host terminal owning the mouse, the
     * wheel scrolls the host's (empty alt-screen) scrollback instead of
     * ours. Toggle OFF with Ctrl+A m to fall back to native host-terminal
     * selection (no app-level wheel/scrollbar drag, no OSC 52 copy). */
    (void)zt_write_cstr(STDOUT_FILENO, "\033[?1049h\033[?25h\033[?12l\033[2 q");
    (void)zt_write_cstr(STDOUT_FILENO, ZT_PASTE_ON);
    c->tui.pasting = false; /* a viewer that left in the middle of one */
    if (c->tui.mouse_tracking) (void)zt_write_cstr(STDOUT_FILENO, ZT_MOUSE_ON);
    zt_g_ui_active = true;
    apply_layout(c);
}

void ui_close_dialogs(zt_ctx *c) {
    c->proto.can_view   = false;
    c->tui.command_mode = c->tui.settings_mode = c->tui.lines_mode = false;
    c->tui.search_mode = c->tui.search_nav = false;
    c->tui.bookmark_mode = c->tui.fuzzy_mode = c->tui.rename_mode = false;
    c->xfer.ask                                                   = 0;
    c->tui.popup_active = c->xfer.active && !c->xfer.text;
    c->tui.key_pend_len = 0;
}

void apply_layout(zt_ctx *c) {
    char buf[96];
    if (c->tui.full) return; /* the device owns the screen */
    int top = zt_body_top(c);
    int n   = snprintf(buf, sizeof buf, "\033[?2026h\033[?25h\033[2J\033[%d;%dr\033[%d;1H\0337",
                       top, c->tui.rows - 1, top);
    if (n > 0) ob_write(buf, (size_t)n);
    draw_rule(c);
    c->tui.dialog_h = 0;
    /* The clear above wiped the body: have the next frame bring the history back.
     * Without this every resize, popup close and Ctrl+A command left the screen
     * blank until new data arrived (ZT-072). */
    if (c->log.sb_count > 0) {
        c->tui.sb_redraw = true;
        c->tui.ui_dirty  = true;
    }
    draw_hud(c);
    draw_input(c);
    ob_cstr("\033[?2026l");
    ob_flush();
}
