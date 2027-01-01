/**
 * @file    dialog.c
 * @brief Centred pop-ups: dialog frame, command menu, settings, help
 *
 * A dialog is a list of rows, each with an optional key, a label and an optional
 * value. The frame decides how many columns and pages they need, so a caller
 * never has to know the terminal size.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/tui.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

#define DLG_MAX_COLS 3
#define DLG_KEY_GAP  2 /* between a key and its label       */
#define DLG_COL_GAP  3 /* between two columns of rows       */
#define DLG_CELL     320

typedef struct {
    int key_w, label_w, cell_w; /* widths in cells                     */
    int cols, lines, pages;     /* columns, lines per column, pages    */
} dlg_layout;

static int imax(int a, int b) {
    return a > b ? a : b;
}
static int imin(int a, int b) {
    return a < b ? a : b;
}

static bool is_heading(const zt_row *r) {
    return !r->key && !r->value && r->heading;
}

/* Place row i, given the position after the previous one. A heading gets a blank
 * line above it and never stays alone at the foot of a column. */
static void place(const zt_row *r, int lines, int *col, int *line) {
    if (is_heading(r) && *line > 0) (*line)++;
    if (*line >= lines || (is_heading(r) && lines > 1 && *line >= lines - 1)) {
        (*col)++;
        *line = 0;
    }
}

/* Columns used when each one is @p lines tall. */
static int columns_for(const zt_row *rows, int n, int lines) {
    int col = 0, line = 0;
    for (int i = 0; i < n; i++) {
        place(&rows[i], lines, &col, &line);
        line++;
    }
    return col + 1;
}

static dlg_layout layout_rows(const zt_row *rows, int n, int inner_w, int max_lines, int cols) {
    dlg_layout l       = {0};
    int        value_w = 0, keyed_w = 0, plain_w = 0;
    for (int i = 0; i < n; i++) {
        int label_w = visible_len(rows[i].label);
        if (rows[i].key) l.key_w = imax(l.key_w, visible_len(rows[i].key));
        if (rows[i].value) {
            l.label_w = imax(l.label_w, label_w);
            value_w   = imax(value_w, visible_len(rows[i].value));
        } else if (rows[i].key)
            keyed_w = imax(keyed_w, label_w);
        else
            plain_w = imax(plain_w, label_w);
    }
    int text = imax(keyed_w, value_w ? l.label_w + DLG_COL_GAP + value_w : 0);
    l.cell_w = imin(imax(plain_w, text + (l.key_w ? l.key_w + DLG_KEY_GAP : 0)), inner_w);
    l.cols   = 1;
    while (l.cols < cols && (l.cols + 1) * (l.cell_w + DLG_COL_GAP) - DLG_COL_GAP <= inner_w)
        l.cols++;
    /* The shortest shape that holds everything on one page, else full height. */
    for (l.lines = 1; l.lines < max_lines; l.lines++)
        if (columns_for(rows, n, l.lines) <= l.cols) break;
    int used = columns_for(rows, n, l.lines);
    l.pages  = (used + l.cols - 1) / l.cols;
    if (used < l.cols) l.cols = used;
    return l;
}

static void at(int row, int col) {
    char mv[32];
    snprintf(mv, sizeof mv, "\033[%d;%dH", row, col);
    ob_cstr(mv);
}

static void blanks(int n) {
    while (n-- > 0)
        ob_write(" ", 1);
}

/* Print at most @p cells of @p s in @p role; returns the cells used. */
static int put(zt_ctx *c, zt_role role, const char *s, int cells) {
    if (cells < 1 || !s || !*s) return 0;
    char t[DLG_CELL];
    snprintf(t, sizeof t, "%s", s);
    clip_text(t, cells);
    ob_cstr(th(c, role));
    ob_cstr(t);
    ob_cstr("\033[0m");
    return visible_len(t);
}

