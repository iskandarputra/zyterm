/**
 * @file input.c
 * @brief Keyboard + escape + mouse + command-mode dispatch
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

/* ------------------------------ stdin handling --------------------------- */

void load_history_into_buf(zt_ctx *c) {
    const char *s = history_at(c, c->tui.hist_view);
    if (!s) return;
    size_t n = strlen(s);
    if (n >= ZT_INPUT_CAP) n = ZT_INPUT_CAP - 1;
    memcpy(c->tui.input_buf, s, n);
    c->tui.input_len = n;
    c->tui.sent_len  = 0;
    c->tui.cursor    = n;
}

static bool read_lines(zt_ctx *c) {
    int m = 0;
    if (ioctl(c->serial.fd, TIOCMGET, &m) != 0) return false;
    c->serial.modem_lines = (unsigned)m;
    return true;
}

/* Keys in the control-line dialog: d/r switch DTR/RTS, D/R pulse them. The new
 * state is kept as the operator's wish, so a reconnect restores it. */
static void handle_lines_key(zt_ctx *c, unsigned char k) {
    bool is_rts = k == 'r' || k == 'R', pulse = k == 'D' || k == 'R';
    if (k != 'd' && k != 'D' && !is_rts) {
        if (k != 0x1B && k != 'q' && k != '\r' && k != '\n') return;
        c->tui.lines_mode   = false;
        c->tui.popup_active = false;
        apply_layout(c);
        return;
    }
    const char *owner = is_rts ? serial_rts_owner(c) : NULL;
    int         bit   = is_rts ? TIOCM_RTS : TIOCM_DTR;
    if (owner) return; /* the dialog says who owns it and offers no key */
    bool ok = c->serial.fd >= 0 && read_lines(c);
    bool on = ok && !(c->serial.modem_lines & (unsigned)bit);
    ok      = ok && serial_set_line(c->serial.fd, bit, on) == 0;
    if (ok && pulse) {
        /* Bounded, and shorter than the break sent by Ctrl+A b. */
        usleep(100000);
        ok = serial_set_line(c->serial.fd, bit, !on) == 0;
    } else if (ok)
        *(is_rts ? &c->serial.rts : &c->serial.dtr) = on ? ZT_LINE_ON : ZT_LINE_OFF;
    if (!ok) {
        set_flash(c, "%s: %s", is_rts ? "RTS" : "DTR",
                  c->serial.fd < 0 ? "no device" : strerror(errno));
        handle_lines_key(c, 0x1B);
        return;
    }
    (void)read_lines(c);
    draw_lines_dialog(c);
}

/* A serial line carries no window size, so type it into the board's shell. Only
 * ever on request: at a login or boot prompt it would be garbage. */
static void send_window_size(zt_ctx *c) {
    char cmd[64];
    query_winsize(c);
    int n = snprintf(cmd, sizeof cmd, "stty rows %d cols %d\r", c->tui.rows, c->tui.cols);
    direct_send(c, (const unsigned char *)cmd, (size_t)n);
    set_flash(c, "told the board: %d rows, %d columns", c->tui.rows, c->tui.cols);
}

/* Keys in full-screen mode. Everything goes to the device as typed, except what
 * follows Ctrl+A: Ctrl+A or a sends one, v, Esc or Enter returns, V sends the
 * window size and stays. Any other command returns first, as it needs the screen. */
static void fullscreen_keys(zt_ctx *c, const unsigned char *buf, size_t n) {
    while (n > 0 && c->tui.full) {
        if (!c->tui.full_prefix) {
            const unsigned char *a = memchr(buf, 0x01, n);
            size_t               k = a ? (size_t)(a - buf) : n;
            direct_send(c, buf, k);
            c->tui.full_prefix = a != NULL;
            buf += k + (a != NULL);
            n -= k + (a != NULL);
            continue;
        }
        unsigned char k    = *buf++;
        c->tui.full_prefix = false;
        n--;
        if (k == 0x01 || k == 'a') {
            direct_send(c, (const unsigned char *)"\x01", 1);
        } else if (k == 'V') {
            send_window_size(c);
        } else {
            fullscreen_leave(c);
            if (k != 'v' && k != 0x1B && k != '\r') handle_cmd_key(c, k);
        }
    }
    if (n > 0) handle_stdin_chunk(c, buf, n);
}

