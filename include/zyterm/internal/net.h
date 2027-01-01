/**
 * @file    net.h
 * @brief   Network-facing services — HTTP/SSE/WS bridge, Prometheus metrics
 *          exporter, detach/attach session multiplexer.
 *
 * Module: @c net/.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_NET_H_
#define ZYTERM_INTERNAL_NET_H_

#include <termios.h>
#include "tui.h"

#include <poll.h>

/* ── net/http.c ────────────────────────────────────────────────────────── */
int  http_start(zt_ctx *c, int port);
void http_stop(zt_ctx *c);
void http_tick(zt_ctx *c);
void http_broadcast(zt_ctx *c, const unsigned char *buf, size_t n);
void http_broadcast_tx(zt_ctx *c, const unsigned char *buf, size_t n);
void http_notify_input(zt_ctx *c);
/** Add the listener and every client to @p p (at most @p cap entries) so the
 *  main poll() wakes for them. Returns the number added. */
size_t http_poll_fds(const zt_ctx *c, struct pollfd *p, size_t cap);

/* ── net/metrics.c ─────────────────────────────────────────────────────── */
int  metrics_start(zt_ctx *c, const char *path);
void metrics_stop(zt_ctx *c);
void metrics_tick(zt_ctx *c);
/** Remove a stale socket at @p path; refuse anything that isn't a socket or is
 *  too long for sun_path. 0 on success, -1 with errno set. */
int zt_unix_path_prepare(const char *path);

/* ── net/session.c ─────────────────────────────────────────────────────── */
/** Is there a live session called @p name? */
bool session_running(const char *name);
/** Listen for viewers under @p name. Fails with EADDRINUSE if it is taken. */
int session_detach(zt_ctx *c, const char *name);
/** Open a session in this terminal. @p take: also if another window has it. */
int session_attach(const char *name, bool take);
/** Print the running sessions. */
int  session_list(void);
void session_tick(zt_ctx *c);
/** Relay device output to every attached client (non-blocking). */
void session_broadcast(zt_ctx *c, const unsigned char *buf, size_t n);
/** Disconnect clients, close the listener and remove its socket file. */
void session_stop(zt_ctx *c);

/* ── net/viewer.c ──────────────────────────────────────────────────────── */
typedef struct {
    bool           have;
    int            fl;
    struct termios attr;
} viewer_term; /**< The terminal as the viewer process found it. */
void viewer_term_save(viewer_term *t);
/** Split into session and viewer. 0: this is the session, go on. 1: this is the
 *  foreground process, done, exit with @p rc. -1: errno. */
int session_background(zt_ctx *c, bool headless, int *rc);
/** --headless: set-up is done, let the starting command return. */
void session_ready(zt_ctx *c);
/** Draw on the terminal behind @p in and @p out from now on; takes all fds. */
void session_viewer_open(zt_ctx *c, int sock, int in, int out);
/** Let the terminal go and run on without one. @p why is the message for the
 *  viewer, or 0 when it is gone already. */
void session_viewer_drop(zt_ctx *c, char why);
void session_viewer_tick(zt_ctx *c);
/** The viewer process: wait until the session lets go. Returns the exit status. */
int    session_view(int sock, const char *name, const viewer_term *t);

size_t session_poll_fds(const zt_ctx *c, struct pollfd *p, size_t cap);
void   session_embed_reset(void);

#endif /* ZYTERM_INTERNAL_NET_H_ */
