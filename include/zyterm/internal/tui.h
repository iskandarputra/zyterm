/**
 * @file    tui.h
 * @brief   Terminal UI — HUD, input bar, dialogs, search/rename overlays,
 *          less-style pager, fuzzy finder.
 *
 * Module: @c tui/.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_TUI_H_
#define ZYTERM_INTERNAL_TUI_H_

#include "render.h"

/* ── tui/hud.c ─────────────────────────────────────────────────────────── */
void fmt_bytes(uint64_t v, char *out, size_t cap);
void fmt_hms(double sec, char *out, size_t cap);
void query_winsize(zt_ctx *c);
void draw_hud(zt_ctx *c);
/** Shorten plain text @p s in place to @p cells columns, ending in an ellipsis. */
void   clip_text(char *s, int cells);
size_t build_prompt(zt_ctx *c, char *buf, size_t cap);
void   draw_input(zt_ctx *c);
void   draw_rule(zt_ctx *c);
void   apply_layout(zt_ctx *c);

/* ── tui/dialog.c ──────────────────────────────────────────────────────── */
/** One dialog row. Leave out what it does not need: no key for information only,
 *  no value for a plain list, @c heading for a section title. */
typedef struct {
    const char *key;
    const char *label;
    const char *value;
    bool        heading;
} zt_row;

/** Draw a centred pop-up in up to @p columns columns. Rows that do not fit go to
 *  further pages (tui.dialog_page). Sets tui.popup_active. */
void draw_dialog(zt_ctx *c, const char *title, const zt_row *rows, int n, int columns,
                 int min_width, const char *footer);
/** Handle a page key for the open dialog; true if the page changed. */
bool dialog_page_key(zt_ctx *c, const unsigned char *buf, size_t n);
void draw_cmd_popup(zt_ctx *c);
void draw_keybind_popup(zt_ctx *c);
void draw_settings_page(zt_ctx *c);
void draw_disconnect_popup(zt_ctx *c, int dots);
void draw_search_bar(zt_ctx *c);
void draw_rename_bar(zt_ctx *c);
int  search_scrollback(zt_ctx *c, int dir);
/** Does @p line contain @p query? Case counts only if the query has a capital. */
bool search_match(const char *line, const char *query);
void draw_lines_dialog(zt_ctx *c);
/** Ctrl+A i: the latest frame of every CAN ID. */
void draw_can_ids(zt_ctx *c);
/** Take over the terminal on fds 0 and 1: raw keys, own screen, mouse, layout. */
void ui_open(zt_ctx *c);
/** Forget every open dialog and prompt, without drawing. */
void ui_close_dialogs(zt_ctx *c);
/* tui/fullscreen.c: the device draws on the operator's terminal (ADR-0011). */
void fullscreen_enter(zt_ctx *c);
void fullscreen_leave(zt_ctx *c);
void fullscreen_rx(zt_ctx *c, const unsigned char *buf, size_t n);
void draw_xfer_bar(zt_ctx *c);    /**< "send ›": the path prompt.              */
void draw_xfer_dialog(zt_ctx *c); /**< Which protocol?                         */
void draw_xfer_progress(zt_ctx *c, double elapsed);
/* set_flash() moved to core.h (cross-cutting notification primitive). */

/* ── tui/scrollback_view.c ─────────────────────────────────────────────── */
/* Viewport over the log/scrollback.c line ring: draw, scroll, and mouse-driven
 * text selection → OSC 52 copy. In the tui layer because it reaches down into
 * render (emit_colored_line) and proto (osc52_copy). */
void redraw_scrollback(zt_ctx *c);
void scroll_up(zt_ctx *c, int lines);
void scroll_down(zt_ctx *c, int lines);
void leave_scroll(zt_ctx *c);
/* In-app text selection (mouse-driven). All coordinates are 1-based screen
 * cells; row must be inside the body region (2..rows-1). */
void selection_begin(zt_ctx *c, int row, int col);
void selection_extend(zt_ctx *c, int row, int col);
void selection_finish(zt_ctx *c); /**< Release -> build text + OSC 52 copy. */
void selection_clear(zt_ctx *c);
void selection_copy(zt_ctx *c); /**< Re-copy current selection (right-click). */

/* ── tui/picker.c ──────────────────────────────────────────────────────── */
/** Let the operator choose a port. Uses the terminal on fds 0 and 1 and gives it
 *  back. Returns the path (caller frees), or NULL if they quit. */
char *port_pick(zt_ctx *c);
/** The `--list` output: one port per line. Returns the exit status. */
int port_print_list(void);

/* ── tui/fuzzy.c ───────────────────────────────────────────────────────── */
void fuzzy_enter(zt_ctx *c);
void fuzzy_exit(zt_ctx *c);
bool fuzzy_handle(zt_ctx *c, unsigned char k);
void fuzzy_draw(zt_ctx *c);
void fuzzy_move(zt_ctx *c, int step);
/** The text Enter would use, or NULL. */
const char *fuzzy_current(zt_ctx *c);

#endif /* ZYTERM_INTERNAL_TUI_H_ */