void handle_cmd_key(zt_ctx *c, unsigned char k) {
    c->tui.command_mode = false;
    /* While disconnected, refuse only keys that would talk to a serial
     * fd we don't have. Everything else (scroll, search, copy, settings,
     * log toggle, help, mouse) stays available so the user can review
     * what was on screen before the unplug, copy text, etc. */
    if (c->tui.disconnected) {
        switch (k) {
        case 'a': /* would direct_send(0x01) */
        case 'A': /* autobaud probe needs a device */
        case 'b':
        case 'B': /* tcsendbreak */
        case 'w':
        case 'W': /* DTR/RTS */
        case 'u':
        case 'U': /* file transfer */
        case 'v':
        case 'V': /* full screen, window size */
            set_flash(c, "no device \xe2\x80\x94 Ctrl+A r to retry, Ctrl+A x to quit");
            c->tui.popup_active = false;
            return;
        case 'r':
        case 'R':
            /* Just nudge the wait loop — DON'T call reconnect_attempt /
             * run_reconnect_loop here. We're already inside the wait
             * loop and the next tick (≤ ZT_RECONNECT_MS) will call
             * reconnect_attempt naturally; running it from the handler
             * would risk a double-open and a recursive
             * run_reconnect_loop on failure. */
            set_flash(c, "retrying \xe2\x80\xa6");
            c->tui.popup_active = false;
            return;
        default: break; /* fall through to normal handler */
        }
    }
    c->tui.popup_active = false;
    switch (k) {
    case 'q':
    case 'Q':
    case 'x':
    case 'X': zt_g_quit = 1; break;
    case 'p':
    case 'P':
        c->core.paused = !c->core.paused;
        set_flash(c, c->core.paused ? "stdout PAUSED (log still writing)" : "resumed");
        break;
    case 'e':
    case 'E':
        c->proto.local_echo = !c->proto.local_echo;
        set_flash(c, "local echo %s", c->proto.local_echo ? "on" : "off");
        break;
    case 'h':
    case 'H':
        c->log.hex_mode = !c->log.hex_mode;
        if (c->log.hex_mode) {
            /* Entering hex mode: flush any pending text line, then
             * reset the hex accumulator so we start a fresh dump. */
            if (c->log.line_len) flush_line(c);
            c->log.hex_col     = 0;
            c->log.hex_row_len = 0;
            c->log.hex_offset  = 0;
        } else {
            /* Leaving hex mode: flush any partial hex row so it
             * appears in scrollback before we switch back to text. */
            hex_flush_row(c);
        }
        set_flash(c, "hex %s", c->log.hex_mode ? "on" : "off");
        break;
    case 't':
    case 'T':
        c->proto.show_ts = !c->proto.show_ts;
        c->tui.sb_redraw = true; /* repaint scrollback: show/hide timestamps */
        set_flash(c, "timestamps %s", c->proto.show_ts ? "on" : "off");
        break;
    case 'c':
    case 'C':
        c->log.line_len = 0;
        c->log.hex_col  = 0;
        apply_layout(c);
        c->tui.sb_redraw = false; /* clear means clear: don't repaint history */
        return;
    case 'b':
    case 'B':
        if (tcsendbreak(c->serial.fd, 0) == 0)
            set_flash(c, "break sent");
        else
            set_flash(c, "break failed: %s", strerror(errno));
        break;
    case 'w':
    case 'W':
        if (c->serial.is_socket) {
            set_flash(c, "DTR and RTS need a local serial port");
            break;
        }
        if (!read_lines(c)) {
            set_flash(c, "this port has no control lines: %s", strerror(errno));
            break;
        }
        c->tui.lines_mode = true;
        draw_input(c); /* the prompt still says "command" */
        draw_lines_dialog(c);
        return;
    case 'v':
        apply_layout(c); /* wipes the command menu */
        fullscreen_enter(c);
        return;
    case 'd':
        if (c->net.background) {
            session_viewer_drop(c, 'D');
            return;
        }
        set_flash(c, "start with --detach NAME to leave a session running");
        break;
    case 'z':
        if (!c->ext.script) {
            script_prompt(c);
            return;
        }
        script_stop(c, "stopped with Ctrl+A z");
        break;
    case 'V': send_window_size(c); break;
    case 'u': xfer_prompt(c, true); return;
    case 'U': xfer_prompt(c, false); return;
    case 'a': {
        unsigned char x = 0x01;
        direct_send(c, &x, 1);
        break;
    }
    case 'A': {
        if (c->proto.can) {
            set_flash(c, "not with --can");
            break;
        }
        /* Pause before close so the worker doesn't keep filling its
         * ring from the dup we're about to invalidate. autobaud_probe
         * unpauses on its own exit paths. */
        rx_thread_pause(c);
        if (c->serial.fd >= 0) {
            close(c->serial.fd);
            c->serial.fd = -1;
        }
        if (autobaud_probe(c) != 0 && c->serial.fd < 0) {
            /* The probe opened nothing and left us with no device. Don't
             * strand the session at fd == -1 — poll() ignores a negative
             * fd, so the POLLHUP/POLLERR-driven reconnect path would never
             * fire and RX would be silently dead while the HUD still shows
             * "connected" (ZT-005). Recover exactly like Ctrl+A r. */
            rx_thread_pause(c); /* autobaud unpaused on failure; re-pause for the swap */
            if (reconnect_attempt(c) == 0) {
                rx_thread_unpause(c);
                set_flash(c, "autobaud failed; reconnected to %s", c->serial.device);
            } else if (c->core.reconnect) {
                run_reconnect_loop(c); /* unpauses on its own success path */
            } else {
                rx_thread_unpause(c);
                set_flash(c, "autobaud failed; no device \xe2\x80\x94 Ctrl+A r to retry");
            }
        }
        break;
    }
    case 's':
    case 'S': {
        struct timespec t;
        now(&t);
        double el = ts_diff_sec(&t, &c->core.t_start);
        log_notice(c, "stats: RX=%llu TX=%llu lines=%llu uptime=%.1fs avg=%.0f B/s",
                   (unsigned long long)c->core.rx_bytes, (unsigned long long)c->core.tx_bytes,
                   (unsigned long long)c->core.rx_lines, el,
                   el > 0 ? (double)c->core.rx_bytes / el : 0.0);
        break;
    }
    case 'l':
    case 'L': {
        /* Toggle logging. When enabling, auto-name:
         *   zyterm-YYYYMMDD-NNN.txt   (NNN = next free index for today). */
        if (c->log.fd >= 0) {
            close(c->log.fd);
            c->log.fd = -1;
            set_flash(c, "logging stopped");
        } else {
            time_t    nw = time(NULL);
            struct tm tm;
            localtime_r(&nw, &tm);
            char name[64];
            int  fd = -1;
            /* O_EXCL picks the free name and creates it in one step. */
            for (int i = 1; i < 1000 && fd < 0; i++) {
                snprintf(name, sizeof name, "zyterm-%04d%02d%02d-%03d.txt", tm.tm_year + 1900,
                         tm.tm_mon + 1, tm.tm_mday, i);
                fd = open(name, O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC, 0644);
                if (fd < 0 && errno != EEXIST) break;
            }
            if (fd < 0) {
                if (errno == EEXIST)
                    set_flash(c, "log: ran out of names for today");
                else
                    set_flash(c, "log open failed: %s", strerror(errno));
                break;
            }
            snprintf(c->log.path_buf, sizeof c->log.path_buf, "%s", name);
            c->log.path       = c->log.path_buf;
            c->log.fd         = fd;
            c->log.bytes      = 0;
            c->log.line_start = true;
            set_flash(c, "logging \xe2\x86\x92 %s", name);
        }
        break;
    }
    case 'f': {
        c->serial.flow = (c->serial.flow + 1) % 3;
        const char *name =
            c->serial.flow == 0 ? "none" : (c->serial.flow == 1 ? "RTS/CTS" : "XON/XOFF");
        if (c->serial.fd >= 0 && apply_flow(c->serial.fd, c->serial.flow) == 0)
            set_flash(c, "flow control: %s", name);
        else
            set_flash(c, "flow control: %s (apply failed)", name);
        break;
    }
    case 'r':
    case 'R': {
        /* Manual reconnect: close then enter the full wait-and-retry loop
         * so the user sees the reconnecting spinner until the device is
         * back (or they quit). Single-shot would leave serial_fd == -1. */
        rx_thread_pause(c);
        if (c->serial.fd >= 0) {
            close(c->serial.fd);
            c->serial.fd = -1;
        }
        if (!c->serial.is_socket && reconnect_attempt(c) == 0) {
            rx_thread_unpause(c);
            set_flash(c, "reconnected to %s", c->serial.device);
        } else if (c->core.reconnect || c->serial.is_socket) {
            /* run_reconnect_loop unpauses on its own success path. */
            run_reconnect_loop(c);
        } else {
            rx_thread_unpause(c);
            set_flash(c, "reconnect failed: %s", strerror(errno));
        }
        break;
    }
    case 'm':
    case 'M': {
        /* Toggle DEC mouse tracking modes ?1000 (button events),
         * ?1002 (drag motion) and ?1006 (SGR extended coordinates).
         *
         *   ON  (default) \u2014 zyterm consumes click/drag/wheel events to
         *                   drive in-app selection (drag \u2192 highlight \u2192
         *                   clipboard via OSC 52 + native X11 owner),
         *                   wheel scroll, and scrollbar drag. Native
         *                   host-terminal text selection requires
         *                   holding Shift to bypass tracking.
         *   OFF           — host terminal owns the mouse: native shift-
         *                   free click+drag selection, but in-app
         *                   scrollbar and wheel scrolling are inert. */
        c->tui.mouse_tracking = !c->tui.mouse_tracking;
        (void)zt_write_cstr(STDOUT_FILENO, c->tui.mouse_tracking
                                               ? "\033[?1000h\033[?1002h\033[?1006h"
                                               : "\033[?1000l\033[?1002l\033[?1006l");
        set_flash(c, c->tui.mouse_tracking
                         ? "mouse capture ON · in-app scroll/wheel · Shift+drag to select"
                         : "mouse capture OFF · native select + scroll-while-dragging");
        break;
    }
    case 'n':
    case 'N': {
        /* Enter rename-log mode. Only meaningful when a log is active. */
        if (c->log.fd < 0 || !c->log.path) {
            set_flash(c, "no active log to rename (Ctrl+A l to start one)");
            break;
        }
        c->tui.rename_mode   = true;
        c->tui.rename_len    = 0;
        c->tui.rename_buf[0] = 0;
        apply_layout(c); /* wipes the command menu */
        draw_rename_bar(c);
        return;
    }
    case '/':
        c->tui.search_mode    = true;
        c->tui.search_len     = 0;
        c->tui.search_buf[0]  = 0;
        c->tui.search_hits    = 0;
        c->tui.search_current = 0;
        c->tui.search_line    = 0;
        c->tui.search_nav     = false;
        apply_layout(c); /* wipes the command menu */
        draw_search_bar(c);
        return;
    case 'k':
    case '?':
        c->tui.dialog_page = 0;
        draw_keybind_popup(c);
        return; /* stay in popup mode — don't apply_layout */
    case 'j':
    case 'J':
        c->log.format = (c->log.format + 1) % ZT_LOG__COUNT;
        set_flash(c, "log format: %s",
                  c->log.format == ZT_LOG_JSON  ? "json"
                  : c->log.format == ZT_LOG_RAW ? "raw"
                                                : "text");
        break;
    case 'i':
        if (!c->proto.can) {
            set_flash(c, "the list of CAN IDs needs --can");
            break;
        }
        c->tui.dialog_page = 0;
        draw_can_ids(c);
        return;
    case 'F': /* NOTE: lowercase 'f' is already flow-control above.
               * Uppercase F cycles framing mode. */
        if (c->proto.can) {
            set_flash(c, "not with --can");
            break;
        }
        c->proto.mode = (c->proto.mode + 1) % ZT_FRAME__COUNT;
        framing_reset(c);
        set_flash(c, "frame mode: %s", framing_name(c->proto.mode));
        break;
    case 'K': /* (K)heck-sum — 'C' was clear, 'K' for CRC cycle */
        c->proto.crc_mode = (c->proto.crc_mode + 1) % ZT_CRC__COUNT;
        set_flash(c, "crc mode: %s", crc_name(c->proto.crc_mode));
        break;
    case 'G':
        if (c->proto.passthrough)
            passthrough_exit(c);
        else
            passthrough_enter(c);
        break;
    case '+': /* '+' adds a bookmark (lowercase 'b' is break) */
        bookmark_add(c, c->tui.sb_offset, NULL);
        break;
    case '[':
        if (c->log.bookmark_count == 0) {
            set_flash(c, "no bookmarks (Ctrl+A + adds one)");
            break;
        }
        c->tui.bookmark_mode = true;
        c->tui.bookmark_num  = 0;
        c->tui.dialog_page   = 0;
        bookmark_list_draw(c);
        return;
    case 'Y':
        /* Yank to clipboard. Prefer the active mouse selection (so the
         * keyboard works as a backup when the user’s host terminal
         * silently swallowed our OSC 52 push at drag-release), then fall
         * back to the current line still being assembled in log_line.
         * Right-click on a selection does the same thing — think of
         * Ctrl+A Y as the keyboard equivalent. */
        if (c->tui.sel_active) {
            selection_copy(c);
        } else if (c->log.line_len > 0) {
            osc52_copy(c, (const char *)c->log.line, c->log.line_len);
        } else {
            set_flash(c, "nothing to copy (drag to select, or wait for a line)");
        }
        break;
    case '.':
        snippets_load(c);
        fuzzy_enter(c);
        draw_input(c); /* no longer "command" */
        fuzzy_draw(c);
        return;
    case 'D':
        c->log.mute_dbg = !c->log.mute_dbg;
        set_flash(c, "<dbg> %s", c->log.mute_dbg ? "muted" : "shown");
        break;
    case 'I':
        c->log.mute_inf = !c->log.mute_inf;
        set_flash(c, "<inf> %s", c->log.mute_inf ? "muted" : "shown");
        break;

    case 'o':
    case 'O':
        c->tui.settings_mode = true;
        c->tui.settings_page = 0;
        draw_settings_page(c);
        return; /* skip apply_layout — popup is on-screen */
    default: break;
    }
    /* redraw to clear popup */
    apply_layout(c);
}

