/**
 * @file reconnect.c
 * @brief Reconnect: probe + disconnect dialog + wait loop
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

/* ------------------------------ reconnect -------------------------------- */

/* Why the last attempt failed, if it is something the operator can act on. Empty
 * while the device is simply not there. */
static char            s_why[160];

static struct timespec s_up; /* when the link came back last */

static void            note_failure(zt_ctx *c, int err) {
    s_why[0] = '\0';
    errno    = err;
    if (err == EBUSY)
        snprintf(s_why, sizeof s_why, "in use by another program");
    else if (c->serial.is_socket)
        snprintf(s_why, sizeof s_why, "%s", transport_last_error());
    else if (err == EACCES)
        snprintf(s_why, sizeof s_why, "no permission to open it");
    errno = err;
}

/* Best-effort reopen: single attempt (run_interactive retries with poll timeout).
 *
 * PRECONDITION: callers must ensure the RX worker (if any) is suspended
 * before calling — installing a new c->serial.fd here would otherwise
 * race the worker's read on its dup of the old one. The wait loop in
 * run_reconnect_loop() and the 'r' handler in input.c both take care
 * of suspending around their call. */
int reconnect_attempt(zt_ctx *c) {
    /* If --port-glob / --match-vid-pid were given, re-resolve the device
     * path each attempt. A USB-serial adapter that comes back as a
     * different /dev/ttyUSBn after replug is then transparently picked
     * up; without these hints the device path is held fixed. */
    (void)port_rediscover(c);

    /* Started without the adapter: only now can it be recognised. */
    if (c->tui.never_connected) {
        (void)settings_load(c);
        history_open(c);
    }

    /* A socket connects on a helper thread: a name lookup can take many seconds
     * (ZT-079). Until it is done this fails with EINPROGRESS. */
    int fd = c->serial.is_socket
                 ? transport_open_async(c->serial.device)
                 : try_reopen_serial(c->serial.device, c->serial.baud, c->serial.data_bits,
                                     c->serial.parity, c->serial.stop_bits, c->serial.flow);
    if (fd < 0) {
        if (errno != EINPROGRESS) note_failure(c, errno);
        return -1;
    }
    c->serial.fd = fd;
    /* New stream: a half-received frame, escape or character from before the
     * drop must not swallow or corrupt the first new bytes. */
    rx_reset_decoders(c);
    char why[160];
    (void)serial_apply_lines(c, why, sizeof why);
    if (why[0]) log_notice(c, "%s", why);
    can_open(c);
    return 0;
}

/* Forward decls */

/* Centered modal shown while the device is disconnected. Amber border, animated
 * dots, and a footer hint. Redrawn each tick of the reconnect loop. */
void draw_disconnect_popup(zt_ctx *c, int dots) {
    char wait[300], line[48];
    snprintf(wait, sizeof wait, "%s %.*s", c->serial.device, dots < 3 ? dots : 3, "...");
    /* parity is stored as the ASCII selector ('n'/'e'/'o'), matching
     * setup_serial(), the HUD and the Ctrl+A p toggle — not a 0/1/2 code. */
    snprintf(line, sizeof line, "%u  %d%c%d", c->serial.baud, c->serial.data_bits,
             c->serial.parity == 'e' || c->serial.parity == 'E'   ? 'E'
             : c->serial.parity == 'o' || c->serial.parity == 'O' ? 'O'
                                                                  : 'N',
             c->serial.stop_bits);
    const zt_row rows[] = {
        {.label = "waiting for", .value = wait},
        {.label = "speed", .value = line},
        {.label = "problem", .value = s_why},
    };
    /* Cold start (never connected) vs. a mid-session drop get different
     * wording so the modal never claims a link was "lost" that never existed. */
    c->tui.dialog_page = 0;
    draw_dialog(c, c->tui.never_connected ? "no device yet" : "link lost", rows,
                s_why[0] ? 3 : 2, 1, visible_len(c->serial.device) + 20,
                "ctrl+a r retry now   ctrl+a x quit");
    ob_flush();
}

/* Wait-and-retry reconnect loop. Keeps the UI responsive while polling the
 * device with ZT_RECONNECT_MS granularity. Returns when reconnected, or
 * when the user quits.
 *
 * UX contract while disconnected:
 *   • PgUp / PgDn / arrow scroll the scrollback as normal. The modal popup
 *     auto-hides as soon as sb_offset > 0 so the user can read history
 *     they were monitoring before the unplug. The HUD shows a persistent
 *     "LINK LOST" label so the state is never lost — see draw_hud().
 *   • Mouse drag → in-app selection → OSC 52 copy works normally.
 *   • Ctrl+A / starts a scrollback search; n / N cycle hits.
 *   • Ctrl+A r force-retries; Ctrl+A x / q quits. All other Ctrl+A keys
 *     are no-ops (gated by c->tui.disconnected in handle_cmd_key) so a
 *     stray keystroke can't spawn a log file or toggle modes that don't
 *     make sense without a device.
 *   • Returning to bottom (sb_offset == 0) brings the modal back. */
