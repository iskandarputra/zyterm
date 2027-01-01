/**
 * @file fullscreen.c
 * @brief Full-screen mode: hand the whole terminal to the device (ADR-0011).
 *
 * zyterm leaves its alternate screen and draws nothing until the mode ends, so
 * vi, top or a boot menu gets the real terminal with both of its screens. Device
 * output passes screen_filter() first.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/tui.h"

#include <stdio.h>
#include <string.h>

void fullscreen_enter(zt_ctx *c) {
    if (c->tui.full || !zt_g_ui_active) return;
    leave_scroll(c);
    c->core.paused      = false;
    c->tui.popup_active = false;
    c->tui.full_prefix  = false;
    c->tui.key_pend_len = 0;
    memset(&c->proto.screen, 0, sizeof c->proto.screen);
    c->tui.full = true;
    /* Our mouse off, no scroll region, default cursor, then the normal screen. */
    ob_cstr("\033[?2026l\033[r\033[?2004l" ZT_MOUSE_OFF "\033[0 q\033[m\033[?1049l\r\n");
    ob_cstr(th(c, ZT_ROLE_MUTED));
    ob_cstr(" zyterm full screen   ctrl+a v return   ctrl+a V send window size\033[0m\r\n");
    ob_flush();
}

void fullscreen_leave(zt_ctx *c) {
    if (!c->tui.full) return;
    c->tui.full = false;
    /* First back to the normal screen if the device is still on the other one:
     * only then is the cursor saved for the shell the right one. */
    if (c->proto.screen.alt) ob_cstr("\033[?1049l");
    ob_cstr(ZT_SCREEN_RESET "\r\n\033[?1049h\033[2 q\033[?12l");
    ob_cstr(ZT_PASTE_ON);
    if (c->tui.mouse_tracking) ob_cstr(ZT_MOUSE_ON);
    c->tui.key_pend_len = 0;
    apply_layout(c);
}

void fullscreen_rx(zt_ctx *c, const unsigned char *buf, size_t n) {
    unsigned char out[ZT_SCREEN_OUT_CAP(256)];
    c->core.rx_bytes += n;
    while (n > 0) {
        size_t k = n < 256 ? n : 256;
        ob_write(out, screen_filter(&c->proto.screen, buf, k, out));
        buf += k;
        n -= k;
    }
}