/* ── Settings menu interactive handler ──────────────────────────────────── */
#define SETTINGS_PAGES 4

static void settings_exit(zt_ctx *c) {
    c->tui.settings_mode = false;
    c->tui.popup_active  = false;
    apply_layout(c);
}

static void settings_page_left(zt_ctx *c) {
    c->tui.settings_page = (c->tui.settings_page + SETTINGS_PAGES - 1) % SETTINGS_PAGES;
    draw_settings_page(c);
}

static void settings_page_right(zt_ctx *c) {
    c->tui.settings_page = (c->tui.settings_page + 1) % SETTINGS_PAGES;
    draw_settings_page(c);
}

/* Push the character format to the open port, so the menu changes the line and
 * not just the displayed settings. */
static void settings_apply_format(zt_ctx *c) {
    if (c->serial.fd < 0 || c->serial.is_socket) return;
    if (apply_char_format(c->serial.fd, c->serial.data_bits, c->serial.parity,
                          c->serial.stop_bits) != 0)
        set_flash(c, "device rejected %d%c%d: %s", c->serial.data_bits, c->serial.parity,
                  c->serial.stop_bits, strerror(errno));
}

/* Per-page key handlers. Return true if the key was consumed. */
static bool settings_handle_serial(zt_ctx *c, unsigned char k) {
    switch (k) {
    case 'b':
    case 'B': { /* cycle common baud rates */
        static const unsigned bauds[] = {
            9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 1000000, 2000000,
        };
        int cnt = (int)(sizeof bauds / sizeof bauds[0]);
        int cur = 0;
        for (int i = 0; i < cnt; i++)
            if (bauds[i] == c->serial.baud) {
                cur = i;
                break;
            }
        c->serial.baud = bauds[(cur + 1) % cnt];
        if (c->serial.fd >= 0) set_custom_baud(c->serial.fd, c->serial.baud);
        return true;
    }
    case 'c':
    case 'C':
        c->serial.data_bits = c->serial.data_bits == 8   ? 7
                              : c->serial.data_bits == 7 ? 6
                              : c->serial.data_bits == 6 ? 5
                                                         : 8;
        settings_apply_format(c);
        return true;
    case 'd':
    case 'D':
        c->serial.parity = c->serial.parity == 'n' ? 'e' : c->serial.parity == 'e' ? 'o' : 'n';
        settings_apply_format(c);
        return true;
    case 'e':
    case 'E':
        c->serial.stop_bits = c->serial.stop_bits == 1 ? 2 : 1;
        settings_apply_format(c);
        return true;
    case 'f':
    case 'F':
        c->serial.flow = (c->serial.flow + 1) % 3;
        if (c->serial.fd >= 0) apply_flow(c->serial.fd, c->serial.flow);
        return true;
    case 'g':
    case 'G':
        if (c->proto.can) return true;
        c->proto.mode = (c->proto.mode + 1) % ZT_FRAME__COUNT;
        framing_reset(c);
        return true;
    case 'h':
    case 'H': c->proto.crc_mode = (c->proto.crc_mode + 1) % ZT_CRC__COUNT; return true;
    default: return false;
    }
}

