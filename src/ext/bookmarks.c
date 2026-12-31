/**
 * @file bookmarks.c
 * @brief Scrollback bookmarks — named anchors in RX history.
 *
 * Ctrl+A + adds a bookmark at the current scrollback position; Ctrl+A [ lists
 * them, and from the list a number plus Enter jumps or Ctrl+D deletes. A
 * bookmark counts lines from the newest one; scrollback_push() shifts it so it
 * stays on the same text.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/ext.h"
#include <stdlib.h>
#include <string.h>

int bookmark_add(zt_ctx *c, int sb_offset, const char *note) {
    if (!c) return -1;
    if (c->log.bookmark_count >= ZT_BOOKMARK_MAX) {
        /* rotate out the oldest */
        free(c->log.bookmark_notes[0]);
        memmove(c->log.bookmarks, c->log.bookmarks + 1,
                (ZT_BOOKMARK_MAX - 1) * sizeof c->log.bookmarks[0]);
        memmove(c->log.bookmark_notes, c->log.bookmark_notes + 1,
                (ZT_BOOKMARK_MAX - 1) * sizeof c->log.bookmark_notes[0]);
        c->log.bookmark_count = ZT_BOOKMARK_MAX - 1;
    }
    c->log.bookmarks[c->log.bookmark_count]      = sb_offset;
    c->log.bookmark_notes[c->log.bookmark_count] = note ? strdup(note) : NULL;
    c->log.bookmark_count++;
    set_flash(c, "bookmark #%d added", c->log.bookmark_count);
    return c->log.bookmark_count - 1;
}

void bookmark_remove(zt_ctx *c, int idx) {
    if (!c || idx < 0 || idx >= c->log.bookmark_count) return;
    free(c->log.bookmark_notes[idx]);
    memmove(c->log.bookmarks + idx, c->log.bookmarks + idx + 1,
            (c->log.bookmark_count - idx - 1) * sizeof c->log.bookmarks[0]);
    memmove(c->log.bookmark_notes + idx, c->log.bookmark_notes + idx + 1,
            (c->log.bookmark_count - idx - 1) * sizeof c->log.bookmark_notes[0]);
    c->log.bookmark_count--;
}

int bookmark_goto(zt_ctx *c, int idx) {
    if (!c || idx < 0 || idx >= c->log.bookmark_count) return -1;
    int max = c->log.sb_count - (c->tui.rows > 3 ? c->tui.rows - 2 : 1);
    int off = c->log.bookmarks[idx];
    if (off > max) off = max; /* aged out of the ring: oldest line we still have */
    c->tui.sb_offset = off > 0 ? off : 0;
    c->tui.sb_redraw = true;
    c->tui.ui_dirty  = true;
    return 0;
}

void bookmark_list_draw(zt_ctx *c) {
    if (!c || c->log.bookmark_count == 0) {
        set_flash(c, "no bookmarks");
        return;
    }
    char   buf[1024];
    size_t o = 0;
    for (int i = 0; i < c->log.bookmark_count && o + 80 < sizeof buf; i++) {
        o += (size_t)snprintf(
            buf + o, sizeof buf - o, "%d: @%d %s\n", i + 1, c->log.bookmarks[i],
            c->log.bookmark_notes[i] ? c->log.bookmark_notes[i] : "(no note)");
    }
    const char *lines[ZT_BOOKMARK_MAX + 1] = {0};
    char       *p                          = buf;
    int         n                          = 0;
    while (*p && n < ZT_BOOKMARK_MAX) {
        lines[n++] = p;
        char *nl   = strchr(p, '\n');
        if (!nl) break;
        *nl = 0;
        p   = nl + 1;
    }
    char foot[80];
    if (c->tui.bookmark_num > 0)
        snprintf(foot, sizeof foot, "#%d: [Enter] goto  [Ctrl+D] delete  [Esc] close",
                 c->tui.bookmark_num);
    else
        snprintf(foot, sizeof foot, "type a number to select  [Esc] close");
    draw_dialog(c, "\xef\x80\x97", " BOOKMARKS ", "\x1b[38;5;214m", lines, n, foot);
    ob_flush();
}
