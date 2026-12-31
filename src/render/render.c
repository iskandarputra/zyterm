/**
 * @file render.c
 * @brief RX parsing, Zephyr coloring, line rendering, notices
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/render.h"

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

/* ------------------------------ RX rendering ----------------------------- */

const char *zephyr_color(const unsigned char *line, size_t len) {
    if (len >= 2 && line[1] == ':') {
        switch (line[0]) {
        case 'E': return "\033[1;31m";
        case 'W': return "\033[1;33m";
        case 'I': return "\033[32m";
        case 'D': return "\033[38;5;244m";
        }
    }
    size_t i = 0;
    if (len > 3 && line[0] == '[') {
        while (i < len && line[i] != ']')
            i++;
        if (i < len) {
            i++;
            if (i < len && line[i] == ' ') i++;
        }
    }
    if (i + 5 <= len && line[i] == '<') {
        const unsigned char *p = line + i + 1;
        if (p[0] == 'e' && p[1] == 'r' && p[2] == 'r' && p[3] == '>') return "\033[1;31m";
        if (p[0] == 'w' && p[1] == 'r' && p[2] == 'n' && p[3] == '>') return "\033[1;33m";
        if (p[0] == 'i' && p[1] == 'n' && p[2] == 'f' && p[3] == '>') return "\033[32m";
        if (p[0] == 'd' && p[1] == 'b' && p[2] == 'g' && p[3] == '>') return "\033[38;5;244m";
    }
    return "";
}

void emit_ts(zt_ctx *c) {
    if (!c->proto.show_ts) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    const char *hms = zt_cached_hhmmss(ts.tv_sec);
    char        s[40];
    int         sn = snprintf(s, sizeof s, "\033[38;5;240m[%s.%03ld]\033[0m ", hms,
                              (long)(ts.tv_nsec / 1000000));
    if (sn > 0) ob_write(s, (size_t)sn);
}

/** Emit a scrollback/log line with optional timestamp dim-coloring and
 *  Zephyr log-level color. Detects a raw [HH:MM:SS.mmm] prefix (15 chars)
 *  at the start of the buffer and renders it in dim gray; the remaining
 *  content is wrapped in the auto-detected Zephyr color if color_on. */
void emit_colored_line(zt_ctx *c, const unsigned char *line, size_t len) {
    size_t off = 0;
    /* Detect embedded raw timestamp prefix: [XX:XX:XX.XXX]  (15 chars).
     * Always stored in scrollback; only rendered when show_ts is on. */
    if (len >= 15 && line[0] == '[' && line[3] == ':' && line[6] == ':' && line[9] == '.' &&
        line[13] == ']' && line[14] == ' ') {
        if (c->proto.show_ts) {
            ob_cstr("\033[38;5;240m");
            ob_write(line, 15);
            ob_cstr("\033[0m");
        }
        off = 15; /* always skip past the prefix in the buffer */
    }
    const unsigned char *content = line + off;
    size_t               clen    = len - off;
    const char          *color   = c->proto.color_on ? zephyr_color(content, clen) : "";
    if (*color) ob_cstr(color);
    ob_write(content, clen);
    if (*color) ob_cstr("\033[0m");
}

/* Bytes flush_line() may add around the content: the "[HH:MM:SS.mmm] " prefix
 * and a closing "\033[0m". The content is capped this far below the buffer size
 * so neither is ever skipped — a full line used to lose the reset and bleed the
 * device's colour into the HUD (ZT-067). */
#define LINE_PREFIX_LEN  15
#define LINE_RESET_LEN   4
#define LINE_CONTENT_CAP (ZT_LINEBUF_CAP - LINE_PREFIX_LEN - LINE_RESET_LEN)