static bool settings_handle_screen(zt_ctx *c, unsigned char k) {
    switch (k) {
    case 'a':
    case 'A': c->proto.color_on = !c->proto.color_on; return true;
    case 'b':
    case 'B': c->proto.local_echo = !c->proto.local_echo; return true;
    case 'c':
    case 'C':
        c->log.hex_mode = !c->log.hex_mode;
        if (c->log.hex_mode) {
            if (c->log.line_len) flush_line(c);
            c->log.hex_col     = 0;
            c->log.hex_row_len = 0;
            c->log.hex_offset  = 0;
        } else {
            hex_flush_row(c);
        }
        return true;
    case 'd':
    case 'D':
        c->proto.show_ts = !c->proto.show_ts;
        c->tui.sb_redraw = true;
        return true;
    case 'e':
    case 'E': c->proto.sgr_passthrough = !c->proto.sgr_passthrough; return true;
    case 'f':
    case 'F':
        if (c->proto.passthrough)
            passthrough_exit(c);
        else
            passthrough_enter(c);
        return true;
    case 'g':
    case 'G': c->log.mute_dbg = !c->log.mute_dbg; return true;
    case 'h':
    case 'H': c->log.mute_inf = !c->log.mute_inf; return true;
    case 'i':
    case 'I':
        theme_set(c, (zt_theme)((c->tui.theme + 1) % ZT_THEME__COUNT));
        redraw_scrollback(c); /* show the new colours behind the menu */
        draw_hud(c);
        draw_input(c);
        return true;
    default: return false;
    }
}

static bool settings_handle_kbd(zt_ctx *c, unsigned char k) {
    switch (k) {
    case 'b':
    case 'B':
        c->tui.mouse_tracking = !c->tui.mouse_tracking;
        (void)zt_write_cstr(STDOUT_FILENO, c->tui.mouse_tracking
                                               ? "\033[?1000h\033[?1002h\033[?1006h"
                                               : "\033[?1000l\033[?1002l\033[?1006l");
        return true;
    case 'c':
    case 'C': c->log.watch_beep = !c->log.watch_beep; return true;
    case 'd':
    case 'D': c->proto.osc52_enabled = !c->proto.osc52_enabled; return true;
    /* 'E' retired: the OSC 8 hyperlinks toggle was inert (ZT-019, removed). */
    case 'f':
    case 'F': c->core.paused = !c->core.paused; return true;
    case 'g':
    case 'G': c->core.reconnect = !c->core.reconnect; return true;
    default: return false;
    }
}

static bool settings_handle_logging(zt_ctx *c, unsigned char k) {
    switch (k) {
    case 'c':
    case 'C': c->log.format = (c->log.format + 1) % ZT_LOG__COUNT; return true;
    case 'e':
    case 'E': c->proto.tx_ts = !c->proto.tx_ts; return true;
    default: return false;
    }
}

void handle_settings_key(zt_ctx *c, const unsigned char *buf, size_t n) {
    /* Esc or q → exit settings */
    if (n == 1 && (buf[0] == 0x1B || buf[0] == 'q' || buf[0] == 'Q')) {
        settings_exit(c);
        return;
    }

    /* Arrow keys: Left/Right = page nav, Up/Down = ignored */
    if (n >= 3 && buf[0] == 0x1B && buf[1] == '[') {
        if (buf[2] == 'D') {
            settings_page_left(c);
            return;
        }
        if (buf[2] == 'C') {
            settings_page_right(c);
            return;
        }
        return; /* ignore up/down */
    }

    /* Tab = next page, Shift-Tab (if detected) = prev page */
    if (n == 1 && buf[0] == '\t') {
        settings_page_right(c);
        return;
    }

    if (n == 1 && (buf[0] == 's' || buf[0] == 'S')) {
        settings_save(c);
        draw_hud(c); /* says how it went, above the menu */
        draw_settings_page(c);
        return;
    }

    /* Per-page key handling */
    if (n == 1) {
        unsigned char k        = buf[0];
        int           pg       = c->tui.settings_page % SETTINGS_PAGES;
        bool          consumed = false;
        switch (pg) {
        case 0: consumed = settings_handle_serial(c, k); break;
        case 1: consumed = settings_handle_screen(c, k); break;
        case 2: consumed = settings_handle_kbd(c, k); break;
        case 3: consumed = settings_handle_logging(c, k); break;
        }
        if (consumed) {
            draw_settings_page(c); /* redraw to reflect change */
            return;
        }
    }
    /* Unknown key — ignore (stay in settings) */
}

/* One decimal field of an SGR mouse report, plus the ';' after it. Clamped: the
 * digits come from the terminal and must not overflow an int. */
static int mouse_num(const unsigned char *buf, int n, int *pos) {
    int v = 0;
    while (*pos < n && buf[*pos] >= '0' && buf[*pos] <= '9') {
        if (v < 100000) v = v * 10 + (buf[*pos] - '0');
        (*pos)++;
    }
    if (*pos < n && buf[*pos] == ';') (*pos)++;
    return v;
}

