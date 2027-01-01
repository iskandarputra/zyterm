/**
 * @file search.c
 * @brief Scrollback search + rename-log mini prompts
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

/* ------------------------------ search ----------------------------------- */

/* Ignores case unless the query contains a capital letter ("smart case"). */
bool search_match(const char *line, const char *query) {
    for (const char *q = query; *q; q++)
        if (isupper((unsigned char)*q)) return strstr(line, query) != NULL;
    return strcasestr(line, query) != NULL;
}

/* Scan scrollback for search_buf; dir = +1 older, -1 newer. Continues from the
 * last hit (search_line), not from sb_offset: the hit is centred on screen, so
 * the offset is half a page below it and a search from there found the same line
 * again (ZT-071). Returns 1 on hit (sb_offset updated), 0 on miss. */
int search_scrollback(zt_ctx *c, int dir) {
    if (c->tui.search_len == 0 || c->log.sb_count == 0) return 0;
    int vis    = zt_body_rows(c);
    int maxoff = c->log.sb_count - 1;
    int start  = c->tui.search_line > 0 ? c->tui.search_line - 1 + dir : c->tui.sb_offset;
    for (int off = start; off >= 0 && off <= maxoff; off += dir) {
        int idx = (c->log.sb_head + c->log.sb_count - 1 - off) % ZT_SCROLLBACK_CAP;
        if (idx < 0) idx += ZT_SCROLLBACK_CAP;
        const char *line = c->log.sb_lines[idx];
        if (!line || !search_match(line, c->tui.search_buf)) continue;
        c->tui.search_line = off + 1;
        /* Centre the match. Stay one line off the live tail so new output does
         * not push it away, except when the match is the newest line and would
         * be hidden (ZT-089). search_nav keeps n and N working there. */
        int mx  = c->log.sb_count - vis;
        int pos = off - vis / 2;
        if (pos < 1) pos = off > 0 ? 1 : 0;
        if (pos > mx) pos = mx;
        c->tui.search_nav = true;
        c->tui.sb_offset  = pos > 0 ? pos : 0;
        c->tui.sb_redraw  = true;
        return 1;
    }
    return 0;
}

void draw_search_bar(zt_ctx *c) {
    if (c->tui.rows < 2) return;
    char head[32];
    int  hn = snprintf(head, sizeof head, "\033[%d;1H\033[2K", c->tui.rows);
    if (hn > 0) ob_write(head, (size_t)hn);
    ob_cstr(" ");
    ob_cstr(th(c, ZT_ROLE_ACCENT));
    ob_cstr("search \xe2\x80\xba\033[0m ");
    ob_write(c->tui.search_buf, c->tui.search_len);
    ob_cstr("\033[0m\033[?25h");
    ob_flush();
}

void draw_xfer_bar(zt_ctx *c) {
    char head[48];
    snprintf(head, sizeof head, "\033[%d;1H\033[2K ", c->tui.rows);
    ob_cstr(head);
    ob_cstr(th(c, ZT_ROLE_ACCENT));
    ob_cstr(c->xfer.ask_script ? "run script \xe2\x80\xba\033[0m "
            : c->xfer.sending  ? "send file \xe2\x80\xba\033[0m "
                               : "receive into \xe2\x80\xba\033[0m ");
    if (c->tui.rename_len == 0) {
        ob_cstr(th(c, ZT_ROLE_MUTED));
        ob_cstr(c->xfer.sending ? "path   tab complete   esc cancel"
                                : "directory, or a new file name for XMODEM   enter = here");
        ob_cstr("\033[0m");
    } else { /* a long path: its end is what is being typed */
        int room = c->tui.cols - 18, n = (int)c->tui.rename_len;
        if (room < 8) room = 8;
        ob_cstr(c->tui.rename_buf + (n > room ? n - room : 0));
    }
    ob_cstr("\033[?25h");
    ob_flush();
}

/* Bottom-line prompt for renaming the active log. Shows the current filename
 * as a dim placeholder until the user begins typing. Esc cancels, Enter
 * applies the rename via rename(2). */
void draw_rename_bar(zt_ctx *c) {
    char head[32];
    int  hn = snprintf(head, sizeof head, "\033[%d;1H\033[2K", c->tui.rows);
    if (hn > 0) ob_write(head, (size_t)hn);
    ob_cstr(" ");
    ob_cstr(th(c, ZT_ROLE_ACCENT));
    ob_cstr("rename \xe2\x80\xba\033[0m ");
    if (c->tui.rename_len == 0 && c->log.path) {
        ob_cstr(th(c, ZT_ROLE_MUTED));
        ob_cstr(c->log.path);
        ob_cstr("  type a new name, esc to cancel\033[0m");
    } else {
        ob_write(c->tui.rename_buf, c->tui.rename_len);
        ob_cstr("\033[0m");
    }
    ob_cstr("\033[?25h");
    ob_flush();
}
