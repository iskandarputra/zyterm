/**
 * @file    log.h
 * @brief   Persistent log file, JSONL emit, scrollback ring buffer.
 *
 * Module: @c log/.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_LOG_H_
#define ZYTERM_INTERNAL_LOG_H_

#include "serial.h"

/* ── log/logio.c ───────────────────────────────────────────────────────── */
void log_rotate_if_needed(zt_ctx *c);
void log_write_raw(zt_ctx *c, const unsigned char *buf, size_t n);
void log_emit_ts(zt_ctx *c, const char *tag);
void log_write(zt_ctx *c, const unsigned char *buf, size_t n);
void log_write_tx(zt_ctx *c, const unsigned char *buf, size_t n);
/* log_notice() moved to core.h (cross-cutting notification primitive). */
int         watch_match(const zt_ctx *c, const unsigned char *line, size_t len);
void        history_push(zt_ctx *c, const unsigned char *buf, size_t n);
const char *history_at(zt_ctx *c, int back);
void        history_free(zt_ctx *c);

/* ── log/log_json.c ────────────────────────────────────────────────────── */
void log_json_rx(zt_ctx *c, const unsigned char *buf, size_t n);
void log_json_tx(zt_ctx *c, const unsigned char *buf, size_t n);
void log_json_event(zt_ctx *c, const char *event, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/** Escape @p n bytes as the inside of a JSON string. Valid UTF-8 passes through;
 *  control bytes and bytes that are not part of a valid sequence become
 *  \u00XX, so the output is always valid JSON. @p out needs 6*n bytes; it is
 *  not NUL-terminated. Returns the bytes written. */
size_t zt_json_escape(const unsigned char *in, size_t n, char *out);
/** Length (2-4) of the valid UTF-8 multibyte sequence at @p s, 0 if invalid,
 *  -1 if the @p n bytes available are a valid but incomplete prefix. */
int zt_utf8_seq(const unsigned char *s, size_t n);

/* ── log/loglevel.c ────────────────────────────────────────────────────── */
/** True when --mute-dbg / --mute-inf hides this line. */
bool loglevel_muted(const zt_ctx *c, const unsigned char *line, size_t len);

/* ── log/record_cast.c ─────────────────────────────────────────────────── */
/** Open an asciinema cast v2 recording at @p path. Writes the JSON header
 *  immediately. Returns 0 on success, -1 on error (errno set). */
int cast_record_open(zt_ctx *c, const char *path);
/** Append rendered output bytes (typically called from ob_flush). Safe to
 *  call when no recording is active — becomes a no-op. */
void cast_record_o(const unsigned char *buf, size_t n);
/** Flush buffered events and close the file. Safe to call multiple times. */
void cast_record_close(zt_ctx *c);

/* ── log/pcapng.c ──────────────────────────────────────────────────────── */
/** --pcapng: start a file for Wireshark, or a new section in one. -1 with errno;
 *  EEXIST when @p path is something else. */
int pcapng_open(zt_ctx *c, const char *path);
/** One packet: the bytes that left (@p tx) or arrived at @p t (CLOCK_REALTIME).
 *  Stops with a notice when the disk is full. */
void pcapng_packet(zt_ctx *c, bool tx, const struct timespec *t, const unsigned char *buf,
                   size_t n);
void pcapng_now(zt_ctx *c, bool tx, const unsigned char *buf, size_t n);
void pcapng_close(zt_ctx *c);

/* ── log/scrollback.c ──────────────────────────────────────────────────── */
/* Storage only — the line ring. The viewport/selection API is in tui.h
 * (tui/scrollback_view.c). */
void scrollback_push(zt_ctx *c);
void scrollback_free(zt_ctx *c);

#endif /* ZYTERM_INTERNAL_LOG_H_ */