void handle_escape_seq(zt_ctx *c, const unsigned char *buf, size_t n) {
    /* F1..F12 macro lookup takes precedence. If the chunk is the
     * F-key prefix followed by additional bytes (a fast typist or a
     * terminal that coalesces input across the kernel TTY buffer), we
     * fire the macro and recurse on the remainder rather than dropping
     * it on the floor — that was the source of "first keystroke after
     * an F-key disappears" bugs. */
    {
        size_t consumed = 0;
        int    fk       = fkey_index_consume(buf, n, &consumed);
        if (fk > 0) {
            const char *m = c->ext.macros[fk - 1];
            if (m && *m) macro_fire(c, fk);
            /* macro_fire is a no-op if the slot is empty; either way
             * we've handled the F-key portion. */
            if (consumed < n) {
                const unsigned char *rest  = buf + consumed;
                size_t               restn = n - consumed;
                if (restn > 1 && rest[0] == 0x1B)
                    handle_escape_seq(c, rest, restn);
                else
                    handle_stdin_chunk(c, rest, restn);
            }
            return;
        }
    }

    /* PgUp / PgDn — always intercept for scrollback */
    if (n >= 4 && buf[0] == 0x1B && buf[1] == '[' && buf[3] == '~') {
        int vis = zt_body_rows(c);
        if (buf[2] == '5') {
            scroll_up(c, vis);
            return;
        }
        if (buf[2] == '6') {
            scroll_down(c, vis);
            return;
        }
    }
    /* Shift+PgUp / Shift+PgDn: \033[5;2~ / \033[6;2~ */
    if (n >= 6 && buf[0] == 0x1B && buf[1] == '[' && buf[3] == ';' && buf[4] == '2' &&
        buf[5] == '~') {
        int vis = zt_body_rows(c);
        if (buf[2] == '5') {
            scroll_up(c, vis);
            return;
        }
        if (buf[2] == '6') {
            scroll_down(c, vis);
            return;
        }
    }

    /* SGR mouse: \033[<btn;x;yM  (press / drag)
     *            \033[<btn;x;ym  (release)
     * btn:  0..2  = left/middle/right press
     *       +4    = Shift held
     *       +32   = motion while button held (drag)
     *       64/65 = wheel up/down
     */
    if (n >= 6 && buf[1] == '[' && buf[2] == '<') {
        unsigned btn = 0;
        int      x = 0, y = 0;
        int      pos = 3;
        btn          = (unsigned)mouse_num(buf, (int)n, &pos);
        x            = mouse_num(buf, (int)n, &pos);
        y            = mouse_num(buf, (int)n, &pos);
        while (pos < (int)n && buf[pos] != 'M' && buf[pos] != 'm')
            pos++;
        if (pos >= (int)n) return;
        char kind = (char)buf[pos]; /* 'M' press/drag, 'm' release */

        /* wheel */
        if (btn == 64 || btn == 65) {
            if (btn == 64)
                scroll_up(c, 3);
            else
                scroll_down(c, 3);
            return;
        }

        /* scrollbar drag: left button on rightmost column starts, drag updates,
         * release ends. Motion events have the +32 bit set. */
        bool     is_motion = (btn & 32) != 0;
        unsigned base      = btn & ~32u;
        if (base == 0) { /* left button */
            int vis    = zt_body_rows(c);
            int maxoff = c->log.sb_count - vis;
            if (maxoff < 0) maxoff = 0;
            /* y is 1-based */
            int row_in_vis = y - zt_body_top(c);
            if (row_in_vis < 0) row_in_vis = 0;
            if (row_in_vis >= vis) row_in_vis = vis - 1;
            if (kind == 'M' && !is_motion) {
                /* press */
                if (x >= c->tui.cols && maxoff > 0) {
                    /* press on right-edge scrollbar \u2192 jump-scroll */
                    c->tui.sb_dragging = true;
                    int new_top        = row_in_vis * maxoff / (vis > 1 ? vis - 1 : 1);
                    int target         = maxoff - new_top;
                    if (target < 0) target = 0;
                    if (target > maxoff) target = maxoff;
                    int delta = target - c->tui.sb_offset;
                    if (delta > 0)
                        scroll_up(c, delta);
                    else if (delta < 0)
                        scroll_down(c, -delta);
                } else if (y >= zt_body_top(c) && y < c->tui.rows && x >= 1 &&
                           x < c->tui.cols) {
                    /* press inside the body region \u2192 start text selection.
                     * Anchor and end coincide; sel_active stays false until
                     * the user actually drags so a plain click clears any
                     * previous selection without showing a 1-cell highlight. */
                    selection_begin(c, y, x);
                }
                return;
            }
            if (kind == 'M' && is_motion) {
                if (c->tui.sb_dragging) {
                    if (maxoff > 0) {
                        int new_top = row_in_vis * maxoff / (vis > 1 ? vis - 1 : 1);
                        int target  = maxoff - new_top;
                        if (target < 0) target = 0;
                        if (target > maxoff) target = maxoff;
                        int delta = target - c->tui.sb_offset;
                        if (delta > 0)
                            scroll_up(c, delta);
                        else if (delta < 0)
                            scroll_down(c, -delta);
                    }
                    return;
                }
                if (c->tui.sel_dragging) {
                    /* extend selection. Clamp into body region so dragging
                     * off the top/bottom edge still gives a sane endpoint. */
                    int yy = y, xx = x;
                    if (yy < zt_body_top(c)) yy = zt_body_top(c);
                    if (yy >= c->tui.rows) yy = c->tui.rows - 1;
                    if (xx < 1) xx = 1;
                    if (xx >= c->tui.cols) xx = c->tui.cols - 1;
                    selection_extend(c, yy, xx);
                    return;
                }
            }
            if (kind == 'm') {
                if (c->tui.sb_dragging) {
                    c->tui.sb_dragging = false;
                    return;
                }
                if (c->tui.sel_dragging) {
                    selection_finish(c);
                    return;
                }
            }
        }
        if (base == 2) { /* right button */
            if (kind == 'M' && !is_motion && c->tui.sel_active) {
                /* right-click on existing selection \u2192 re-copy. Useful when
                 * the host terminal silently dropped the first OSC 52 push
                 * (e.g. clipboard write disabled in terminal settings) and
                 * the user wants to retry without re-dragging. */
                selection_copy(c);
                return;
            }
        }
        return; /* ignore other button events */
    }

    /* X10 mouse: \033[M + 3 raw bytes (wheel only) */
    if (n >= 6 && buf[1] == '[' && buf[2] == 'M') {
        if (buf[3] == 0x60) {
            scroll_up(c, 3);
            return;
        }
        if (buf[3] == 0x61) {
            scroll_down(c, 3);
            return;
        }
        return;
    }

    /* In scroll mode: arrows scroll line-by-line, other keys exit */
    if (c->tui.sb_offset > 0) {
        if (n >= 3 && buf[1] == '[') {
            if (buf[2] == 'A') {
                scroll_up(c, 1);
                return;
            }
            if (buf[2] == 'B') {
                scroll_down(c, 1);
                return;
            }
        }
        leave_scroll(c);
    }

    if (c->tui.sent_len == 0 && n >= 3 && buf[0] == 0x1B && buf[1] == '[') {
        switch (buf[2]) {
        case 'A':
            if (c->tui.hist_count) {
                if (c->tui.hist_view < c->tui.hist_count) c->tui.hist_view++;
                load_history_into_buf(c);
                draw_input(c);
            }
            return;
        case 'B':
            if (c->tui.hist_view > 0) {
                c->tui.hist_view--;
                if (c->tui.hist_view == 0) {
                    c->tui.input_len = 0;
                    c->tui.sent_len  = 0;
                    c->tui.cursor    = 0;
                } else
                    load_history_into_buf(c);
                draw_input(c);
            }
            return;
        case 'C':
            if (c->tui.cursor + c->tui.sent_len < c->tui.input_len) c->tui.cursor++;
            draw_input(c);
            return;
        case 'D':
            if (c->tui.cursor > 0) c->tui.cursor--;
            draw_input(c);
            return;
        case 'H':
            c->tui.cursor = 0;
            draw_input(c);
            return;
        case 'F':
            c->tui.cursor = c->tui.input_len - c->tui.sent_len;
            draw_input(c);
            return;
        default: break;
        }
    }
    flush_unsent(c);
    direct_send(c, buf, n);
    c->tui.input_len = 0;
    c->tui.sent_len  = 0;
    c->tui.cursor    = 0;
    draw_input(c);
}