/* A horizontal edge with a caption set into it: ╭─ settings ──────╮ */
static void edge(zt_ctx *c, int row, int col, int width, bool top, const char *caption,
                 zt_role role) {
    at(row, col);
    ob_cstr(th(c, ZT_ROLE_FAINT));
    ob_cstr(top ? "\xe2\x95\xad\xe2\x94\x80" : "\xe2\x95\xb0\xe2\x94\x80");
    int used = 2;
    if (caption && *caption && width > 8) {
        ob_cstr(" ");
        used += 2 + put(c, role, caption, width - 6);
        ob_cstr(" ");
        ob_cstr(th(c, ZT_ROLE_FAINT));
    }
    for (; used < width - 1; used++)
        ob_cstr("\xe2\x94\x80");
    ob_cstr(top ? "\xe2\x95\xae\033[0m" : "\xe2\x95\xaf\033[0m");
}

static void put_cell(zt_ctx *c, const zt_row *r, const dlg_layout *l, int row, int col) {
    at(row, col);
    if (is_heading(r)) {
        put(c, ZT_ROLE_MUTED, r->label, l->cell_w);
        return;
    }
    int x = 0;
    if (r->key) {
        x = put(c, ZT_ROLE_ACCENT, r->key, imin(l->key_w, l->cell_w));
        blanks(l->key_w - x);
        x = imax(x, l->key_w);
    }
    if (l->key_w && (r->key || r->value)) {
        x = l->key_w + DLG_KEY_GAP;
        at(row, col + x);
    }
    if (x >= l->cell_w) return;
    put(c, r->value ? ZT_ROLE_MUTED : ZT_ROLE_TEXT, r->label, l->cell_w - x);
    if (r->value) {
        x += l->label_w + DLG_COL_GAP;
        if (x >= l->cell_w) return;
        at(row, col + x);
        put(c, ZT_ROLE_TEXT, r->value, l->cell_w - x);
    }
}

void draw_dialog(zt_ctx *c, const char *title, const zt_row *rows, int n, int columns,
                 int min_width, const char *footer) {
    int room  = c->tui.rows - 2; /* rows between the status bar and the input */
    int outer = c->tui.cols - 2; /* one cell of margin on each side           */
    ob_cstr("\033[?2026h\033[?25l");
    if (room < 3 || outer < 12) { /* no space for a frame: one line must do */
        at(imin(2, c->tui.rows), 1);
        ob_cstr("\033[2K");
        put(c, ZT_ROLE_STRONG, title, c->tui.cols - 1);
        ob_cstr("\033[?2026l");
        c->tui.popup_active = true;
        c->tui.dialog_pages = 1;
        return;
    }
    int        pad = room >= 9 ? 1 : 0; /* blank line inside the top and bottom */
    dlg_layout l   = layout_rows(rows, n, outer - 6, room - 2 - 2 * pad,
                                 imin(imax(columns, 1), DLG_MAX_COLS));
    if (c->tui.dialog_page >= l.pages) c->tui.dialog_page = l.pages - 1;
    if (c->tui.dialog_page < 0) c->tui.dialog_page = 0;
    c->tui.dialog_pages = l.pages;

    char foot[160];
    if (l.pages > 1)
        snprintf(foot, sizeof foot, "%d of %d   \xe2\x86\x90 \xe2\x86\x92 page   %s",
                 c->tui.dialog_page + 1, l.pages, footer);
    else
        snprintf(foot, sizeof foot, "%s", footer);

    int inner = l.cols * (l.cell_w + DLG_COL_GAP) - DLG_COL_GAP;
    inner     = imax(inner, imax(visible_len(title), visible_len(foot)));
    inner     = imin(imax(inner, min_width), outer - 6);
    int w = inner + 6, h = l.lines + 2 * pad + 2;
    int top = 2 + (room - h) / 2, left = 1 + (c->tui.cols - w) / 2;

    /* A smaller dialog than the one on screen would leave the edges of the old one behind. */
    if (c->tui.dialog_h > 0 && (top > c->tui.dialog_top || left > c->tui.dialog_left ||
                                top + h < c->tui.dialog_top + c->tui.dialog_h ||
                                left + w < c->tui.dialog_left + c->tui.dialog_w))
        redraw_scrollback(c);
    c->tui.dialog_top   = top;
    c->tui.dialog_left  = left;
    c->tui.dialog_h     = h;
    c->tui.dialog_w     = w;
    c->tui.popup_active = true;

    edge(c, top, left, w, true, title, ZT_ROLE_STRONG);
    for (int r = top + 1; r < top + h - 1; r++) {
        at(r, left);
        ob_cstr(th(c, ZT_ROLE_FAINT));
        ob_cstr("\xe2\x94\x82\033[0m");
        blanks(w - 2);
        ob_cstr(th(c, ZT_ROLE_FAINT));
        ob_cstr("\xe2\x94\x82\033[0m");
    }
    edge(c, top + h - 1, left, w, false, foot, ZT_ROLE_MUTED);

    int col = 0, line = 0, first = c->tui.dialog_page * l.cols;
    for (int i = 0; i < n; i++) {
        place(&rows[i], l.lines, &col, &line);
        if (col >= first && col < first + l.cols)
            put_cell(c, &rows[i], &l, top + 1 + pad + line,
                     left + 3 + (col - first) * (l.cell_w + DLG_COL_GAP));
        line++;
    }
    ob_cstr("\033[?2026l");
}

