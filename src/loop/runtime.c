/**
 * @file runtime.c
 * @brief run_interactive / run_dump / run_replay top loops
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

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

/* ------------------------------ run loop --------------------------------- */

/* RX is processed in slices so the normalisation scratch buffers have a fixed
 * size: no allocation per read, whatever the read size. */
#define RX_SLICE 4096

/* Log one slice and normalise it: strip telnet IAC (telnet:// only), then apply
 * --map-in. The filters are stateful across calls. A RAW log gets the bytes as
 * they came off the wire; TEXT and JSON logs get the normalised stream. Returns
 * the length left in *buf, which may point into @p tb or @p eb. */
static size_t rx_normalise(zt_ctx *c, const unsigned char **buf, size_t n,
                           unsigned char tb[RX_SLICE],
                           unsigned char eb[ZT_EOL_OUT_CAP(RX_SLICE)]) {
    if (c->log.format == ZT_LOG_RAW) log_write(c, *buf, n);
    if (c->serial.telnet) {
        memcpy(tb, *buf, n);
        n    = telnet_rx_filter(&c->serial.telnet_rx_st, tb, n);
        *buf = tb;
    }
    if (n > 0 && c->proto.map_in != ZT_EOL_NONE) {
        n    = eol_translate_in(c->proto.map_in, &c->proto.eol_state_in, *buf, n, eb,
                                ZT_EOL_OUT_CAP(RX_SLICE));
        *buf = eb;
    }
    if (n > 0 && c->log.format == ZT_LOG_TEXT) log_write(c, *buf, n);
    if (n > 0 && c->log.format == ZT_LOG_JSON) log_json_rx(c, *buf, n);
    return n;
}

/* Single RX ingestion dispatcher — one serial chunk in, fanned out to the
 * side-channels and the decode/render pipeline. Lives in the loop layer
 * (INVARIANTS §8) because it orchestrates modules above render — the log, the
 * HTTP/SSE bridge, attached sessions, the filter subprocess, and the framer —
 * all of which are down-calls from here:
 *   1. rx_normalise() logs the chunk and strips telnet / translates EOLs.
 *   2. HTTP broadcast and attached sessions see the normalised bytes.
 *   3. A running --filter takes the bytes (its output re-enters via render_rx).
 *   4. Else a configured framer decodes; else straight to render_rx.
 * Recursion is impossible: framing.c / filter.c always deliver line content via
 * render_rx(), never back through rx_ingest(). */
static void rx_ingest(zt_ctx *c, const unsigned char *buf, size_t n) {
    unsigned char tb[RX_SLICE], eb[ZT_EOL_OUT_CAP(RX_SLICE)];
    while (n > 0) {
        size_t               in = n > RX_SLICE ? RX_SLICE : n;
        const unsigned char *p  = buf;
        buf += in;
        n -= in;
        size_t k = rx_normalise(c, &p, in, tb, eb);
        if (k == 0) continue;
        if (c->net.http_fd >= 0) http_broadcast(c, p, k);
        if (c->net.session_fd >= 0) session_broadcast(c, p, k);
        if (c->ext.filter_pid > 0)
            filter_feed(c, p, k);
        else if (c->proto.mode != ZT_FRAME_RAW)
            framing_feed(c, p, k);
        else
            render_rx(c, p, k);
    }
}

void rx_ring_ingest(zt_ctx *c, size_t max) {
    unsigned char buf[RX_SLICE * 4];
    for (size_t done = 0; done < max;) {
        size_t n = rx_thread_drain(c, buf, sizeof buf);
        if (n == 0) return;
        rx_ingest(c, buf, n);
        done += n;
    }
}

void rx_reset_decoders(zt_ctx *c) {
    render_end_line(c);
    framing_reset(c);
    memset(&c->proto.sgr, 0, sizeof c->proto.sgr);
    memset(&c->proto.eol_state_in, 0, sizeof c->proto.eol_state_in);
    c->proto.utf8_len        = 0;
    c->proto.utf8_cont       = 0;
    c->serial.telnet_rx_st   = 0;
    c->serial.kern_baselined = false;
}