void insert_char(zt_ctx *c, unsigned char k) {
    if (c->tui.input_len >= ZT_INPUT_CAP - 1) return;
    size_t abs = c->tui.sent_len + c->tui.cursor;
    if (abs < c->tui.input_len)
        memmove(&c->tui.input_buf[abs + 1], &c->tui.input_buf[abs], c->tui.input_len - abs);
    c->tui.input_buf[abs] = k;
    c->tui.input_len++;
    c->tui.cursor++;
}

void delete_before_cursor(zt_ctx *c) {
    if (c->tui.cursor > 0) {
        size_t abs = c->tui.sent_len + c->tui.cursor;
        memmove(&c->tui.input_buf[abs - 1], &c->tui.input_buf[abs], c->tui.input_len - abs);
        c->tui.input_len--;
        c->tui.cursor--;
    } else if (c->tui.sent_len > 0) {
        unsigned char bs = 0x7F;
        direct_send(c, &bs, 1);
        c->tui.sent_len--;
        if (c->tui.sent_len < c->tui.input_len) {
            memmove(&c->tui.input_buf[c->tui.sent_len], &c->tui.input_buf[c->tui.sent_len + 1],
                    c->tui.input_len - c->tui.sent_len - 1);
            c->tui.input_len--;
        }
    }
}

/* Length of the key at the start of @p buf: 1 for an ordinary byte, the whole
 * escape sequence for a function key, arrow or mouse report. Returns 0 when the
 * chunk ends inside a sequence, so the caller can wait for the rest. A lone ESC
 * is the Esc key. */
static size_t key_len(const unsigned char *buf, size_t n) {
    if (buf[0] != 0x1B || n == 1 || buf[1] == 0x1B) return 1;
    if (buf[1] == 'O') return n >= 3 ? 3 : 2; /* SS3: F1-F4, keypad */
    if (buf[1] != '[') return 2;              /* Alt+key */
    if (n == 2) return 2;                     /* Alt+[ */
    if (buf[2] == 'M') return n >= 6 ? 6 : 0; /* X10 mouse: three raw bytes */
    if (buf[2] == '[') return n >= 4 ? 4 : 3; /* Linux console F1-F5 */
    for (size_t i = 2; i < n; i++) {
        if (buf[i] >= 0x40 && buf[i] <= 0x7E) return i + 1; /* final byte */
        if (buf[i] < 0x20 || buf[i] > 0x3F) return i;       /* not a CSI after all */
    }
    return n < sizeof(((zt_ctx *)0)->tui.key_pend) ? 0 : n;
}

static void search_run(zt_ctx *c) {
    c->tui.search_mode                   = false;
    c->tui.search_buf[c->tui.search_len] = 0;
    c->tui.search_current                = 0;
    c->tui.search_line                   = 0;
    if (c->tui.search_len > 0) {
        if (search_scrollback(c, +1)) {
            c->tui.search_current = 1;
            set_flash(c, "match #1 for \"%s\"", c->tui.search_buf);
        } else
            set_flash(c, "no match for \"%s\"", c->tui.search_buf);
    }
    apply_layout(c); /* schedules the scrollback repaint */
}

static void rename_run(zt_ctx *c) {
    c->tui.rename_mode                   = false;
    c->tui.rename_buf[c->tui.rename_len] = 0;
    if (c->tui.rename_len > 0 && c->log.path) {
        const char *to = c->tui.rename_buf;
        /* Never replace an existing file: this is a one-key action on a name the
         * user just typed. */
        if (zt_rename_noreplace(c->log.path, to) == 0) {
            /* After the rename: path may point at path_buf itself. */
            snprintf(c->log.path_buf, sizeof c->log.path_buf, "%s", to);
            c->log.path = c->log.path_buf;
            set_flash(c, "log renamed \xe2\x86\x92 %s", c->log.path);
        } else
            set_flash(c, "rename failed: %s", strerror(errno));
    }
    apply_layout(c);
}

/* Bookmark list (Ctrl+A [): type a number, then Enter jumps, Ctrl+D deletes. */
static void bookmark_key(zt_ctx *c, unsigned char k) {
    int idx = c->tui.bookmark_num - 1;
    if (k >= '0' && k <= '9') {
        int v = c->tui.bookmark_num * 10 + (k - '0');
        if (v > c->log.bookmark_count) v = k - '0'; /* start over with this digit */
        c->tui.bookmark_num = v <= c->log.bookmark_count ? v : 0;
    } else if (k == 0x7F || k == 0x08) {
        c->tui.bookmark_num /= 10;
    } else if (k == 0x04) {
        bookmark_remove(c, idx); /* ignores an out-of-range index */
        c->tui.bookmark_num = 0;
    } else if (k == 0x1B || k == 'q' || k == '\r' || k == '\n') {
        c->tui.bookmark_mode = false;
        if (k == '\r' || k == '\n') (void)bookmark_goto(c, idx);
    }
    if (c->log.bookmark_count == 0) c->tui.bookmark_mode = false;
    c->tui.popup_active = false;
    apply_layout(c); /* erase the old dialog; it may have been taller */
    if (c->tui.bookmark_mode) bookmark_list_draw(c);
}

static bool is_mouse(const unsigned char *key, size_t n) {
    return n >= 6 && key[0] == 0x1B && key[1] == '[' && (key[2] == '<' || key[2] == 'M');
}

