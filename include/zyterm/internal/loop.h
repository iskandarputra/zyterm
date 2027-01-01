/**
 * @file    loop.h
 * @brief   Event loop primitives — keyboard input parsing, send pipeline,
 *          optional RX reader thread, top-level run modes.
 *
 * Module: @c loop/. Topmost internal module; @c main.c is the only thing
 * allowed above it.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_LOOP_H_
#define ZYTERM_INTERNAL_LOOP_H_

#include "ext.h"

/* ── loop/input.c ──────────────────────────────────────────────────────── */
void load_history_into_buf(zt_ctx *c);
void handle_cmd_key(zt_ctx *c, unsigned char k);
void handle_settings_key(zt_ctx *c, const unsigned char *buf, size_t n);
void handle_escape_seq(zt_ctx *c, const unsigned char *buf, size_t n);
void insert_char(zt_ctx *c, unsigned char k);
void delete_before_cursor(zt_ctx *c);
void handle_stdin_chunk(zt_ctx *c, const unsigned char *buf, size_t n);
/** Repaint if something changed, at most once per frame. */
void paint_if_due(zt_ctx *c);

/* ── loop/send.c ───────────────────────────────────────────────────────── */
void trickle_send(zt_ctx *c, const unsigned char *buf, size_t n);
void direct_send(zt_ctx *c, const unsigned char *buf, size_t n);
void flush_unsent(zt_ctx *c);
/* Point c->core.rx_sink / tx_direct / tx_trickle at render_rx / direct_send /
 * trickle_send. Call once from the loop layer before any subsystem runs so
 * lower layers reach TX/RX through the ctx, not by naming these symbols. */
void loop_wire_sinks(zt_ctx *c);

/* ── loop/xfer.c ───────────────────────────────────────────────────────── */
typedef enum { ZT_XFER_YMODEM = 0, ZT_XFER_XMODEM, ZT_XFER_ZMODEM, ZT_XFER_TEXT } zt_xfer_proto;
const char *xfer_proto_name(zt_xfer_proto p);
/** Run one transfer to its end. @p path is the file to send, the file to create
 *  (XMODEM receive) or the directory to receive into. Returns 0, or -1 with the
 *  reason in xfer.err. Serves the UI and every service while it runs. */
int xfer_run(zt_ctx *c, zt_xfer_proto proto, bool send, const char *path);
/** Send text from memory, such as a paste. */
int xfer_send_text(zt_ctx *c, const unsigned char *buf, size_t n);
/** --send / --receive without the interface: exit status 0 or 1. */
int run_transfer(zt_ctx *c, zt_xfer_proto proto, bool send, const char *path);
/** For scripts: send and close the progress dialog again. */
int xfer_send_file(zt_ctx *c, int proto, const char *path);
/** Ctrl+A z: ask for a script. */
void script_prompt(zt_ctx *c);
/* The Ctrl+A u / U prompts. */
void xfer_prompt(zt_ctx *c, bool send);
void xfer_key(zt_ctx *c, const unsigned char *buf, size_t n);

/* ── loop/text.c ───────────────────────────────────────────────────────── */
/** Send @p in line by line at the --pace; xfer_run() is the way in. */
int text_send(zt_ctx *c, FILE *in);

/* ── loop/rx_thread.c ──────────────────────────────────────────────────── */
int    rx_thread_start(zt_ctx *c);
void   rx_thread_stop(zt_ctx *c);
size_t rx_thread_drain(zt_ctx *c, unsigned char *dst, size_t cap);
bool   rx_thread_is_running(zt_ctx *c);
/* True once the worker saw the device go away (EOF / hard error) and exited. */
bool rx_thread_link_down(zt_ctx *c);
/* Idempotent pause/unpause; bracket every c->serial.fd swap so the
 * worker can't race close+open. unpause respects spsc_enabled, so it's
 * a no-op when threaded mode wasn't requested. */
void rx_thread_pause(zt_ctx *c);
void rx_thread_unpause(zt_ctx *c);
/* Stop an orphaned worker on the embedded fatal-exit paths (zt_die,
 * sig_crash→host, zt_embed_reset) where the normal rx_thread_stop(&c) is
 * skipped by the siglongjmp. MAIN-THREAD ONLY (joins + frees). ZT-033. */
void rx_thread_embed_reset(void);

/* ── loop/runtime.c ────────────────────────────────────────────────────── */
int run_interactive(zt_ctx *c);
int run_dump(zt_ctx *c, int seconds);
int run_replay(zt_ctx *c);
/* Deliver up to about @p max ring bytes (--threaded) through the RX pipeline. */
void rx_ring_ingest(zt_ctx *c, size_t max);
/* Deliver raw bytes that were read from the port outside the main loop. */
void rx_deliver(zt_ctx *c, const unsigned char *buf, size_t n);
/* Drop all per-stream decoder state (framer, escapes, UTF-8, telnet, EOL):
 * after a reconnect the first bytes are unrelated to the last ones. */
void rx_reset_decoders(zt_ctx *c);
/* Read stdin once if poll() reported it; EOF or a dead terminal requests quit. */
void pump_stdin(zt_ctx *c, short revents);
/** stdin ended: quit, or go on without a viewer in a background session. */
void keys_gone(zt_ctx *c);
/* Optional services (filter, HTTP, metrics, session, hot-reload): their fds for
 * the poll set, and the per-iteration work. */
size_t services_poll_fds(const zt_ctx *c, struct pollfd *p, size_t cap);
void   services_tick(zt_ctx *c);

/* ── loop/autobaud.c ───────────────────────────────────────────────────── */
/* Probe common baud rates and adopt the best; pauses the reader thread around
 * the fd swap, so it lives in the loop layer (called only from main/input). */
int autobaud_probe(zt_ctx *c);

/* ── loop/reconnect.c ──────────────────────────────────────────────────── */
/* One reconnect attempt (re-resolve + reopen the device); returns 0 on success.
 * Declared here, not in serial.h: it orchestrates loop concerns (reader-thread
 * pause, framing reset) so it lives in the loop layer. */
int reconnect_attempt(zt_ctx *c);
/* The responsive wait-for-device loop: pauses the reader, pumps stdin for quit,
 * rediscovers the port, and unpauses on success. */
void run_reconnect_loop(zt_ctx *c);

#endif /* ZYTERM_INTERNAL_LOOP_H_ */