void flush_line(zt_ctx *c) {
    /* ── timestamp embedding ──────────────────────────────────────────── *
     * ALWAYS prepend [HH:MM:SS.mmm] to log_line before scrollback_push()
     * so every line in scrollback carries its arrival time. The render
     * paths (emit_colored_line) conditionally show or hide the prefix
     * based on c->proto.show_ts, letting the user toggle retroactively.        */
    size_t content_len = c->log.line_len;
    size_t off         = 0;
    if (content_len > 0 && content_len + LINE_PREFIX_LEN <= ZT_LINEBUF_CAP) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        unsigned       ms = (unsigned)(ts.tv_nsec / 1000000);
        unsigned char *l  = c->log.line;
        off               = LINE_PREFIX_LEN;
        memmove(l + off, l, content_len);
        l[0] = '[';
        memcpy(l + 1, zt_cached_hhmmss(ts.tv_sec), 8);
        l[9]  = '.';
        l[10] = (unsigned char)('0' + ms / 100);
        l[11] = (unsigned char)('0' + ms / 10 % 10);
        l[12] = (unsigned char)('0' + ms % 10);
        l[13] = ']';
        l[14] = ' ';
        c->log.line_len += off;
    }

    /* What the device actually sent. Watches and hooks match this, not our own
     * timestamp: `--watch 12:` used to hit on the clock and `/^ERR/` could
     * never match (ZT-068). */
    const unsigned char *content = c->log.line + off;

    /* ADR-0009: if a device SGR was emitted on this line, close it with a
     * reset so device colour can't bleed into the HUD or the next line.
     * Stored in the line so live render and scrollback replay both contain it. */
    if (c->proto.sgr_in_line) {
        if (c->log.line_len + LINE_RESET_LEN <= ZT_LINEBUF_CAP) {
            memcpy(c->log.line + c->log.line_len, "\033[0m", LINE_RESET_LEN);
            c->log.line_len += LINE_RESET_LEN;
        }
        c->proto.sgr_in_line = false;
    }

    /* Fire per-line event hooks through the ctx sink (wired to hooks_on_line by
     * the loop) so the render layer doesn't name the ext-layer symbol. Muting is
     * a display choice, so automation still sees muted lines. */
    if (c->core.line_hook) c->core.line_hook(c, content, content_len);

    if (loglevel_muted(c, content, content_len)) {
        c->core.rx_lines++;
        c->log.line_len = 0;
        return;
    }

    scrollback_push(c);

    int watch_idx = watch_match(c, content, content_len);

    if (c->tui.sb_offset == 0 && !c->tui.popup_active) {
        if (watch_idx) {
            /* watch hit: reverse video + color per watch slot */
            static const char *wc[ZT_WATCH_MAX] = {
                "\033[30;103m", /* yellow bg */
                "\033[30;101m", /* red bg */
                "\033[30;102m", /* green bg */
                "\033[30;106m", /* cyan bg */
                "\033[30;105m", /* magenta bg */
                "\033[30;104m", /* blue bg */
                "\033[30;47m",  /* white bg */
                "\033[30;100m", /* dim bg */
            };
            ob_cstr(wc[(watch_idx - 1) % ZT_WATCH_MAX]);
            size_t skip = c->proto.show_ts ? 0 : off;
            ob_write(c->log.line + skip, c->log.line_len - skip);
            ob_cstr("\033[0m");
            if (c->log.watch_beep) ob_cstr("\007");
        } else {
            emit_colored_line(c, c->log.line, c->log.line_len);
        }
        ob_cstr("\r\n");
    } else if (watch_idx && c->log.watch_beep) {
        ob_cstr("\007");
    }
    c->core.rx_lines++;
    c->log.line_len = 0;
}

/* ----------------------------- hex dump ---------------------------------- */

/** Return an SGR color code for a raw byte value in the hex dump.
 *  - 0x00       → dim gray   (null bytes stand out less)
 *  - 0x20-0x7E  → green      (printable ASCII)
 *  - 0x01-0x1F, 0x7F → yellow (control chars)
 *  - 0x80-0xFF  → magenta    (high / extended bytes)                      */
static const char *hex_byte_color(unsigned char b) {
    if (b == 0x00) return "\033[38;5;240m";
    if (b >= 0x20 && b <= 0x7E) return "\033[32m";
    if (b <= 0x1F || b == 0x7F) return "\033[33m";
    return "\033[35m"; /* 0x80-0xFF */
}

/** Format the accumulated hex_row into a colorized hexdump line and push it
 *  through flush_line() so it enters scrollback (selection, scroll, log).
 *
 *  Visual format (colors embedded via SGR):
 *    XXXXXXXX  XX XX XX XX XX XX XX XX  XX XX XX XX XX XX XX XX  |................|
 *    ^^^^^^^^  ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^  ^^^^^^^^^^^^^^^^^
 *    cyan      per-byte color                                     dim dots / text  */