/* Handle exactly one key: one byte, or one escape sequence. */
static void handle_key(zt_ctx *c, const unsigned char *buf, size_t n) {
    unsigned char k = buf[0];

    /* Transient overlay (Ctrl+A k / ? keybind help) is dismissed by
     * ANY key except a page key, including Esc. The key is consumed so the user
     * doesn't accidentally also trigger its normal action. Without
     * this, popup_active stays true → the main loop skips repaints →
     * the popup is stuck on screen. */
    if (c->proto.can_view) {
        if (dialog_page_key(c, buf, n)) {
            draw_can_ids(c);
            return;
        }
        c->proto.can_view   = false;
        c->tui.popup_active = false;
        apply_layout(c);
        return;
    }
    if (c->tui.keybind_visible) {
        if (dialog_page_key(c, buf, n)) {
            draw_keybind_popup(c);
            return;
        }
        c->tui.keybind_visible = false;
        c->tui.popup_active    = false;
        apply_layout(c);
        return;
    }

    /* ── Settings menu keystrokes ──────────────────────────────────── */
    if (c->tui.settings_mode) {
        handle_settings_key(c, buf, n);
        return;
    }

    if (c->tui.lines_mode) {
        if (n == 1) handle_lines_key(c, k);
        return;
    }

    /* ── Fuzzy-finder keystrokes (Ctrl+A .) ────────────────────────────
     * ZT-008: Ctrl+A . entered fuzzy mode but no route forwarded keystrokes
     * to fuzzy_handle(), so typing/Enter/Esc did nothing and the overlay was
     * stuck. Route here; on commit/cancel repaint the base UI + input bar. */
    if (c->tui.fuzzy_mode) {
        if (n > 1) { /* arrows; the mouse and others are not part of the query */
            if (n == 3 && (buf[1] == '[' || buf[1] == 'O') && (buf[2] == 'A' || buf[2] == 'B'))
                fuzzy_move(c, buf[2] == 'A' ? -1 : 1);
            fuzzy_draw(c);
            return;
        }
        fuzzy_handle(c, k);
        if (c->tui.fuzzy_mode) {
            fuzzy_draw(c);
        } else {
            c->tui.popup_active = false;
            apply_layout(c);
            c->tui.ui_dirty = true;
        }
        return;
    }

    if (c->tui.bookmark_mode) {
        if (dialog_page_key(c, buf, n))
            bookmark_list_draw(c);
        else if (n == 1)
            bookmark_key(c, k);
        return;
    }

    if (c->xfer.ask) {
        xfer_key(c, buf, n);
        return;
    }

    /* Rename-log and search prompts: a one-line editor on the input bar. */
    if (c->tui.rename_mode) {
        if (n > 1) return;
        if (k == 0x1B) { /* Esc — cancel */
            c->tui.rename_mode = false;
            c->tui.rename_len  = 0;
            apply_layout(c);
            return;
        }
        if (k == '\r' || k == '\n') {
            rename_run(c);
            return;
        }
        if (k == 0x7F || k == 0x08) {
            if (c->tui.rename_len) c->tui.rename_buf[--c->tui.rename_len] = 0;
        } else if (k >= 0x20 && k < 0x7F && c->tui.rename_len + 1 < PATH_MAX_LEN)
            c->tui.rename_buf[c->tui.rename_len++] = (char)k;
        draw_rename_bar(c);
        return;
    }
    if (c->tui.search_mode) {
        if (n > 1) return;
        if (k == 0x1B) { /* Esc — cancel */
            c->tui.search_mode = false;
            c->tui.search_len  = 0;
            apply_layout(c);
            return;
        }
        if (k == '\r' || k == '\n') {
            search_run(c);
            return;
        }
        if (k == 0x7F || k == 0x08) {
            if (c->tui.search_len) c->tui.search_buf[--c->tui.search_len] = 0;
        } else if (k >= 0x20 && k < 0x7F && c->tui.search_len + 1 < ZT_SEARCH_CAP)
            c->tui.search_buf[c->tui.search_len++] = (char)k;
        draw_search_bar(c);
        return;
    }

    /* KGDB passthrough: keys go to the device as typed, "~." at the start of a
     * line ends it (ZT-069). Ctrl+A and the mouse stay with zyterm, so the menu
     * and scrolling still work. */
    if (c->proto.passthrough && !c->tui.command_mode && k != 0x01 && !is_mouse(buf, n)) {
        leave_scroll(c);
        (void)passthrough_handle(c, buf, n);
        return;
    }

    if (n > 1) {
        handle_escape_seq(c, buf, n);
        return;
    }
    if (c->tui.command_mode) {
        handle_cmd_key(c, k);
        return;
    }

    /* In scroll mode with an active search query, n/N cycle hits. */
    if ((c->tui.sb_offset > 0 || c->tui.search_nav) && c->tui.search_len > 0 &&
        (k == 'n' || k == 'N')) {
        int dir = (k == 'n') ? +1 : -1;
        if (search_scrollback(c, dir)) {
            redraw_scrollback(c);
            c->tui.search_current += dir;
            if (c->tui.search_current < 1) c->tui.search_current = 1;
            set_flash(c, "match #%d for \"%s\"", c->tui.search_current, c->tui.search_buf);
        } else {
            set_flash(c, "no more matches");
        }
        c->tui.ui_dirty = true;
        return;
    }

    /* exit scroll mode on any typing */
    leave_scroll(c);

    if (k == 0x01) {
        c->tui.command_mode = true;
        /* During the disconnect popup the only meaningful next-keys
         * are q/x and r — skip drawing the full command help over
         * the reconnect dialog. handle_cmd_key still gates the
         * action set behind c->tui.disconnected. */
        draw_input(c); /* the prompt says "command" */
        if (!c->tui.disconnected) draw_cmd_popup(c);
        return;
    }
    if (k == 0x1B) {
        c->tui.input_len = 0;
        c->tui.sent_len  = 0;
        c->tui.cursor    = 0;
        draw_input(c);
        return;
    }
    if (k == '\r' || k == '\n') {
        history_add(c, c->tui.input_buf, c->tui.input_len);
        c->tui.hist_view = 0;
        flush_unsent(c);
        unsigned char nl = '\r';
        trickle_send(c, &nl, 1);
        c->tui.input_len = 0;
        c->tui.sent_len  = 0;
        c->tui.cursor    = 0;
        draw_input(c);
        return;
    }
    if (k == '\t') {
        size_t unsent = c->tui.input_len - c->tui.sent_len;
        flush_unsent(c);
        unsigned char tab = '\t';
        direct_send(c, &tab, 1);
        /* capture echo: skip N chars (echo of what we just flushed),
         * then append completion suffix to buffer */
        c->proto.tab_echo = true;
        c->proto.tab_skip = unsent;
        draw_input(c);
        return;
    }
    if (k == 0x7F || k == 0x08) {
        delete_before_cursor(c);
        draw_input(c);
        return;
    }
    if (k == 0x15) {
        if (c->tui.sent_len == 0) {
            c->tui.input_len = 0;
            c->tui.cursor    = 0;
        } else {
            for (size_t j = 0; j < c->tui.sent_len; j++) {
                unsigned char bs = 0x7F;
                direct_send(c, &bs, 1);
            }
            c->tui.input_len = 0;
            c->tui.sent_len  = 0;
            c->tui.cursor    = 0;
        }
        draw_input(c);
        return;
    }
    if (k == 0x17) {
        while (c->tui.cursor > 0 &&
               isspace(c->tui.input_buf[c->tui.sent_len + c->tui.cursor - 1]))
            delete_before_cursor(c);
        while (c->tui.cursor > 0 &&
               !isspace(c->tui.input_buf[c->tui.sent_len + c->tui.cursor - 1]))
            delete_before_cursor(c);
        draw_input(c);
        return;
    }
    if (k == 0x0C) {
        apply_layout(c);
        return;
    }
    if (k == 0x03) {
        unsigned char etx = 0x03;
        direct_send(c, &etx, 1);
        c->tui.input_len = 0;
        c->tui.sent_len  = 0;
        c->tui.cursor    = 0;
        draw_input(c);
        return;
    }

    insert_char(c, k);
    if (c->proto.local_echo) {
        direct_send(c, &k, 1);
        c->tui.sent_len = c->tui.input_len;
        c->tui.cursor   = 0;
    }
    draw_input(c);
}

/* ── paste ──────────────────────────────────────────────────────────────── */
#define PASTE_MAX ((size_t)16 << 20)

static const unsigned char kPasteOn[]  = "\033[200~";
static const unsigned char kPasteOff[] = "\033[201~";
#define MARK 6 /* length of both */

