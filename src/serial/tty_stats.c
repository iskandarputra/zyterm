/**
 * @file tty_stats.c
 * @brief Kernel-level TTY statistics (TIOCGICOUNT, TIOCMGET) + TCFLSH.
 *
 * These counters are the single most underused debugging surface in serial
 * development: they tell you the *hardware* is seeing framing / overrun /
 * parity errors or a BREAK condition, before anything reaches userspace.
 * We poll them at HUD cadence and render them in the status row, plus emit
 * a scrollback notice when any counter advances by >=1.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/serial.h"

#include <errno.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/serial.h>
#endif

/* TIOCM line bits are POSIX on Linux/BSD/macOS */
static const struct {
    unsigned    bit;
    const char *name;
} kLineBits[] = {
#ifdef TIOCM_DTR
    {TIOCM_DTR, "DTR"},
#endif
#ifdef TIOCM_RTS
    {TIOCM_RTS, "RTS"},
#endif
#ifdef TIOCM_CTS
    {TIOCM_CTS, "CTS"},
#endif
#ifdef TIOCM_DSR
    {TIOCM_DSR, "DSR"},
#endif
#ifdef TIOCM_CAR
    {TIOCM_CAR, "DCD"},
#endif
#ifdef TIOCM_RNG
    {TIOCM_RNG, "RI"},
#endif
};

const char *tty_stats_modem_str(unsigned mask, char *buf, size_t cap) {
    if (!buf || cap == 0) return "";
    size_t off = 0;
    for (size_t i = 0; i < sizeof kLineBits / sizeof kLineBits[0]; i++) {
        int on = (mask & kLineBits[i].bit) != 0;
        int w  = snprintf(buf + off, cap - off, "%s%s%s", on ? "\033[1m" : "\033[2m",
                          kLineBits[i].name, "\033[0m ");
        if (w < 0 || (size_t)w >= cap - off) break;
        off += (size_t)w;
    }
    return buf;
}

#if defined(__linux__)
/* Per-tick delta of a monotonic kernel counter. Clamps a decrease to 0:
 * after a reconnect / autobaud fd swap the freshly-enumerated device's
 * counters restart near 0 while our baseline still holds the old device's
 * totals, so a plain unsigned subtraction would underflow to ~UINT_MAX and
 * flash a bogus multi-billion error count (ZT-045). A counter going backwards
 * means "device reset" → no new errors this tick. */
static unsigned kern_delta(unsigned cur, unsigned base) {
    return cur >= base ? cur - base : 0;
}
#endif

void tty_stats_poll(zt_ctx *c) {
    if (!c || c->serial.fd < 0) return;
    /* Rate-limit to HUD cadence. This is called on every poll-loop tick — up to
     * thousands/s under high-baud RX — but the counters/modem lines are only
     * shown at ~HUD refresh, and each call is two ioctls. Gate on t_last_stats
     * (added for exactly this, but never previously read). First call runs
     * because t_last_stats is zero-initialised → a large diff. */
    struct timespec tnow;
    now(&tnow);
    if (ts_diff_sec(&tnow, &c->serial.t_last_stats) * 1000.0 < ZT_HUD_REFRESH_MS) return;

    /* Surface --threaded ring drops (INVARIANTS §4): flash once per new batch,
     * rate-limited to this HUD-cadence poll. The running total lives in the
     * Prometheus zyterm_rx_dropped_bytes_total counter. */
    unsigned long long dropped =
        atomic_load_explicit(&c->serial.spsc_dropped, memory_order_relaxed);
    if (dropped > c->serial.spsc_dropped_seen) {
        set_flash(c, "\xe2\x9a\xa0 RX ring dropped %llu bytes (reader behind)",
                  dropped - c->serial.spsc_dropped_seen);
        c->serial.spsc_dropped_seen = dropped;
    }
#if defined(__linux__)
    struct serial_icounter_struct ic;
    if (ioctl(c->serial.fd, TIOCGICOUNT, &ic) == 0) {
        /* The driver's counters are cumulative since the device was plugged in,
         * not since we opened it. Take the first sample after each (re)open as
         * the baseline; reporting it as a delta flashed errors that happened
         * before zyterm started. */
        if (!c->serial.kern_baselined) {
            c->serial.kern_frame_err   = (unsigned)ic.frame;
            c->serial.kern_overrun_err = (unsigned)ic.overrun;
            c->serial.kern_parity_err  = (unsigned)ic.parity;
            c->serial.kern_brk         = (unsigned)ic.brk;
            c->serial.kern_buf_overrun = (unsigned)ic.buf_overrun;
            c->serial.kern_baselined   = true;
        }
        /* Raise a flash the first time anything goes wrong per tick. */
        unsigned new_frame   = kern_delta((unsigned)ic.frame, c->serial.kern_frame_err);
        unsigned new_overrun = kern_delta((unsigned)ic.overrun, c->serial.kern_overrun_err);
        unsigned new_parity  = kern_delta((unsigned)ic.parity, c->serial.kern_parity_err);
        unsigned new_brk     = kern_delta((unsigned)ic.brk, c->serial.kern_brk);
        unsigned new_bufover = kern_delta((unsigned)ic.buf_overrun, c->serial.kern_buf_overrun);
        if (new_frame || new_overrun || new_parity || new_brk || new_bufover) {
            set_flash(c, "\xe2\x9a\xa0 kern: frame+%u over+%u par+%u brk+%u bufov+%u",
                      new_frame, new_overrun, new_parity, new_brk, new_bufover);
        }
        c->serial.kern_frame_err   = (unsigned)ic.frame;
        c->serial.kern_overrun_err = (unsigned)ic.overrun;
        c->serial.kern_parity_err  = (unsigned)ic.parity;
        c->serial.kern_brk         = (unsigned)ic.brk;
        c->serial.kern_buf_overrun = (unsigned)ic.buf_overrun;
    }
#endif
    int mstat = 0;
    if (ioctl(c->serial.fd, TIOCMGET, &mstat) == 0) c->serial.modem_lines = (unsigned)mstat;
    c->serial.t_last_stats = tnow;
}

void tty_stats_flush(zt_ctx *c) {
    if (!c || c->serial.fd < 0) return;
    /* Flush both RX and TX kernel queues so reconnect/rebooted-device
     * doesn't blast stale bytes into the new session. */
    (void)tcflush(c->serial.fd, TCIOFLUSH);
}