void hex_flush_row(zt_ctx *c) {
    if (c->log.hex_row_len == 0) return;
    char tmp[1024];
    int  pos = 0;

#define HEX_APP(fmt, ...)                                                                      \
    pos += snprintf(tmp + pos, sizeof tmp - (size_t)pos, fmt, ##__VA_ARGS__)

    /* Offset address — cyan */
    HEX_APP("\033[36m%08llX\033[0m  ", (unsigned long long)c->log.hex_offset);

    /* First 8 hex bytes */
    for (unsigned j = 0; j < 8; j++) {
        if (j < c->log.hex_row_len)
            HEX_APP("%s%02X\033[0m ", hex_byte_color(c->log.hex_row[j]), c->log.hex_row[j]);
        else
            HEX_APP("   ");
    }
    tmp[pos++] = ' '; /* group gap */

    /* Next 8 hex bytes */
    for (unsigned j = 8; j < 16; j++) {
        if (j < c->log.hex_row_len)
            HEX_APP("%s%02X\033[0m ", hex_byte_color(c->log.hex_row[j]), c->log.hex_row[j]);
        else
            HEX_APP("   ");
    }
    tmp[pos++] = ' '; /* pad before ASCII */

    /* ASCII sidebar — dim separators, per-byte coloring */
    HEX_APP("\033[38;5;240m|\033[0m");
    for (unsigned j = 0; j < c->log.hex_row_len; j++) {
        unsigned char b = c->log.hex_row[j];
        if (b >= 0x20 && b <= 0x7E)
            HEX_APP("\033[37m%c\033[0m", (char)b);
        else
            HEX_APP("\033[38;5;240m.\033[0m");
    }
    HEX_APP("\033[38;5;240m|\033[0m");
#undef HEX_APP

    /* Copy into log_line and flush through the normal path
     * (scrollback_push → watch_match → screen write). */
    size_t len = (size_t)pos;
    if (len > ZT_LINEBUF_CAP) len = ZT_LINEBUF_CAP;
    memcpy(c->log.line, tmp, len);
    c->log.line_len = len;
    flush_line(c);

    c->log.hex_offset += c->log.hex_row_len;
    c->log.hex_row_len = 0;
}

/* Append one byte to the assembling RX line, flushing to scrollback when the
 * fixed line buffer fills (every write stays bounded — INVARIANTS §5). */
static void rx_line_putc(zt_ctx *c, unsigned char b) {
    if (c->log.line_len >= LINE_CONTENT_CAP) flush_line(c);
    c->log.line[c->log.line_len++] = b;
}

/* Append a short sequence that must not be split across two lines. */
static void rx_line_put(zt_ctx *c, const unsigned char *s, size_t len) {
    if (c->log.line_len + len > LINE_CONTENT_CAP) flush_line(c);
    memcpy(c->log.line + c->log.line_len, s, len);
    c->log.line_len += len;
}

/* One byte >= 0x80 as inert cat -v notation: M-^X for a C1 control, M-x else. */
static void emit_meta(zt_ctx *c, unsigned char b) {
    unsigned char out[4] = {'M', '-'};
    size_t        n      = 2;
    b                    = (unsigned char)(b - 0x80);
    if (b < 0x20 || b == 0x7F) {
        out[n++] = '^';
        out[n++] = (unsigned char)(b == 0x7F ? '?' : b + 0x40);
    } else
        out[n++] = b;
    rx_line_put(c, out, n);
}

/* A held UTF-8 sequence turned out to be broken: show its bytes inert. */
static void utf8_abort(zt_ctx *c) {
    for (unsigned i = 0; i < c->proto.utf8_len; i++)
        emit_meta(c, c->proto.utf8_buf[i]);
    c->proto.utf8_len  = 0;
    c->proto.utf8_cont = 0;
}

/* Render one byte that is NOT part of an allowed escape:
 *   - ESC/DEL and other C0 controls  → inert cat -v caret notation (^[, ^G, ^?);
 *   - \t and printable ASCII          → pass through;
 *   - UTF-8 → held in proto.utf8_buf until the sequence is complete, then passed
 *     through if it is valid and not an encoded C1 control;
 *   - everything else ≥ 0x80 → inert cat -v M- notation.
 * A raw C1 byte (0x9B = CSI, 0x9D = OSC …) and its UTF-8 encoding (C2 9B, C2 9D)
 * are equivalent to a C1-honoring terminal, so both are neutralized — passing
 * the encoded form let a device around the escape filter (ZT-041, ZT-056).
 * Shared by STRICT mode and the SGR-filter's neutralized paths.
 * (ZT-003 / ADR-0009 / INVARIANTS §6.) */
static void emit_inert_byte(zt_ctx *c, unsigned char b) {
    if (c->proto.utf8_len > 0) {
        if ((b & 0xC0) != 0x80) {
            utf8_abort(c); /* cut short; b starts afresh below */
        } else {
            c->proto.utf8_buf[c->proto.utf8_len++] = b;
            c->proto.utf8_cont--;
            int v = zt_utf8_seq(c->proto.utf8_buf, c->proto.utf8_len);
            if (v == 0 || (c->proto.utf8_buf[0] == 0xC2 && b < 0xA0))
                utf8_abort(c);
            else if (v > 0) {
                rx_line_put(c, c->proto.utf8_buf, c->proto.utf8_len);
                c->proto.utf8_len = 0;
            }
            return;
        }
    }
    if (b == 0x1B || b == 0x7F || (b < 0x20 && b != '\t')) {
        unsigned char caret[2] = {'^', (unsigned char)(b == 0x7F ? '?' : b + 0x40)};
        rx_line_put(c, caret, 2);
        return;
    }
    if (b < 0x80) { /* printable ASCII or \t */
        rx_line_putc(c, b);
        return;
    }
    if (zt_utf8_seq(&b, 1) < 0) { /* valid lead byte */
        c->proto.utf8_buf[0] = b;
        c->proto.utf8_len    = 1;
        c->proto.utf8_cont   = b < 0xE0 ? 1 : b < 0xF0 ? 2 : 3;
        return;
    }
    emit_meta(c, b);
}

/* Length of the leading run of printable ASCII, which needs no per-byte
 * decision. Tests eight bytes at a time; the word test may stop early
 * but never reports a byte outside 0x20..0x7E as plain. */
static size_t plain_run(const unsigned char *p, size_t n) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        uint64_t bad = (w - 0x2020202020202020ull) | (w + 0x0101010101010101ull) | w;
        if (bad & 0x8080808080808080ull) break;
    }
    while (i < n && p[i] >= 0x20 && p[i] < 0x7F)
        i++;
    return i;
}