static void paste_drop(zt_ctx *c) {
    free(c->tui.paste);
    c->tui.paste     = NULL;
    c->tui.paste_len = c->tui.paste_cap = 0;
    c->tui.pasting = c->tui.paste_big = false;
}

/* Into the input line, to look at and change before Enter. */
static void paste_insert(zt_ctx *c, const unsigned char *p, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (p[i] == '\t' || (p[i] >= 0x20 && p[i] != 0x7F)) {
            insert_char(c, p[i]);
            if (c->proto.local_echo) {
                direct_send(c, &p[i], 1);
                c->tui.sent_len = c->tui.input_len;
                c->tui.cursor   = 0;
            }
        }
    draw_input(c);
}

/* Several lines: what is in the input line goes first, and a last line without an
 * end stays there. */
static void paste_send(zt_ctx *c, const unsigned char *p, size_t n) {
    size_t whole = n;
    while (p[whole - 1] != '\n' && p[whole - 1] != '\r')
        whole--;
    size_t         typed = c->tui.input_len - c->tui.sent_len;
    unsigned char *all   = malloc(typed + whole);
    if (!all) {
        set_flash(c, "paste dropped: out of memory");
        return;
    }
    memcpy(all, c->tui.input_buf + c->tui.sent_len, typed);
    memcpy(all + typed, p, whole);
    c->tui.input_len = c->tui.sent_len = c->tui.cursor = 0;
    int rc                                             = xfer_send_text(c, all, typed + whole);
    free(all);
    if (rc == 0) {
        paste_insert(c, p + whole, n - whole);
        set_flash(c, "pasted %u lines", c->xfer.lines);
    } else
        set_flash(c, "paste: %s", c->xfer.err);
}

static void paste_done(zt_ctx *c, const unsigned char *p, size_t n) {
    size_t first = 0; /* length of the first line */
    while (first < n && p[first] != '\n' && p[first] != '\r')
        first++;
    size_t more = first;
    while (more < n && (p[more] == '\n' || p[more] == '\r'))
        more++;

    if (c->xfer.ask == 1 || c->tui.rename_mode || c->tui.search_mode || c->tui.fuzzy_mode) {
        for (size_t i = 0; i < first; i++)
            if (p[i] >= 0x20) handle_key(c, &p[i], 1);
    } else if (c->tui.command_mode || c->tui.settings_mode || c->tui.lines_mode ||
               c->tui.keybind_visible || c->proto.can_view || c->tui.bookmark_mode ||
               c->xfer.ask)
        set_flash(c, "close the menu first, then paste");
    else if (c->proto.passthrough)
        direct_send(c, p, n);
    else if (more == n && first < ZT_INPUT_CAP - 1 - c->tui.input_len) {
        leave_scroll(c);
        paste_insert(c, p, first);
    } else if (c->serial.fd < 0)
        set_flash(c, "paste dropped: not connected");
    else if (c->proto.can) { /* each line is a frame, and can_tx() decides */
        for (size_t i = 0; i < n; i++)
            if (p[i] != '\n' || i == 0 || p[i - 1] != '\r') handle_key(c, &p[i], 1);
    } else if (more == n) /* one line, longer than the input line */
        set_flash(c, "paste dropped: the line is too long");
    else {
        leave_scroll(c);
        paste_send(c, p, n);
    }
}

/* Collect a paste. Returns how many bytes of @p buf belong to it. */
static size_t paste_take(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (n == 1 && buf[0] == 0x03) { /* a terminal that never ends it */
        paste_drop(c);
        set_flash(c, "paste dropped");
        return 1;
    }
    size_t had = c->tui.paste_len;
    if (had + n > PASTE_MAX) { /* only go on looking for the end */
        c->tui.paste_big = true;
        size_t keep      = had < MARK ? had : MARK;
        if (keep) memmove(c->tui.paste, c->tui.paste + had - keep, keep);
        c->tui.paste_len = had = keep;
    }
    if (had + n > c->tui.paste_cap) {
        size_t         cap = (had + n) * 2;
        unsigned char *p   = realloc(c->tui.paste, cap);
        if (!p) {
            paste_drop(c);
            set_flash(c, "paste dropped: out of memory");
            return n;
        }
        c->tui.paste     = p;
        c->tui.paste_cap = cap;
    }
    memcpy(c->tui.paste + had, buf, n);
    c->tui.paste_len          = had + n;
    size_t               from = had < MARK ? 0 : had - MARK;
    const unsigned char *end =
        memmem(c->tui.paste + from, c->tui.paste_len - from, kPasteOff, MARK);
    if (!end) return n;

    /* Off the ctx first: sending it takes keys, and those could hold a new one. */
    unsigned char *p    = c->tui.paste;
    size_t         len  = (size_t)(end - p);
    size_t         used = len + MARK - had;
    bool           big  = c->tui.paste_big;
    c->tui.paste        = NULL;
    paste_drop(c);
    if (big)
        set_flash(c, "paste dropped: too big, send a file with ctrl+a u");
    else if (len)
        paste_done(c, p, len);
    free(p);
    c->tui.ui_dirty = true;
    return used;
}

static void take_key(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (n == MARK && !memcmp(buf, kPasteOn, MARK)) {
        paste_drop(c); /* the start of one that never ended */
        c->tui.pasting = true;
    } else if (n != MARK || memcmp(buf, kPasteOff, MARK) != 0)
        handle_key(c, buf, n);
}

void handle_stdin_chunk(zt_ctx *c, const unsigned char *buf, size_t n) {
    c->proto.tab_echo = false; /* stop echo capture on any user input */

    /* One read() can hold several keys — fast typing, key repeat, a mouse drag —
     * and can end in the middle of a sequence. Split it into keys and keep an
     * unfinished tail for the next call; acting on only the first sequence of a
     * chunk lost the rest (ZT-070). */
    while (n > 0) {
        if (c->tui.full) { /* the key before this one switched it on */
            fullscreen_keys(c, buf, n);
            return;
        }
        if (c->tui.pasting) {
            size_t used = paste_take(c, buf, n);
            buf += used;
            n -= used;
            continue;
        }
        size_t pend = c->tui.key_pend_len;
        if (pend > 0) {
            size_t         room = sizeof c->tui.key_pend - pend;
            size_t         add  = n < room ? n : room;
            unsigned char *kp   = c->tui.key_pend;
            memcpy(kp + pend, buf, add);
            size_t len = key_len(kp, pend + add);
            if (len == 0) {
                c->tui.key_pend_len = pend + add;
                return;
            }
            c->tui.key_pend_len = 0;
            /* A tail that turns out not to be a sequence can end before the new
             * bytes start; those then get parsed on their own. */
            size_t used = len > pend ? len - pend : 0;
            take_key(c, kp, len);
            buf += used;
            n -= used;
            continue;
        }
        size_t len = key_len(buf, n);
        if (len == 0) {
            memcpy(c->tui.key_pend, buf, n);
            c->tui.key_pend_len = n;
            return;
        }
        take_key(c, buf, len);
        buf += len;
        n -= len;
    }
}
