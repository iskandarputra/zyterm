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
    int max = c->log.sb_count - zt_body_rows(c);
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
    static char num[ZT_BOOKMARK_MAX][8], where[ZT_BOOKMARK_MAX][96];
    zt_row      rows[ZT_BOOKMARK_MAX];
    int         n = c->log.bookmark_count;
    for (int i = 0; i < n; i++) {
        const char *note = c->log.bookmark_notes[i];
        snprintf(num[i], sizeof num[i], "%d", i + 1);
        snprintf(where[i], sizeof where[i], "%d lines back%s%.60s", c->log.bookmarks[i],
                 note ? "   " : "", note ? note : "");
        rows[i] = (zt_row){.key = num[i], .label = where[i]};
    }
    char foot[80];
    if (c->tui.bookmark_num > 0)
        snprintf(foot, sizeof foot, "%d:  enter go   ctrl+d delete   esc close",
                 c->tui.bookmark_num);
    else
        snprintf(foot, sizeof foot, "type a number   esc close");
    draw_dialog(c, "bookmarks", rows, n, 1, 44, foot);
    ob_flush();
}