/* Errors that mean "this link is dead", for ttys and TCP sockets alike. */
static bool link_errno(int e) {
    switch (e) {
    case EIO:
    case ENXIO:
    case ENODEV:
    case EBADF:
    case EPIPE:
    case ECONNRESET:
    case ECONNABORTED:
    case ETIMEDOUT:
    case ENOTCONN:
    case ENETDOWN:
    case ENETUNREACH:
    case EHOSTUNREACH: return true;
    default: return false;
    }
}

/* Most bytes taken from the device before stdin and the screen get a turn. */
#define RX_TICK_BYTES 65536u

/* Read the serial fd until it has nothing more or @p max bytes were delivered
 * to @p sink. A tty returns at most one line-discipline buffer (4095 bytes) per
 * read, so a short read does not mean "drained". Returns 0 while the link is
 * usable, -1 with errno set when it is gone (errno 0 = the peer closed). */
static int serial_drain(zt_ctx *c, size_t max,
                        void (*sink)(zt_ctx *, const unsigned char *, size_t)) {
    static unsigned char buf[ZT_READ_CHUNK]; /* scratch only, no carried state */
    for (size_t done = 0; done < max;) {
        ssize_t r = read(c->serial.fd, buf, sizeof buf);
        if (r > 0) {
            sink(c, buf, (size_t)r);
            done += (size_t)r;
            continue;
        }
        if (r == 0) {
            /* A VMIN=0 tty reads 0 when idle; only a socket means EOF by it.
             * Treating a closed TCP peer as "no data" spun at 100% CPU and never
             * reconnected (ZT-060). */
            if (!c->serial.is_socket) return 0;
            errno = 0;
            return -1;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
    return 0;
}

void pump_stdin(zt_ctx *c, short revents) {
    unsigned char buf[4096];
    if (revents & POLLIN) {
        /* One read per poll(): stdin is blocking, so a second read() after an
         * exactly-full one would hang. poll() reports any remainder at once. */
        ssize_t r = read(STDIN_FILENO, buf, sizeof buf);
        if (r > 0) {
            handle_stdin_chunk(c, buf, (size_t)r);
            c->tui.ui_dirty = true;
        } else if (r == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK))
            zt_g_quit = 1;
        return; /* on HUP too: read what is queued before giving up */
    }
    if (revents & (POLLERR | POLLHUP | POLLNVAL)) zt_g_quit = 1;
}

size_t services_poll_fds(const zt_ctx *c, struct pollfd *p, size_t cap) {
    size_t n = 0;
    if (c->ext.filter_stdout_fd >= 0 && c->ext.filter_pid > 0 && n < cap)
        p[n++] = (struct pollfd){.fd = c->ext.filter_stdout_fd, .events = POLLIN};
    if (c->net.metrics_fd >= 0 && n < cap)
        p[n++] = (struct pollfd){.fd = c->net.metrics_fd, .events = POLLIN};
    if (c->ext.profile_inotify_fd > 0 && n < cap)
        p[n++] = (struct pollfd){.fd = c->ext.profile_inotify_fd, .events = POLLIN};
    n += http_poll_fds(c, p + n, cap - n);
    n += session_poll_fds(c, p + n, cap - n);
    return n;
}

void services_tick(zt_ctx *c) {
    if (c->ext.filter_stdout_fd >= 0) filter_drain(c);
    if (c->net.http_fd >= 0) http_tick(c);
    if (c->net.metrics_fd >= 0) metrics_tick(c);
    if (c->net.session_fd >= 0) session_tick(c);
    if (c->ext.profile_inotify_fd > 0) profile_watch_tick(c);
    if (c->ext.hooks) hooks_reap(c);
}

#define FRAME_MS 16

/* Milliseconds since the last repaint. */
static double paint_age_ms(const zt_ctx *c) {
    struct timespec t;
    now(&t);
    return ts_diff_sec(&t, &c->core.t_last_paint) * 1000.0;
}

/* Repaint if something changed, at most once per frame.
 *
 * Frame-rate cap (~60 fps): at high baud rates each RX chunk sets ui_dirty,
 * which used to force a draw_hud + draw_input on every loop iteration. Even with
 * output buffering, the downstream terminal's reflow + repaint cost dominates
 * and the user sees jitter. Bytes still hit log/scrollback immediately.
 *
 * Tab-completion echo (c->proto.tab_echo) bypasses the cap: the user is actively
 * watching the input bar grow letter-by-letter. */
static void paint_if_due(zt_ctx *c) {
    if (c->tui.popup_active) return;
    double age = paint_age_ms(c);
    /* Clock and rates in the HUD must move even while events keep poll() from
     * ever timing out. */
    if (age >= ZT_HUD_REFRESH_MS) c->tui.ui_dirty = true;
    if (!c->tui.ui_dirty || (age < FRAME_MS && !c->proto.tab_echo)) return;
    if (c->tui.sb_redraw) {
        redraw_scrollback(c);
        if (c->tui.sb_offset == 0) {
            /* back to live — restore cursor at bottom of scroll region */
            char mv[32];
            snprintf(mv, sizeof mv, "\033[%d;1H\0337", c->tui.rows - 1);
            ob_cstr(mv);
        }
        c->tui.sb_redraw = false;
    }
    draw_hud(c);
    draw_input(c);
    c->tui.ui_dirty = false;
    now(&c->core.t_last_paint);
}

/* poll() timeout: wake for a pending repaint or a debounced reload. Without the
 * first, a change that arrived inside the frame cap stayed invisible until the
 * next event. */
static int loop_timeout_ms(const zt_ctx *c) {
    int ms = ZT_HUD_REFRESH_MS;
    if (c->tui.ui_dirty && !c->tui.popup_active) {
        double left = FRAME_MS - paint_age_ms(c);
        ms          = left > 0 ? (int)left + 1 : 0;
    }
    int due = profile_watch_due_ms(c);
    return due >= 0 && due < ms ? due : ms;
}

/* Top-of-screen masthead. Reflects the live link state: a green "connected"
 * line normally, an amber "waiting for <device>" line when we booted with the
 * device absent (c->tui.disconnected). Brackets the write in DECRC/DECSC so it
 * lands in the saved-cursor region without disturbing the scroll position. */
static void draw_masthead(zt_ctx *c) {
    char banner[512];
    int  bn;
    if (c->tui.disconnected) {
        bn = snprintf(banner, sizeof banner,
                      "\0338\033[38;5;60m\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\033[0m "
                      "\033[1;38;5;111mzyterm " ZT_VERSION "\033[0m "
                      "\033[38;5;60m\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\033[0m\r\n"
                      "    \033[38;5;208m\xe2\x97\x8c\033[0m "
                      "\033[38;5;252mwaiting for "
                      "\033[1;38;5;220m%s\033[0;38;5;252m @ "
                      "\033[1;38;5;80m%u\033[0;38;5;252m baud \xe2\x80\xa6\033[0m\r\n"
                      "    \033[38;5;60m\xe2\x94\x94\033[0m "
                      "\033[38;5;245mCtrl+A x \xe2\x86\x92 quit  "
                      "\xc2\xb7  Ctrl+A r \xe2\x86\x92 retry now\033[0m\r\n\0337",
                      c->serial.device, c->serial.baud);
    } else {
        bn = snprintf(banner, sizeof banner,
                      "\0338\033[38;5;60m\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\033[0m "
                      "\033[1;38;5;111mzyterm " ZT_VERSION "\033[0m "
                      "\033[38;5;60m\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\033[0m\r\n"
                      "    \033[38;5;114m\xe2\x97\x8f\033[0m "
                      "\033[38;5;252mconnected to "
                      "\033[1;38;5;183m%s\033[0;38;5;252m @ "
                      "\033[1;38;5;80m%u\033[0;38;5;252m baud\033[0m\r\n"
                      "    \033[38;5;60m\xe2\x94\x94\033[0m "
                      "\033[38;5;245mCtrl+A \xe2\x86\x92 menu  "
                      "\xc2\xb7  Ctrl+A ? \xe2\x86\x92 help  "
                      "\xc2\xb7  drag \xe2\x86\x92 select+copy\033[0m\r\n\0337",
                      c->serial.device, c->serial.baud);
    }
    /* snprintf reports the untruncated length (long device path): clamp. */
    if (bn >= (int)sizeof banner) bn = (int)sizeof banner - 1;
    if (bn > 0) (void)zt_write_all(STDOUT_FILENO, banner, (size_t)bn);
}

int run_interactive(zt_ctx *c) {
    setup_stdin_raw();
    /* Register restore_terminal at most once per process — ATEXIT_MAX is
     * typically 32, and when embedded in zy we'd exhaust it quickly. */
    static bool s_atexit_registered = false;
    if (!s_atexit_registered) {
        atexit(restore_terminal);
        s_atexit_registered = true;
    }
    query_winsize(c);

    /* alt screen + SGR mouse tracking + cursor on (managed once here,
     * never per frame — see draw_hud()/draw_input() comments).
     *   1000 = button events (press/release + wheel)
     *   1002 = also report motion while a button is held (drag)
     *   1006 = SGR extended coords (reliable beyond col 223)
     *   ?25h cursor visible
     *   ?12l stop the cursor from blinking (AT&T 610). On terminals
     *        that ignore ?12l (rare), the DECSCUSR "2 q" below also
     *        forces a steady block. Without these the input-bar caret
     *        flickers at the terminal's default 1–2 Hz blink rate
     *        which the user perceives as UI jitter on every keystroke.
     *   2 q  DECSCUSR steady block style.
     * Mouse tracking is ON by default. zyterm captures every click,
     * drag and wheel event so we can offer:
     *   • wheel-up/down              → scroll scrollback
     *   • left click + drag (body)   → in-app text selection (cells
     *                                   highlighted in reverse video,
     *                                   text copied to system clipboard
     *                                   via OSC 52 on release)
     *   • right click on selection   → re-copy to clipboard
     *   • left drag on right column  → scrollbar jump
     * This is the only way to have wheel scroll AND mouse-driven copy
     * in the same session: with the host terminal owning the mouse, the
     * wheel scrolls the host's (empty alt-screen) scrollback instead of
     * ours. Toggle OFF with Ctrl+A m to fall back to native host-terminal
     * selection (no app-level wheel/scrollbar drag, no OSC 52 copy). */
    (void)zt_write_cstr(STDOUT_FILENO, "\033[?1049h\033[?1000h\033[?1002h\033[?1006h"
                                       "\033[?25h\033[?12l\033[2 q");
    zt_g_ui_active        = true;
    c->tui.mouse_tracking = true;
    apply_layout(c);

    draw_masthead(c);
    draw_hud(c);
    draw_input(c);
    ob_flush();

    now(&c->core.t_start);
    c->core.t_last_hud   = c->core.t_start;
    c->core.t_last_paint = c->core.t_start;
    c->tui.ui_dirty      = false;

    /* Cold start with the device absent: park in the wait-for-device loop
     * before the main poll loop ever runs. It draws the "waiting for <device>"
     * modal and returns once the link is up (or the user quits). On success it
     * has already fired the CONNECT hook and restarted the reader thread, so
     * we just refresh the masthead to the connected variant and fall through. */
    if (c->tui.disconnected) {
        run_reconnect_loop(c);
        if (zt_g_quit) return 0;
        draw_masthead(c);
        c->tui.ui_dirty = true;
    }

    /* serial + stdin + wake pipe + every service fd (HTTP and session tables
     * are bounded; extras are still served by the periodic tick). */
    struct pollfd pfds[48];

    while (!zt_g_quit) {
        if (zt_g_winch) {
            zt_g_winch = 0;
            query_winsize(c);
            apply_layout(c);
        }

        /* Threaded mode: the worker owns serial reads and writes to the
         * SPSC ring; we poll the wake-pipe for "data ready" and keep
         * serial.fd in the set with events=0 so the kernel still reports
         * POLLHUP/POLLERR for hot-unplug detection without firing POLLIN
         * (which would race the worker). */
        bool threaded = c->serial.spsc_enabled && rx_thread_is_running(c);
        pfds[0]       = (struct pollfd){.fd = c->serial.fd, .events = threaded ? 0 : POLLIN};
        pfds[1]       = (struct pollfd){.fd = STDIN_FILENO, .events = POLLIN};
        pfds[2]       = (struct pollfd){.fd     = threaded ? c->serial.spsc_wake_pipe[0] : -1,
                                        .events = POLLIN};
        size_t npfds  = 3 + services_poll_fds(c, pfds + 3, sizeof pfds / sizeof pfds[0] - 3);

        int    pr     = poll(pfds, npfds, loop_timeout_ms(c));
        if (pr < 0) {
            if (errno == EINTR) continue;
            zt_warn("zyterm: poll: %s", strerror(errno));
            break;
        }

        /* Decide whether the link is gone, delivering everything it still holds
         * first: a hung-up device or closed peer can have buffered RX, on the fd
         * and (--threaded) in the ring (ZT-027, ZT-036). */
        bool gone = false;
        int  err  = 0;
        bool hup  = (pfds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0;
        if (threaded) {
            if (pfds[2].revents) rx_ring_ingest(c, RX_TICK_BYTES);
            gone = hup || rx_thread_link_down(c);
            if (gone) {
                rx_thread_pause(c); /* joins, then delivers the rest of the ring */
                if (serial_drain(c, SIZE_MAX, rx_ingest) != 0) err = errno;
            }
        } else if (pfds[0].revents) {
            gone = serial_drain(c, hup ? SIZE_MAX : RX_TICK_BYTES, rx_ingest) != 0;
            if (gone) err = errno;
            gone = gone || hup;
        }
        if (gone) {
            if (!c->core.reconnect || (err != 0 && !link_errno(err))) {
                if (err != 0)
                    zt_warn("zyterm: read(serial): %s", strerror(err));
                else
                    zt_warn("zyterm: %s",
                            c->serial.is_socket ? "connection closed" : "serial hung up");
                break;
            }
            run_reconnect_loop(c);
            continue; /* re-checks zt_g_quit: Ctrl+A x inside the popup */
        }

        pump_stdin(c, pfds[1].revents);
        services_tick(c);
        tty_stats_poll(c);
        paint_if_due(c);
        ob_flush();
    }
    return 0;
}

/* Tiny line accumulator for hooks: dump mode bypasses render_rx, so RX is split
 * into lines here. Long unterminated lines are flushed at buffer-full to keep
 * the matcher fed. */
static struct {
    unsigned char buf[1024];
    size_t        len;
} s_dump_line;

static void dump_sink(zt_ctx *c, const unsigned char *buf, size_t n) {
    c->core.rx_bytes += (uint64_t)n;
    unsigned char tb[RX_SLICE], eb[ZT_EOL_OUT_CAP(RX_SLICE)];
    while (n > 0) {
        size_t               in = n > RX_SLICE ? RX_SLICE : n;
        const unsigned char *p  = buf;
        size_t               k  = rx_normalise(c, &p, in, tb, eb);
        buf += in;
        n -= in;
        /* stdout is the capture: device bytes, minus telnet negotiation and with
         * --map-in applied — both no-ops on a plain serial port. */
        cast_record_o(p, k);
        if (zt_write_all(STDOUT_FILENO, p, k) != 0) {
            zt_g_quit = 1; /* reader went away (`| head`) or disk full */
            return;
        }
        if (!c->ext.hooks) continue;
        for (size_t i = 0; i < k; i++) {
            if (p[i] == '\n' || s_dump_line.len == sizeof s_dump_line.buf) {
                hooks_on_line(c, s_dump_line.buf, s_dump_line.len);
                s_dump_line.len = 0;
            }
            if (p[i] != '\n' && p[i] != '\r') s_dump_line.buf[s_dump_line.len++] = p[i];
        }
    }
}

int run_dump(zt_ctx *c, int seconds) {
    struct pollfd pfd = {.fd = c->serial.fd, .events = POLLIN};
    now(&c->core.t_start);
    struct timespec deadline = c->core.t_start;
    if (seconds > 0) deadline.tv_sec += seconds;
    int rc          = 0;
    s_dump_line.len = 0;

    while (!zt_g_quit) {
        int timeout_ms = -1;
        if (seconds > 0) {
            struct timespec t;
            now(&t);
            double rem = ts_diff_sec(&deadline, &t);
            if (rem <= 0) break;
            timeout_ms = (int)(rem * 1000.0) + 1;
        }
        int pr = poll(&pfd, 1, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue; /* the deadline check above ends the capture */
        bool hup = (pfd.revents & (POLLERR | POLLNVAL | POLLHUP)) != 0;
        if (serial_drain(c, hup ? SIZE_MAX : RX_TICK_BYTES, dump_sink) != 0 || hup) {
            if (!hup && errno != 0 && !link_errno(errno)) rc = 1;
            break;
        }
        hooks_reap(c);
    }
    if (s_dump_line.len > 0) hooks_on_line(c, s_dump_line.buf, s_dump_line.len);
    struct timespec t;
    now(&t);
    fprintf(stderr, "\nzyterm: captured %llu bytes in %.2fs\n",
            (unsigned long long)c->core.rx_bytes, ts_diff_sec(&t, &c->core.t_start));
    return rc;
}

/* ------------------------------ replay ----------------------------------- */

/* Replay a previously-captured log file as if it came from the device.
 * Interactive UI stays live; serial_fd is not used. */
int run_replay(zt_ctx *c) {
    FILE *f = fopen(c->core.replay_path, "rb");
    if (!f) zt_die("zyterm: open(%s): %s", c->core.replay_path, strerror(errno));

    setup_stdin_raw();
    {
        static bool s_atexit_registered = false;
        if (!s_atexit_registered) {
            atexit(restore_terminal);
            s_atexit_registered = true;
        }
    }
    query_winsize(c);
    /* Mouse capture ON — see run_interactive() for full rationale.
     * Replay mode benefits because the user typically wants to copy
     * snippets of recorded traffic; in-app selection makes that just
     * work without involving the host terminal. */
    (void)zt_write_cstr(STDOUT_FILENO, "\033[?1049h\033[?1000h\033[?1002h\033[?1006h"
                                       "\033[?25h\033[?12l\033[2 q");
    zt_g_ui_active        = true;
    c->tui.mouse_tracking = true;
    apply_layout(c);

    char banner[512];
    int  bn = snprintf(banner, sizeof banner,
                       "\0338\033[38;5;60m\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\033[0m "
                        "\033[1;38;5;111mzyterm " ZT_VERSION "\033[0m "
                        "\033[38;5;235m\033[48;5;220m \033[1;30mREPLAY\033[22m \033[0m "
                        "\033[38;5;252m%s\033[0m\r\n"
                        "    \033[38;5;60m\xe2\x94\x94\033[0m "
                        "\033[38;5;245mCtrl+A x to exit\033[0m\r\n\0337",
                       c->core.replay_path);
    /* snprintf reports the untruncated length (long device path): clamp. */
    if (bn >= (int)sizeof banner) bn = (int)sizeof banner - 1;
    if (bn > 0) (void)zt_write_all(STDOUT_FILENO, banner, (size_t)bn);
    draw_hud(c);
    draw_input(c);
    ob_flush();

    now(&c->core.t_start);
    c->core.t_last_hud   = c->core.t_start;
    c->core.t_last_paint = c->core.t_start;
    /* Pace: speed 1.0 ≈ 100 us per byte (~10 kB/s, a 115200-baud line); 0 means
     * as fast as possible. Bytes go out in chunks of about one frame each. */
    double byte_ms = c->core.replay_speed > 0.0 ? 0.1 / c->core.replay_speed : 0.0;
    size_t chunk   = RX_SLICE;
    if (byte_ms > 0.0 && byte_ms * RX_SLICE > FRAME_MS) {
        chunk = (size_t)(FRAME_MS / byte_ms);
        if (chunk == 0) chunk = 1;
    }

    unsigned char rbuf[RX_SLICE];
    struct pollfd pf      = {.fd = STDIN_FILENO, .events = POLLIN};
    double        due_ms  = 0.0; /* when the next chunk plays, from t_start */
    bool          playing = true;

    while (!zt_g_quit) {
        if (zt_g_winch) {
            zt_g_winch = 0;
            query_winsize(c);
            apply_layout(c);
        }
        if (playing) {
            struct timespec t;
            now(&t);
            if (ts_diff_sec(&t, &c->core.t_start) * 1000.0 >= due_ms) {
                size_t got = fread(rbuf, 1, chunk, f);
                if (got > 0) {
                    rx_ingest(c, rbuf, got);
                    due_ms += byte_ms * (double)got;
                } else {
                    playing = false;
                    fclose(f);
                    f = NULL;
                    log_notice(c, "replay complete — press Ctrl+A x to quit");
                }
            }
        }
        paint_if_due(c);
        ob_flush();

        int timeout = loop_timeout_ms(c);
        if (playing) {
            struct timespec t;
            now(&t);
            double left = due_ms - ts_diff_sec(&t, &c->core.t_start) * 1000.0;
            int    ms   = left > 0 ? (left < 1000.0 ? (int)left + 1 : 1000) : 0;
            if (ms < timeout) timeout = ms;
        }
        pf.revents = 0;
        if (poll(&pf, 1, timeout) > 0) pump_stdin(c, pf.revents);
        if (c->ext.hooks) hooks_reap(c);
    }
    if (f) fclose(f);
    return 0;
}