bool dialog_page_key(zt_ctx *c, const unsigned char *buf, size_t n) {
    int step = 0;
    if (n == 1 && (buf[0] == ' ' || buf[0] == '\t')) step = 1;
    if (n >= 3 && buf[0] == 0x1B && buf[1] == '[') {
        if (buf[2] == 'C' || buf[2] == 'B' || buf[2] == '6') step = 1;
        if (buf[2] == 'D' || buf[2] == 'A' || buf[2] == '5') step = -1;
    }
    if (!step || c->tui.dialog_pages < 2) return false;
    c->tui.dialog_page =
        (c->tui.dialog_page + step + c->tui.dialog_pages) % c->tui.dialog_pages;
    return true;
}

#define ROWS(a) a, (int)(sizeof(a) / sizeof((a)[0]))

/* Ctrl+A menu: the commands worth a reminder. Ctrl+A ? lists all of them. */
void draw_cmd_popup(zt_ctx *c) {
    static const zt_row rows[] = {
        {.label = "Session", .heading = true},    {.key = "q", .label = "quit"},
        {.key = "p", .label = "pause or resume"}, {.key = "c", .label = "clear screen"},
        {.key = "s", .label = "show stats"},      {.key = "b", .label = "send break"},
        {.key = "r", .label = "reconnect"},       {.key = "d", .label = "detach"},
        {.key = "w", .label = "DTR and RTS"},     {.label = "View", .heading = true},
        {.key = "/", .label = "search"},          {.key = "h", .label = "hex"},
        {.key = "t", .label = "timestamps"},      {.key = "e", .label = "local echo"},
        {.key = "v", .label = "full screen"},     {.key = "m", .label = "mouse capture"},
        {.label = "Log", .heading = true},        {.key = "l", .label = "start or stop"},
        {.key = "n", .label = "rename"},          {.label = "More", .heading = true},
        {.key = "f", .label = "flow control"},    {.key = "u", .label = "send a file"},
        {.key = "U", .label = "receive a file"},  {.key = "z", .label = "run a script"},
        {.key = "a", .label = "send ctrl+a"},     {.key = "o", .label = "settings"},
        {.key = "?", .label = "all keys"},
    };
    c->tui.dialog_page = 0;
    draw_dialog(c, "commands", ROWS(rows), 2, 0, "press a key   esc cancel");
    ob_flush();
}

/* set_flash() moved to core.c (INVARIANTS §8 — cross-cutting notification
 * primitive callable from every layer). Declared in core.h. */

