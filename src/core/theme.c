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

static const char *const kLight[ZT_DEPTH__COUNT][ZT_ROLE__COUNT] = {
    [ZT_DEPTH_256]  = {"\033[0m", "\033[0;1;38;5;233m", "\033[0;38;5;241m", "\033[0;38;5;250m",
                       "\033[0;38;5;23m", "\033[0;38;5;22m", "\033[0;38;5;94m",
                       "\033[0;38;5;124m"},
    [ZT_DEPTH_TRUE] = {"\033[0m", "\033[0;1;38;2;11;18;32m", "\033[0;38;2;86;96;112m",
                       "\033[0;38;2;184;192;204m", "\033[0;38;2;15;102;116m",
                       "\033[0;38;2;47;107;58m", "\033[0;38;2;138;90;0m",
                       "\033[0;38;2;179;38;30m"},
    /* Yellow is unreadable on white, so warnings are magenta here. */
    [ZT_DEPTH_16]   = {"\033[0m", "\033[0;1m", "\033[0;90m", "\033[0;37m", "\033[0;36m",
                       "\033[0;32m", "\033[0;35m", "\033[0;31m"},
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
static const char *const kWatchLight[ZT_WATCH_MAX] = {
    "\033[0;38;5;232;48;5;229m", "\033[0;38;5;232;48;5;224m", "\033[0;38;5;232;48;5;194m",
    "\033[0;38;5;232;48;5;195m", "\033[0;38;5;232;48;5;225m", "\033[0;38;5;232;48;5;189m",
    "\033[0;38;5;232;48;5;223m", "\033[0;38;5;232;48;5;252m",
};
static const char *const kWatch16[ZT_WATCH_MAX] = {
    "\033[0;30;43m", "\033[0;30;41m", "\033[0;30;42m", "\033[0;30;46m",
    "\033[0;30;45m", "\033[0;37;44m", "\033[0;30;47m", "\033[0;7m",
};

const char *th(const zt_ctx *c, zt_role role) {
    return (c->tui.theme == ZT_THEME_LIGHT ? kLight : kDark)[c->tui.depth][role];
}

const char *th_watch(const zt_ctx *c, int slot) {
    if (c->tui.depth == ZT_DEPTH_NONE) return "\033[0;7m";
    slot %= ZT_WATCH_MAX;
    if (c->tui.depth == ZT_DEPTH_16) return kWatch16[slot];
    return (c->tui.theme == ZT_THEME_LIGHT ? kWatchLight : kWatch)[slot];
}

static const char *const kName[ZT_THEME__COUNT] = {"dark", "light", "mono"};

const char              *theme_name(zt_theme t) {
    return kName[t < ZT_THEME__COUNT ? t : ZT_THEME_DARK];
}

bool theme_parse(const char *s, zt_theme *out) {
    for (int i = 0; i < ZT_THEME__COUNT; i++)
        if (strcmp(s, kName[i]) == 0) {
            *out = (zt_theme)i;
            return true;
        }
    return false;
}

void theme_set(zt_ctx *c, zt_theme t) {
    c->tui.theme = t;
    c->tui.depth = t == ZT_THEME_MONO ? ZT_DEPTH_NONE : c->tui.term_depth;
}

/* COLORTERM is the recommended truecolor signal. It often goes missing over SSH
 * or sudo, where 256 colours is the safe answer. NO_COLOR (non-empty, as the
 * convention says) asks for mono; --theme and a profile come later and win. */
void theme_init(zt_ctx *c) {
    const char *term = getenv("TERM");
    const char *ct   = getenv("COLORTERM");
    const char *nc   = getenv("NO_COLOR");
    if (term && strcmp(term, "dumb") == 0)
        c->tui.term_depth = ZT_DEPTH_NONE;
    else if (ct && (strcmp(ct, "truecolor") == 0 || strcmp(ct, "24bit") == 0))
        c->tui.term_depth = ZT_DEPTH_TRUE;
    else if (term && (strcmp(term, "linux") == 0 || strncmp(term, "vt", 2) == 0))
        c->tui.term_depth = ZT_DEPTH_16;
    else
        c->tui.term_depth = ZT_DEPTH_256;
    theme_set(c, nc && *nc ? ZT_THEME_MONO : ZT_THEME_DARK);
}
