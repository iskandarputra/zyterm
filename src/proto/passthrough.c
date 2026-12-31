/**
 * @file passthrough.c
 * @brief Raw KGDB / gdbserver passthrough mode.
 *
 * In passthrough mode zyterm acts as a transparent relay:
 *   - no line editing, no history
 *   - no rendering (raw bytes straight to stdout)
 *   - no macros, no search, no scrollback capture
 *   - stdin bytes → serial verbatim (including Ctrl-C, which is normally
 *     intercepted as ^C → cancel input)
 *
 * This is what you want for `target remote /dev/ttyUSB0` and friends.
 *
 * Exit: the user must detach by sending `~.` (tilde-dot) at the start of
 * a line — same convention as `ssh` and `cu`.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/proto.h"
#include <unistd.h>

void passthrough_enter(zt_ctx *c) {
    if (!c || c->proto.passthrough) return;
    c->proto.passthrough     = true;
    c->proto.passthrough_esc = 0;
    log_notice(c, "passthrough ON — type '~.' at start of line to exit");
}

void passthrough_exit(zt_ctx *c) {
    if (!c || !c->proto.passthrough) return;
    c->proto.passthrough = false;
    log_notice(c, "passthrough OFF");
}

bool passthrough_handle(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (!c || !c->proto.passthrough || !buf || n == 0) return false;
    /* "~." at the start of a line leaves passthrough; "~~" sends one '~'. As in
     * ssh, a '~' there is held until the next byte decides. The state lives in
     * the ctx, not a function-static, so an embedded re-run starts clean. */
    int   *state = &c->proto.passthrough_esc; /* 0 line start, 1 '~' held, 2 mid-line */
    size_t start = 0;                         /* first byte not yet relayed */
    for (size_t i = 0; i < n; i++) {
        unsigned char b = buf[i];
        if (*state == 1) {
            /* i > start only if the '~' is in this chunk; it was skipped below */
            start = i;
            if (b == '.') {
                *state = 0;
                passthrough_exit(c);
                return true;
            }
            if (b != '~') c->core.tx_direct(c, (const unsigned char *)"~", 1);
            *state = 2;
        } else if (*state == 0 && b == '~') {
            if (i > start) c->core.tx_direct(c, buf + start, i - start);
            start  = i + 1;
            *state = 1;
            continue;
        }
        *state = (b == '\n' || b == '\r') ? 0 : 2;
    }
    if (start < n) c->core.tx_direct(c, buf + start, n - start);
    return true;
}