static const char *on_off(bool b) {
    return b ? "on" : "off";
}

/* Settings (Ctrl+A o). A row without a key is for information only: its letter
 * does nothing in handle_settings_key(). */
void draw_settings_page(zt_ctx *c) {
    static const char *const titles[] = {"serial port", "screen", "keyboard and more",
                                         "logging"};
    const int                pages    = (int)(sizeof titles / sizeof titles[0]);
    int                      pg       = c->tui.settings_page % pages;
    char                     a[40], b[40], d[24];
    zt_row                   rows[9];
    int                      n = 0;
#define ROW(k, l, v)                                                                           \
    rows[n++] = (zt_row) {                                                                     \
        .key = (k), .label = (l), .value = (v)                                                 \
    }

    switch (pg) {
    case 0:
        snprintf(a, sizeof a, "%u", c->serial.baud);
        snprintf(b, sizeof b, "%d", c->serial.data_bits);
        snprintf(d, sizeof d, "%d", c->serial.stop_bits);
        ROW(NULL, "device", c->serial.device ? c->serial.device : "none");
        ROW("b", "baud rate", a);
        ROW("c", "data bits", b);
        ROW("d", "parity",
            c->serial.parity == 'e'   ? "even"
            : c->serial.parity == 'o' ? "odd"
                                      : "none");
        ROW("e", "stop bits", d);
        ROW("f", "flow control",
            c->serial.flow == 1   ? "RTS/CTS"
            : c->serial.flow == 2 ? "XON/XOFF"
                                  : "none");
        ROW("g", "frame mode", framing_name(c->proto.mode));
        ROW("h", "CRC", crc_name(c->proto.crc_mode));
        ROW(NULL, "saved settings",
            c->ext.settings_file[0] ? c->ext.settings_file
            : c->ext.profile_name   ? c->ext.profile_name
                                    : "none");
        break;
    case 1:
        ROW("a", "colour log levels", on_off(c->proto.color_on));
        ROW("b", "local echo", on_off(c->proto.local_echo));
        ROW("c", "hex", on_off(c->log.hex_mode));
        ROW("d", "timestamps", on_off(c->proto.show_ts));
        ROW("e", "device colours", on_off(c->proto.sgr_passthrough));
        ROW("f", "raw passthrough", on_off(c->proto.passthrough));
        ROW("g", "hide <dbg> lines", on_off(c->log.mute_dbg));
        ROW("h", "hide <inf> lines", on_off(c->log.mute_inf));
        ROW("i", "theme", theme_name(c->tui.theme));
        break;
    case 2:
        ROW(NULL, "command key", "ctrl+a");
        ROW("b", "mouse capture", on_off(c->tui.mouse_tracking));
        ROW("c", "beep on watch match", on_off(c->log.watch_beep));
        ROW("d", "terminal clipboard (OSC 52)", on_off(c->proto.osc52_enabled));
        ROW("f", "paused", on_off(c->core.paused));
        ROW("g", "reconnect by itself", on_off(c->core.reconnect));
        break;
    default:
        if (c->log.max_bytes > 0)
            snprintf(a, sizeof a, "%llu bytes", (unsigned long long)c->log.max_bytes);
        else
            snprintf(a, sizeof a, "off");
        snprintf(b, sizeof b, "%llu bytes",
                 c->log.fd >= 0 ? (unsigned long long)c->log.bytes : 0ull);
        ROW(NULL, "logging", on_off(c->log.fd >= 0));
        ROW(NULL, "file", c->log.path ? c->log.path : "none");
        ROW("c", "format",
            c->log.format == ZT_LOG_JSON      ? "json"
            : c->log.format == ZT_LOG_RAW     ? "raw"
            : c->log.format == ZT_LOG_CANDUMP ? "candump"
                                              : "text");
        ROW(NULL, "start a new file at", a);
        ROW("e", "timestamp sent lines", on_off(c->proto.tx_ts));
        ROW(NULL, "written", b);
        break;
    }
#undef ROW
    char title[48];
    snprintf(title, sizeof title, "settings   %s   %d of %d", titles[pg], pg + 1, pages);
    c->tui.dialog_page = 0;
    draw_dialog(c, title, rows, n, 1, 46,
                "letter change   \xe2\x86\x90 \xe2\x86\x92 page   s save   esc close");
    ob_flush();
}

