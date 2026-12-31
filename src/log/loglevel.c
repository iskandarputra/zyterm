/**
 * @file loglevel.c
 * @brief Per-level volume filter for RX lines.
 *
 * zephyr-style line tags (`<err>`, `<wrn>`, `<inf>`, `<dbg>`) can be
 * muted individually via c->log.mute_dbg / c->log.mute_inf. Returning true
 * from loglevel_muted() tells render.c to discard the line entirely —
 * it never reaches the terminal, scrollback, log, or HTTP stream.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/log.h"
#include <string.h>

bool loglevel_muted(const zt_ctx *c, const unsigned char *line, size_t len) {
    if (!c || !line) return false;
    if (c->log.mute_dbg && memmem(line, len, "<dbg>", 5)) return true;
    if (c->log.mute_inf && memmem(line, len, "<inf>", 5)) return true;
    return false;
}
