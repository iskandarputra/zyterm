/**
 * @file    core.h
 * @brief   Cross-cutting helpers — logging, output buffer, signals, terminal,
 *          monotonic time, CRC algorithms.
 *
 * Module: @c core/. Lowest layer of zyterm. Depends only on libc + POSIX.
 * Every other module is allowed to use these symbols.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_CORE_H_
#define ZYTERM_INTERNAL_CORE_H_

#include "zt_ctx.h"

#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <sys/types.h>

/* ── core/core.c ───────────────────────────────────────────────────────── */

/** printf-style warning to stderr, prefixed `zyterm:`. */
void zt_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/** printf-style fatal error to stderr, then `exit(1)`. Never returns. */
void zt_die(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));

/** Append a one-line trace record to `$ZYTERM_TRACE` if set. */
void zt_trace(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/** Register a per-run teardown hook, run by zt_embed_reset() and the embedded
 *  zt_die() path. Modules with file-static state call this from a constructor;
 *  idempotent. Keeps the reset wiring out of core (INVARIANTS §8). */
void zt_register_embed_reset(void (*fn)(void));

/** Flash a transient status banner in the HUD (auto-clears after ~2s). Pure ctx
 *  mutation; lives in core so any layer can call down to it (INVARIANTS §8). */
void set_flash(zt_ctx *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/** Print a one-line notice inline in the RX stream (via the core output buffer). */
void log_notice(zt_ctx *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/** Loop-safe `write(2)`; retries on short writes. Returns 0 on success. */
int zt_write_all(int fd, const void *buf, size_t n);

/** Convenience for `zt_write_all(fd, s, strlen(s))`. */
int zt_write_cstr(int fd, const char *s);

/** Bracket pthread_create() so the worker never receives SIGINT/SIGWINCH/…;
 *  those must interrupt the main thread's poll() (INVARIANTS §2). */
void zt_thread_sigmask_begin(sigset_t *saved);
void zt_thread_sigmask_end(const sigset_t *saved);

/** Post-fork, pre-exec: restore default SIGPIPE and an empty signal mask.
 *  Async-signal-safe. */
void zt_child_reset_signals(void);

/** Append bytes to the shared stdout output buffer. */
void ob_write(const void *p, size_t n);

/** Append a C string to the stdout output buffer. */
void ob_cstr(const char *s);

/** Flush the stdout output buffer. */
void ob_flush(void);

/** Register (or clear, with NULL) a tap that observes every byte the
 *  render path is about to write to stdout. Used by the cast recorder
 *  (see @ref cast_record_open). At most one callback is active. */
void ob_set_record_callback(void (*cb)(const unsigned char *buf, size_t n));

/** Difference between two monotonic timespecs, in seconds. */
double ts_diff_sec(const struct timespec *a, const struct timespec *b);

/** Fill @p t with the current monotonic time. */
void now(struct timespec *t);

/** Return cached "HH:MM:SS" for @p sec (wall-clock seconds). Re-runs
 *  localtime_r() only on second boundaries; everything else is a string
 *  compare. Not thread-safe — main-loop only. */
const char *zt_cached_hhmmss(time_t sec);

/** Mouse reports: button, drag, SGR coordinates. OFF covers what a device may
 *  have asked for too. */
#define ZT_MOUSE_ON "\033[?1000h\033[?1002h\033[?1006h"
#define ZT_MOUSE_OFF                                                                           \
    "\033[?1006l\033[?1015l\033[?1005l\033[?1003l\033[?1002l\033[?1000l\033[?9l\033[?1004l"
/** Undo every mode a program on the device can set in full-screen mode, except
 *  the alternate screen. Must cover the allow-list in proto/screen_filter.c. */
#define ZT_SCREEN_RESET                                                                        \
    "\033[?2026l" ZT_MOUSE_OFF "\033[4l\033[20l\033[?1l\033[?5l\033[?6l\033[?45l\033[?69l"     \
    "\033[?66l\033[?2004l\033[r\033[?7h\033[?25h\033>\017\033(B\033[m"

/** The terminal took no output for OB_STALL_MS. Cleared by whoever handles it. */
extern bool zt_g_tty_stalled;

/** rename(2) that fails with EEXIST instead of replacing @p to. */
int zt_rename_noreplace(const char *from, const char *to);

/* signal & terminal management */
void sig_winch(int s);
void install_signals(void);
void uninstall_signals(void);
void restore_terminal(void);
void setup_stdin_raw(void);

/** UTF-8-aware visible width of @p s with CSI escapes stripped. */
int visible_len(const char *s);

/* ── core/theme.c ──────────────────────────────────────────────────────── */

/** Work out how many colours the terminal can show from the environment. */
void        theme_init(zt_ctx *c);
void        theme_set(zt_ctx *c, zt_theme t);
const char *theme_name(zt_theme t);
bool        theme_parse(const char *s, zt_theme *out); /**< false on an unknown name. */
/** Complete SGR string for @p role (starts with a reset, sets no background). */
const char *th(const zt_ctx *c, zt_role role);
/** SGR string for a line that matched `--watch` pattern number @p slot. */
const char *th_watch(const zt_ctx *c, int slot);

/* ── core/crc.c ────────────────────────────────────────────────────────── */

uint32_t crc_compute(zt_crc_mode m, const unsigned char *buf, size_t n);
/** CRC-16/XMODEM (poly 0x1021, init 0) — the X/Y/ZMODEM block check. */
uint16_t    crc16_xmodem(const unsigned char *buf, size_t n);
size_t      crc_size(zt_crc_mode m);
const char *crc_name(zt_crc_mode m);

#endif /* ZYTERM_INTERNAL_CORE_H_ */