/* Control lines (Ctrl+A w). Keys are handled by handle_lines_key(). */
void draw_lines_dialog(zt_ctx *c) {
    unsigned    m     = c->serial.modem_lines;
    const char *owner = serial_rts_owner(c);
    char        rts[64], in[64];
#define HL(bit) ((m & (unsigned)(bit)) ? "high" : "low")
    if (owner)
        snprintf(rts, sizeof rts, "%s, set by %s", HL(TIOCM_RTS), owner);
    else
        snprintf(rts, sizeof rts, "%s", HL(TIOCM_RTS));
    snprintf(in, sizeof in, "CTS %s   DSR %s   DCD %s   RI %s", HL(TIOCM_CTS), HL(TIOCM_DSR),
             HL(TIOCM_CAR), HL(TIOCM_RNG));
    const zt_row rows[] = {
        {.key = "d", .label = "DTR", .value = HL(TIOCM_DTR)},
        {.key = owner ? NULL : "r", .label = "RTS", .value = rts},
        {.key = "D", .label = "pulse DTR", .value = "switch for 100 ms, then back"},
        {.key   = owner ? NULL : "R",
         .label = "pulse RTS",
         .value = "switch for 100 ms, then back"},
        {.label = "from the device", .value = in},
    };
#undef HL
    c->tui.dialog_page = 0;
    c->tui.lines_drawn = m;
    draw_dialog(c, "control lines", ROWS(rows), 1, 46, "letter change   esc close");
    ob_flush();
}

void draw_xfer_dialog(zt_ctx *c) {
    static const zt_row rows[] = {
        {.key = "y", .label = "YMODEM", .value = "keeps name and size; the usual choice"},
        {.key = "x", .label = "XMODEM", .value = "older, no name or size"},
        {.key = "z", .label = "ZMODEM", .value = "uses the lrzsz package"},
        {.key = "t", .label = "text", .value = "line by line, as if typed"}, /* send only */
    };
    char        title[96];
    const char *base = strrchr(c->xfer.path, '/'); /* of a long path, the end matters */
    base             = c->xfer.sending && base ? base + 1 : c->xfer.path;
    snprintf(title, sizeof title, "%s %.60s", c->xfer.sending ? "send" : "receive into", base);
    clip_text(title, 60);
    c->tui.dialog_page = 0;
    draw_dialog(c, title, rows, c->xfer.sending ? 4 : 3, 1, 46,
                "start the other side first   esc cancel");
    ob_flush();
}

void draw_xfer_progress(zt_ctx *c, double elapsed) {
    char   bar[100] = "", amount[96], done[32], total[32], rate[32];
    bool   started  = c->xfer.done > 0;
    double bps      = elapsed > 0.2 ? (double)c->xfer.done / elapsed : 0;
    fmt_bytes(c->xfer.done, done, sizeof done);
    fmt_bytes(c->xfer.total, total, sizeof total);
    if (c->xfer.total > 0) {
        int pct = (int)(c->xfer.done * 100 / c->xfer.total);
        if (pct > 100) pct = 100;
        for (int i = 0; i < 20; i++)
            strcat(bar, i < pct / 5 ? "\xe2\x94\x81" : "\xe2\x94\x80"); /* ━ ─ */
        snprintf(amount, sizeof amount, "%s of %s, %d%%", done, total, pct);
    } else
        snprintf(amount, sizeof amount, "%s", done);
    fmt_bytes((uint64_t)bps, total, sizeof total);
    snprintf(rate, sizeof rate, "%.24s/s", total);
    zt_row rows[4];
    int    n = 0;
    rows[n++] =
        (zt_row){.label = "file", .value = c->xfer.name[0] ? c->xfer.name : "not known yet"};
    rows[n++] = (zt_row){.label = "done", .value = started ? amount : "waiting for the device"};
    if (bar[0]) rows[n++] = (zt_row){.label = "", .value = bar};
    rows[n++]          = (zt_row){.label = "speed", .value = started ? rate : "-"};
    c->tui.dialog_page = 0;
    draw_dialog(c, c->xfer.sending ? "sending" : "receiving", rows, n, 1, 46, "esc cancel");
}

