/**
 * @file    proto.h
 * @brief   Wire/escape protocols — frame decoders, file-transfer, F-key macros,
 *          OSC 52/8, ANSI SGR pass-through, KGDB raw mode.
 *
 * Module: @c proto/.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_PROTO_H_
#define ZYTERM_INTERNAL_PROTO_H_

#include "log.h"

/* ── proto/framing.c ───────────────────────────────────────────────────── */
void framing_reset(zt_ctx *c);
/** Feed RX bytes into the frame decoder; calls render_rx() per complete frame. */
void framing_feed(zt_ctx *c, const unsigned char *buf, size_t n);
/** Encode + send a TX payload per current frame_mode + crc_mode. */
int         framing_send(zt_ctx *c, const unsigned char *payload, size_t n);
const char *framing_name(zt_frame_mode m);

/* ── proto/macros.c ────────────────────────────────────────────────────── */
int fkey_index(const unsigned char *buf, size_t n);
/** Parse F-key prefix; sets *out_consumed to the byte count if matched. */
int    fkey_index_consume(const unsigned char *buf, size_t n, size_t *out_consumed);
size_t expand_escapes(const char *src, char *dst, size_t cap);
void   macro_fire(zt_ctx *c, int fkey_idx);

/* ── proto/xmodem.c ────────────────────────────────────────────────────── */
int xmodem_send(zt_ctx *c, const char *path);
int xmodem_receive(zt_ctx *c, const char *path);
int ymodem_send(zt_ctx *c, const char *path);
int ymodem_receive(zt_ctx *c, const char *dir);
/** ZMODEM via lrzsz (`sz`/`rz`) — shells out and pipes through serial. */
int zmodem_send(zt_ctx *c, const char *path);
int zmodem_receive(zt_ctx *c, const char *dir);

/* ── proto/osc.c ───────────────────────────────────────────────────────── */
void osc52_copy(zt_ctx *c, const char *buf, size_t n);

/* ── proto/clipboard.c ─────────────────────────────────────────────────── */
/** Native X11 selection-owner copy. Returns true if the data was queued
 *  on the CLIPBOARD selection, false on no $DISPLAY / no xcb / OOM. */
bool clipboard_native_set(const char *buf, size_t n);

/* ── proto/sgr_passthrough.c ───────────────────────────────────────────── */
/** Feed one untrusted device-RX byte to the bounded SGR-only filter
 *  (ADR-0009). Pure: parser state is caller-owned, so it is unit-testable
 *  without a @ref zt_ctx and survives read()-chunk boundaries. On
 *  EMIT_SGR/INERT/REPROCESS it fills @c out (capacity ≥ ZT_SGR_PARAM_CAP+4)
 *  with the bytes to emit verbatim / neutralize and sets @c *outlen. */
zt_sgr_act sgr_feed(zt_sgr_parser *st, unsigned char b, unsigned char *out, size_t *outlen);

/* ── proto/screen_filter.c ─────────────────────────────────────────────── */
/** Filter device output for full-screen mode: screen drawing passes, everything
 *  that reaches beyond the screen is dropped (ADR-0011). @p out holds at least
 *  ZT_SCREEN_OUT_CAP(n). Returns the bytes written to it. */
size_t screen_filter(zt_screen_parser *st, const unsigned char *in, size_t n,
                     unsigned char *out);

/* ── proto/passthrough.c ───────────────────────────────────────────────── */
void passthrough_enter(zt_ctx *c);
void passthrough_exit(zt_ctx *c);
bool passthrough_handle(zt_ctx *c, const unsigned char *buf, size_t n);

/* ── proto/line_endings.c ──────────────────────────────────────────────── */
/** Worst-case output size for a translation of @c n bytes (LF→CRLF doubles). */
#define ZT_EOL_OUT_CAP(n) ((n) * 2u)
/** Parse a CLI token (`none|cr|lf|crlf|cr-crlf|lf-crlf`); returns -1 on bad. */
int eol_parse(const char *token, zt_eol_map *out);
/** Stable short name for an enum value (for HUD / `--help`). */
const char *eol_name(zt_eol_map m);
/** Apply the outgoing rewrite. Returns bytes written into @c out (≤ out_cap).
 *  @c out must be at least ZT_EOL_OUT_CAP(n) bytes. */
size_t eol_translate_out(zt_eol_map mode, zt_eol_state *st, const unsigned char *in, size_t n,
                         unsigned char *out, size_t out_cap);
/** Apply the incoming rewrite. Returns bytes written into @c out. */
size_t eol_translate_in(zt_eol_map mode, zt_eol_state *st, const unsigned char *in, size_t n,
                        unsigned char *out, size_t out_cap);

#endif /* ZYTERM_INTERNAL_PROTO_H_ */
