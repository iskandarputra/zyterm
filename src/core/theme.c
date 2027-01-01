/**
 * @file    theme.c
 * @brief   The one place zyterm's own colours are defined.
 *
 * Drawing code asks for a role (what the text means), never for a colour. Each
 * role maps to a complete SGR string that starts with a reset, so strings never
 * stack and a bold or reverse left over from the previous role cannot leak.
 * No role sets a background: zyterm draws on the operator's own terminal
 * background, including a transparent one.
 *
 * `make theme-check` fails if a colour escape appears anywhere else in the UI.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/core.h"

#include <stdlib.h>
#include <string.h>

/* Columns follow zt_role: text, strong, muted, faint, accent, ok, warn, err. */
static const char *const kDark[ZT_DEPTH__COUNT][ZT_ROLE__COUNT] = {
    [ZT_DEPTH_256]  = {"\033[0m", "\033[0;1;38;5;255m", "\033[0;38;5;246m", "\033[0;38;5;240m",
                       "\033[0;38;5;73m", "\033[0;38;5;108m", "\033[0;38;5;179m",
                       "\033[0;38;5;167m"},
    [ZT_DEPTH_TRUE] = {"\033[0m", "\033[0;1;38;2;243;245;248m", "\033[0;38;2;139;149;165m",
                       "\033[0;38;2;74;82;96m", "\033[0;38;2;111;184;174m",
                       "\033[0;38;2;127;182;133m", "\033[0;38;2;224;180;92m",
                       "\033[0;38;2;229;115;107m"},
    [ZT_DEPTH_16]   = {"\033[0m", "\033[0;1m", "\033[0;90m", "\033[0;90m", "\033[0;36m",
                       "\033[0;32m", "\033[0;33m", "\033[0;31m"},
    [ZT_DEPTH_NONE] = {"\033[0m", "\033[0;1m", "\033[0;2m", "\033[0;2m", "\033[0;1m", "\033[0m",
                       "\033[0;1m", "\033[0;7m"},
};

/* One look per --watch slot, so several patterns stay tellable apart: a dark tint
 * that marks the whole line without shouting. Text colour is set as well, because
 * the tint must stay readable whatever the terminal's own colours are. */
static const char *const kWatch[ZT_WATCH_MAX] = {
    "\033[0;38;5;255;48;5;58m",  /* olive  */
    "\033[0;38;5;255;48;5;52m",  /* red    */
    "\033[0;38;5;255;48;5;22m",  /* green  */
    "\033[0;38;5;255;48;5;23m",  /* teal   */
    "\033[0;38;5;255;48;5;53m",  /* purple */
    "\033[0;38;5;255;48;5;18m",  /* blue   */
    "\033[0;38;5;255;48;5;94m",  /* brown  */
    "\033[0;38;5;255;48;5;240m", /* grey   */
};
static const char *const kWatch16[ZT_WATCH_MAX] = {
    "\033[0;30;43m", "\033[0;30;41m", "\033[0;30;42m", "\033[0;30;46m",
    "\033[0;30;45m", "\033[0;37;44m", "\033[0;30;47m", "\033[0;7m",
};

const char *th(const zt_ctx *c, zt_role role) {
    return kDark[c->tui.depth][role];
}

const char *th_watch(const zt_ctx *c, int slot) {
    if (c->tui.depth == ZT_DEPTH_NONE) return "\033[0;7m";
    return (c->tui.depth == ZT_DEPTH_16 ? kWatch16 : kWatch)[slot % ZT_WATCH_MAX];
}

/* COLORTERM is the recommended truecolor signal. It often goes missing over SSH
 * or sudo, where 256 colours is the safe answer. */
void theme_init(zt_ctx *c) {
    const char *term = getenv("TERM");
    const char *ct   = getenv("COLORTERM");
    if (term && strcmp(term, "dumb") == 0)
        c->tui.depth = ZT_DEPTH_NONE;
    else if (ct && (strcmp(ct, "truecolor") == 0 || strcmp(ct, "24bit") == 0))
        c->tui.depth = ZT_DEPTH_TRUE;
    else if (term && (strcmp(term, "linux") == 0 || strncmp(term, "vt", 2) == 0))
        c->tui.depth = ZT_DEPTH_16;
    else
        c->tui.depth = ZT_DEPTH_256;
}