/* Every key (Ctrl+A ? or k). */
void draw_keybind_popup(zt_ctx *c) {
    static const zt_row rows[] = {
        {.label = "After ctrl+a", .heading = true},
        {.key = "q x", .label = "quit"},
        {.key = "p", .label = "pause"},
        {.key = "c", .label = "clear screen"},
        {.key = "s", .label = "show stats"},
        {.key = "o", .label = "settings"},
        {.key = "k ?", .label = "this list"},
        {.key = "/", .label = "search"},
        {.key = "+", .label = "add bookmark"},
        {.key = "[", .label = "bookmarks"},
        {.key = "Y", .label = "copy"},
        {.key = ".", .label = "find command"},
        {.key = "h", .label = "hex"},
        {.key = "t", .label = "timestamps"},
        {.key = "e", .label = "local echo"},
        {.key = "v", .label = "full screen"},
        {.key = "D", .label = "hide <dbg>"},
        {.key = "I", .label = "hide <inf>"},
        {.key = "m", .label = "mouse capture"},
        {.key = "l", .label = "log on or off"},
        {.key = "n", .label = "rename log"},
        {.key = "j", .label = "log format"},
        {.key = "r", .label = "reconnect"},
        {.key = "b", .label = "send break"},
        {.key = "w", .label = "DTR and RTS"},
        {.key = "u U", .label = "send, get file"},
        {.key = "z", .label = "run a script"},
        {.key = "a", .label = "send ctrl+a"},
        {.key = "A", .label = "find baud rate"},
        {.key = "f", .label = "flow control"},
        {.key = "F", .label = "frame mode"},
        {.key = "K", .label = "CRC"},
        {.key = "i", .label = "CAN IDs"},
        {.key = "G", .label = "raw mode"},
        {.label = "Typing", .heading = true},
        {.key = "enter", .label = "send line"},
        {.key = "tab", .label = "complete"},
        {.key = "esc", .label = "clear line"},
        {.key = "\xe2\x86\x91 \xe2\x86\x93", .label = "history"},
        {.key = "\xe2\x86\x90 \xe2\x86\x92", .label = "move cursor"},
        {.key = "F1-F12", .label = "send macro"},
        {.label = "Scrolling", .heading = true},
        {.key = "pgup", .label = "older"},
        {.key = "pgdn", .label = "newer"},
        {.key = "n N", .label = "next match"},
        {.label = "Mouse", .heading = true},
        {.key = "drag", .label = "select, copy"},
        {.key = "wheel", .label = "scroll"},
        {.key = "right", .label = "copy again"},
    };
    draw_dialog(c, "all keys", ROWS(rows), 3, 0, "any other key closes");
    c->tui.keybind_visible = true;
    ob_flush();
}

void draw_can_ids(zt_ctx *c) {
    static char ids[ZT_CAN_IDS][12], data[ZT_CAN_IDS][96];
    zt_row      rows[ZT_CAN_IDS + 1];
    int         n     = can_id_count(c);
    c->proto.can_view = true;
    for (int i = 0; i < n; i++) {
        can_id_row(c, i, ids[i], data[i]);
        rows[i] = (zt_row){.label = ids[i], .value = data[i]};
    }
    if (!n) rows[n++] = (zt_row){.label = "no frames yet"};
    draw_dialog(c, "CAN IDs", rows, n, 1, 58, "any key closes");
}