void run_reconnect_loop(zt_ctx *c) {
    /* Stop the RX worker for the whole disconnect window — its dup of
     * the old fd would otherwise keep returning EIO and spinning. */
    rx_thread_pause(c);
    if (c->serial.fd >= 0) {
        close(c->serial.fd);
        c->serial.fd = -1;
    }
    /* On a cold start the link never existed, so a DISCONNECT event would be
     * spurious — the matching CONNECT fires below on first successful open. */
    if (!c->tui.never_connected) hooks_on_event(c, ZT_HOOK_EVENT_DISCONNECT);
    /* The dialog needs the screen. The mode comes back with the device. */
    bool was_full = c->tui.full;
    fullscreen_leave(c);
    /* Dismiss command mode + scrollbar drag; we will own the popup state. */
    c->tui.command_mode = false;
    c->tui.lines_mode   = false;
    c->xfer.ask         = 0;
    c->tui.sb_dragging  = false;
    c->tui.disconnected = true;
    apply_layout(c);
    c->tui.popup_active = false;
    draw_hud(c);
    draw_input(c);
    c->tui.ui_dirty    = false;

    int  dots          = 0;
    bool popup_visible = false;
    /* If the user wasn't already scrolling, drop the modal in. */
    if (c->tui.sb_offset == 0) {
        draw_disconnect_popup(c, dots);
        c->tui.popup_active = true;
        popup_visible       = true;
    }
    ob_flush();

    struct timespec last_try;
    now(&last_try);
    s_why[0] = '\0';
    /* A socket can try at once, unless the last link ended as soon as it began: a server
     * that hangs up on us would be called dozens of times a second (ZT-098). */
    if (c->serial.is_socket && ts_diff_sec(&last_try, &s_up) * 1000.0 >= ZT_RECONNECT_MS)
        (void)reconnect_attempt(c); /* only starts it */
    while (!zt_g_quit) {
        if (zt_g_winch) {
            zt_g_winch = 0;
            query_winsize(c);
            apply_layout(c);
            c->tui.popup_active = false;
            draw_hud(c);
            draw_input(c);
            popup_visible = false; /* force re-draw of popup below if needed */
        }
        /* Services stay up while the device is away: a browser or an attached
         * session keeps working, and metrics can report the outage. */
        struct pollfd   p[48] = {{.fd = zt_keys_fd(c), .events = POLLIN},
                                 {.fd = transport_async_fd(), .events = POLLIN}};
        size_t          np    = 2 + services_poll_fds(c, p + 2, sizeof p / sizeof p[0] - 2);
        struct timespec t;
        now(&t);
        int left = ZT_RECONNECT_MS - (int)(ts_diff_sec(&t, &last_try) * 1000.0);
        int due  = script_due_ms(c);
        if (due >= 0 && due < left) left = due;
        int pr = zt_poll(p, np, left > 0 ? left : 0);
        if (pr > 0) pump_stdin(c, p[0].revents);
        if (zt_g_quit) break;
        services_tick(c);
        now(&t);
        /* Service traffic alone must not speed up the retry cadence. */
        if (pr > 0 && !p[0].revents && !p[1].revents &&
            ts_diff_sec(&t, &last_try) * 1000.0 < ZT_RECONNECT_MS) {
            ob_flush();
            continue;
        }

        /* Repaint logic. Three cases:
         *   1. User is scrolling (sb_offset > 0) → hide modal, repaint
         *      scrollback + HUD when dirty. No popup tick.
         *   2. User just scrolled back to live (sb_offset == 0 but popup
         *      not visible yet) → fully repaint underlay (scrollback +
         *      HUD + input), then draw the modal fresh.
         *   3. Live view, modal already up → tick the spinner. */
        if (c->tui.sb_offset > 0) {
            if (c->tui.sb_redraw || c->tui.ui_dirty) {
                redraw_scrollback(c);
                draw_hud(c);
                draw_input(c);
                c->tui.sb_redraw = false;
                c->tui.ui_dirty  = false;
            }
            if (popup_visible) ob_cstr("\033[?25h"); /* the dialog hid the cursor */
            c->tui.popup_active = false;
            popup_visible       = false;
        } else {
            if (!popup_visible || c->tui.sb_redraw || c->tui.ui_dirty) {
                /* Underlay first (clears any prior popup pixels), then
                 * popup on top. */
                redraw_scrollback(c);
                draw_hud(c);
                draw_input(c);
                c->tui.sb_redraw = false;
                c->tui.ui_dirty  = false;
            }
            dots = (dots + 1) % 4;
            draw_disconnect_popup(c, dots);
            c->tui.popup_active = true;
            popup_visible       = true;
        }
        ob_flush();

        now(&last_try);
        if (reconnect_attempt(c) == 0) {
            /* Restart the RX worker (if --threaded) now that
             * c->serial.fd is valid again — it'll dup the new fd. */
            rx_thread_unpause(c);
            now(&s_up);
            c->tui.popup_active = false;
            c->tui.disconnected = false;
            /* Don't yank the view out from under a user mid-scroll —
             * just flash that we're back and let them PgDn to live
             * when they're ready. */
            apply_layout(c);
            if (c->tui.never_connected)
                set_flash(c, "\xe2\x9c\x93 connected to %s%s", c->serial.device,
                          c->ext.settings_file[0] ? " with your saved settings" : "");
            else
                set_flash(c, "\xe2\x9c\x93 reconnected");
            c->tui.never_connected = false;
            c->tui.ui_dirty        = true;
            hooks_on_event(c, ZT_HOOK_EVENT_CONNECT);
            if (was_full) fullscreen_enter(c);
            return;
        }
    }
    transport_async_drop();
    c->tui.popup_active = false;
    c->tui.disconnected = false;
    /* User quit mid-disconnect: leave the worker stopped — main is on
     * its way to teardown anyway and the fd is still -1. */
}