/* Append a plain run, flushing at the line cap like rx_line_putc(). */
static void rx_line_run(zt_ctx *c, const unsigned char *p, size_t n) {
    while (n > 0) {
        if (c->log.line_len >= LINE_CONTENT_CAP) flush_line(c);
        size_t room = LINE_CONTENT_CAP - c->log.line_len;
        size_t k    = n < room ? n : room;
        memcpy(c->log.line + c->log.line_len, p, k);
        c->log.line_len += k;
        p += k;
        n -= k;
    }
}

/* Store a validated device SGR sequence verbatim in the line buffer so it
 * renders in-position when the line flushes (and colours scrollback too).
 * Flushes first if it wouldn't fit, so a sequence is never split. Safe: only
 * whitelisted SGR (ADR-0009) ever reaches here, so scrollback replay cannot
 * re-inject a dangerous escape. */
static void put_sgr(zt_ctx *c, const unsigned char *seq, size_t len) {
    rx_line_put(c, seq, len);
    c->proto.sgr_in_line = true;
}

void render_rx(zt_ctx *c, const unsigned char *buf, size_t n) {
    c->core.rx_bytes += n;
    if (c->core.paused) return;

    /* when popup is on-screen: still count bytes + push to scrollback
     * (via flush_line), but suppress screen writes so popup stays on top */
    bool live = (c->tui.sb_offset == 0 && !c->tui.popup_active);
    if (live) ob_cstr("\0338");

    if (c->log.hex_mode) {
        /* Accumulate bytes into hex_row[16]. When full, format a
         * proper hex dump line into log_line and call flush_line() so
         * it enters scrollback (enabling selection, watch, log, etc.).
         *
         * Format (78 chars, fits 80-col terminal):
         * XXXXXXXX  XX XX XX XX XX XX XX XX  XX XX XX XX XX XX XX XX  |................|
         */
        for (size_t i = 0; i < n; i++) {
            c->log.hex_row[c->log.hex_row_len++] = buf[i];
            if (c->log.hex_row_len == 16) {
                hex_flush_row(c);
            }
        }
    } else {
        /* ZT-003 / ADR-0009 (INVARIANTS §6): device RX is untrusted. Three
         * modes decide how device escapes reach the operator's terminal:
         *   ESC_RAW    (passthrough)     — everything verbatim (KGDB/full TUI);
         *   ESC_SGR    (sgr_passthrough) — only well-formed SGR passes, every
         *                                  other escape neutralized (DEFAULT);
         *   ESC_STRICT (neither)         — neutralize every escape.
         * passthrough wins over sgr_passthrough. */
        enum {
            ESC_STRICT,
            ESC_RAW,
            ESC_SGR
        } esc_mode = c->proto.passthrough       ? ESC_RAW
                     : c->proto.sgr_passthrough ? ESC_SGR
                                                : ESC_STRICT;
        for (size_t i = 0; i < n; i++) {
            unsigned char b = buf[i];

            /* Fast path: ordinary text with no parser mid-sequence. */
            if (b >= 0x20 && b < 0x7F && !c->proto.tab_echo &&
                (esc_mode == ESC_RAW ||
                 (c->proto.utf8_len == 0 &&
                  (esc_mode == ESC_STRICT || c->proto.sgr.state == ZT_SGR_NONE)))) {
                size_t run = plain_run(buf + i, n - i);
                rx_line_run(c, buf + i, run);
                i += run - 1;
                continue;
            }

            /* Tab completion echo capture: after Tab, Zephyr echoes the
             * flushed chars (skip those) then the completion suffix
             * (append to buffer).  Stop at [, \r, \n, ESC — all mark
             * the start of log output, not completion text. */
            if (c->proto.tab_echo) {
                if (b == '[' || b == '\r' || b == '\n' || b == 0x1B) {
                    c->proto.tab_echo = false;
                } else if (b >= 0x20 && b < 0x7F) {
                    if (c->proto.tab_skip > 0) {
                        c->proto.tab_skip--;
                    } else if (c->tui.input_len < ZT_INPUT_CAP - 1) {
                        c->tui.input_buf[c->tui.input_len++] = b;
                        c->tui.sent_len++;
                    }
                }
                /* \b from device — undo one captured char */
                if ((b == '\b' || b == 0x7F) && c->proto.tab_skip == 0) {
                    if (c->tui.input_len > 0 && c->tui.sent_len > 0) {
                        c->tui.input_len--;
                        c->tui.sent_len--;
                    }
                }
            }

            /* ESC, CR and LF end any half-received UTF-8 character, so its
             * leftover expectation can't make a following C1 introducer look
             * like a continuation byte (ZT-041). */
            if ((b == 0x1B || b == '\r' || b == '\n') && c->proto.utf8_len) utf8_abort(c);

            /* RAW: trusted device — \r dropped, \n flushes, all else verbatim. */
            if (esc_mode == ESC_RAW) {
                if (b == '\r') continue;
                if (b == '\n') {
                    flush_line(c);
                    continue;
                }
                rx_line_putc(c, b);
                continue;
            }

            /* SGR-filter: route ESC and mid-sequence bytes through the bounded
             * parser FIRST (so a \r/\n mid-CSI aborts the sequence rather than
             * stranding parser state into the next line). Only well-formed SGR
             * survives; REPROCESS loops back after neutralizing the rest. */
        sgr_reprocess:
            if (esc_mode == ESC_SGR && (c->proto.sgr.state != ZT_SGR_NONE || b == 0x1B)) {
                unsigned char seq[ZT_SGR_PARAM_CAP + 4];
                size_t        sl = 0;
                switch (sgr_feed(&c->proto.sgr, b, seq, &sl)) {
                case ZT_SGR_ACT_HOLD: continue;
                case ZT_SGR_ACT_EMIT_SGR: put_sgr(c, seq, sl); continue;
                case ZT_SGR_ACT_INERT:
                    for (size_t k = 0; k < sl; k++)
                        emit_inert_byte(c, seq[k]);
                    continue;
                case ZT_SGR_ACT_REPROCESS:
                    for (size_t k = 0; k < sl; k++)
                        emit_inert_byte(c, seq[k]);
                    goto sgr_reprocess; /* parser reset to NONE; re-handle b */
                }
            }

            /* STRICT default-deny, and SGR mode's non-sequence bytes: \r/\n
             * handled here; ESC/C0/DEL → inert caret notation; \t/printable pass. */
            if (b == '\r') continue;
            if (b == '\n') {
                flush_line(c);
                continue;
            }
            emit_inert_byte(c, b);
        }
    }
    if (live) ob_cstr("\0337");
    c->tui.ui_dirty = true;
}

/* End-of-frame sink: close the current line so every decoded frame is its own
 * scrollback entry even when the payload has no newline (ZT-065). In hex mode the
 * dump keeps its fixed 16-byte rows. */
void render_end_line(zt_ctx *c) {
    if (c->core.paused || c->log.hex_mode) return;
    if (c->proto.utf8_len) utf8_abort(c);
    if (c->log.line_len == 0) return;
    bool live = (c->tui.sb_offset == 0 && !c->tui.popup_active);
    if (live) ob_cstr("\0338");
    flush_line(c);
    if (live) ob_cstr("\0337");
    c->tui.ui_dirty = true;
}

/* rx_ingest() — the per-chunk RX dispatcher — moved to loop/runtime.c
 * (INVARIANTS §8): it orchestrates the ext (filter, hooks) and net
 * (http_broadcast) layers above render, so it belongs in the loop layer that
 * already owns the read loop; it's only ever called from runtime.c. */

/* log_notice() moved to core.c (INVARIANTS §8 — it uses only the core output
 * buffer + a ctx flag, so every layer can call down to it). Declared in core.h. */
