/**
 * @file main.c
 * @brief CLI parsing + zyterm_main + main entry
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zt_internal.h"
#include "zyterm.h"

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

/* ------------------------------ CLI -------------------------------------- */

/* Modern, color-aware help layout. Auto-disables ANSI when stderr is not a
 * TTY (piping to less/grep/file) or when NO_COLOR is set. Help goes to
 * stderr by historical convention so `zyterm 2>/dev/null` still behaves. */

/* Visible-width column where descriptions start. */
#define HELP_DESC_COL 34

/* Print one option row with deterministic alignment in plain mode. ANSI
 * sequences in @flag / @val are visually zero-width so we measure with
 * @flag_visible_len passed in (caller knows the plain text). */
static void help_row(FILE *fp, bool tty, const char *short_opt, const char *long_opt,
                     const char *val_plain, const char *desc) {
    /* ANSI palette (mirrors usage()). */
    const char *RST  = tty ? "\033[0m" : "";
    const char *FLAG = tty ? "\033[1;32m" : "";
    const char *VAL  = tty ? "\033[33m" : "";
    const char *MUT  = tty ? "\033[2;37m" : "";

    /* Build the visible-width prefix:
     *   "  " + (short_opt ? "-X, " : "    ") + long_opt + " " + val
     */
    int vis = 2 + 4 + (int)strlen(long_opt);
    if (val_plain && *val_plain) vis += 1 + (int)strlen(val_plain);

    fputs("  ", fp);
    if (short_opt)
        fprintf(fp, "%s%s%s, ", FLAG, short_opt, RST);
    else
        fputs("    ", fp);
    fprintf(fp, "%s%s%s", FLAG, long_opt, RST);
    if (val_plain && *val_plain) fprintf(fp, " %s%s%s", VAL, val_plain, RST);

    int pad = HELP_DESC_COL - vis;
    if (pad < 1) pad = 1;
    for (int i = 0; i < pad; i++)
        fputc(' ', fp);

    fprintf(fp, "%s%s%s\n", MUT, desc, RST);
}

/* Continuation line under a row — indented to the description column. */
static void help_cont(FILE *fp, bool tty, const char *desc) {
    const char *RST = tty ? "\033[0m" : "";
    const char *MUT = tty ? "\033[2;37m" : "";
    for (int i = 0; i < HELP_DESC_COL; i++)
        fputc(' ', fp);
    fprintf(fp, "%s%s%s\n", MUT, desc, RST);
}

static void usage(const char *a0) {
    const char *nc  = getenv("NO_COLOR");
    bool        tty = isatty(STDERR_FILENO) && !(nc && *nc);
    const char *T   = getenv("TERM");
    if (T && !strcmp(T, "dumb")) tty = false;

    const char *RST  = tty ? "\033[0m" : "";
    const char *DIM  = tty ? "\033[2m" : "";
    const char *B    = tty ? "\033[1m" : "";
    const char *HEAD = tty ? "\033[1;36m" : "";
    const char *VAL  = tty ? "\033[33m" : "";
    const char *URL  = tty ? "\033[35m" : "";
    const char *MUT  = tty ? "\033[2;37m" : "";
    const char *ACC  = tty ? "\033[1;35m" : "";
    const char *FLAG = tty ? "\033[1;32m" : "";

    FILE       *fp   = stderr;

    /* Banner */
    fprintf(fp,
            "\n  %s▍%s %szyterm%s %s%s%s  %s· high-performance serial terminal%s\n"
            "  %s▍%s %swww.iskandarputra.com%s · %sMIT%s\n\n",
            ACC, RST, B, RST, DIM, ZT_VERSION, RST, MUT, RST, ACC, RST, URL, RST, DIM, RST);

    /* Usage */
    fprintf(fp, "%sUSAGE%s\n", HEAD, RST);
    fprintf(fp, "  %s%s%s [%sOPTIONS%s]            %schoose a port from a list%s\n", B, a0, RST,
            FLAG, RST, MUT, RST);
    fprintf(fp, "  %s%s%s [%sOPTIONS%s] %s<DEVICE>%s\n", B, a0, RST, FLAG, RST, VAL, RST);
    fprintf(fp, "  %s%s%s --replay %s<LOGFILE>%s\n\n", B, a0, RST, VAL, RST);

    /* Device */
    fprintf(fp, "%sDEVICE%s\n", HEAD, RST);
    fprintf(fp, "  %s/dev/ttyUSB0%s         %sserial node (or any character device)%s\n", VAL,
            RST, MUT, RST);
    fprintf(fp, "  %stcp://%s%shost:port%s       %sraw TCP (e.g. ser2net in raw mode)%s\n", URL,
            RST, VAL, RST, MUT, RST);
    fprintf(fp, "  %stelnet://%s%shost:port%s    %sTCP + Telnet IAC escaping%s\n", URL, RST,
            VAL, RST, MUT, RST);
    fprintf(fp, "  %srfc2217://%s%shost:port%s   %sNYI — use ser2net raw + tcp://%s\n\n", URL,
            RST, VAL, RST, MUT, RST);

    /* Connection */
    fprintf(fp, "%sCONNECTION%s\n", HEAD, RST);
    help_row(fp, tty, "-b", "--baud", "<rate>",
             "baud rate (default 115200; arbitrary via termios2)");
    help_row(fp, tty, NULL, "--data", "<5|6|7|8>", "data bits (default 8)");
    help_row(fp, tty, NULL, "--parity", "<n|e|o>", "parity: none | even | odd (default n)");
    help_row(fp, tty, NULL, "--stop", "<1|2>", "stop bits (default 1)");
    help_row(fp, tty, NULL, "--flow", "<n|r|x>", "none | rts/cts | xon/xoff (default n)");
    help_row(fp, tty, NULL, "--dtr", "<on|off>", "set DTR after opening the port");
    help_row(fp, tty, NULL, "--rts", "<on|off>",
             "set RTS after opening (Ctrl+A w changes both)");
    help_row(fp, tty, NULL, "--rs485[=<opts>]", "", "RS-485 mode, if the driver supports it");
    help_cont(fp, tty, "opts: rts-on-send (default), rts-after-send,");
    help_cont(fp, tty, "rx-during-tx, delay-before=<ms>, delay-after=<ms>");
    help_row(fp, tty, NULL, "--reconnect", "", "auto-reopen on hang-up (default ON)");
    help_row(fp, tty, NULL, "--no-reconnect", "", "exit on serial hang-up");
    help_row(fp, tty, NULL, "--list", "", "print the serial ports of this computer and exit");
    help_row(fp, tty, NULL, "--no-lock", "", "open a port another program has locked");
    help_row(fp, tty, NULL, "--port-glob", "<pat>", "re-resolve device on each reconnect");
    help_cont(fp, tty, "e.g. \"/dev/ttyUSB*\"; <DEVICE> becomes optional");
    help_row(fp, tty, NULL, "--match-vid-pid", "<V:P>",
             "filter discovered ports by USB id (hex)");
    help_cont(fp, tty, "e.g. 0403:6001 (FT232R), 1a86:7523 (CH340)");
    fputc('\n', fp);

    /* Logging */
    fprintf(fp, "%sLOGGING & CAPTURE%s\n", HEAD, RST);
    help_row(fp, tty, "-l", "--log", "<file>", "append log with ms timestamps");
    help_cont(fp, tty, "Ctrl+A l toggles auto-named zyterm-YYYYMMDD-NNN.txt");
    help_row(fp, tty, NULL, "--log-max-kb", "<N>", "rotate to <file>.1 when it exceeds N KB");
    help_row(fp, tty, NULL, "--log-format", "<format>",
             "text (default), json, raw, or candump with --can");
    help_row(fp, tty, NULL, "--tx-ts", "", "also log TX with \"-> \" prefix");
    help_row(fp, tty, NULL, "--mute-dbg", "", "hide <dbg> lines on screen (log keeps them)");
    help_row(fp, tty, NULL, "--mute-inf", "", "hide <inf> lines on screen (log keeps them)");
    help_row(fp, tty, NULL, "--dump", "<sec>", "headless capture for N seconds (0 = forever)");
    help_row(fp, tty, NULL, "--replay", "<file>", "replay a capture through the UI");
    help_row(fp, tty, NULL, "--replay-speed", "<x>", "speed multiplier (default 1.0, 0 = max)");
    help_row(fp, tty, NULL, "--pcapng", "<file>", "record both directions for Wireshark");
    help_row(fp, tty, NULL, "--rec", "<file>", "record session as asciinema cast v2");
    help_cont(fp, tty, "play back with: asciinema play <file>");
    fputc('\n', fp);

    /* File transfer */
    fprintf(fp, "%sFILE TRANSFER%s\n", HEAD, RST);
    help_row(fp, tty, NULL, "--send", "<file>", "send one file, then exit (status 0 or 1)");
    help_row(fp, tty, NULL, "--receive", "<path>", "receive into a directory, then exit");
    help_cont(fp, tty, "for xmodem: the name of the new file");
    help_row(fp, tty, NULL, "--protocol", "<name>",
             "ymodem (default), xmodem, zmodem, or text: line by line");
    help_row(fp, tty, NULL, "--pace", "<line[,char]>",
             "pause after each line (20ms) and character, for text and pastes");
    help_cont(fp, tty, "zmodem needs lrzsz. Keys: Ctrl+A u send, Ctrl+A U receive");
    fputc('\n', fp);

    /* Framing & CRC */
    fprintf(fp, "%sFRAMING & CRC%s\n", HEAD, RST);
    help_row(fp, tty, NULL, "--frame", "<mode>", "incoming frame decoder (default raw)");
    help_cont(fp, tty, "mode: raw | cobs | slip | hdlc | lenpfx");
    help_cont(fp, tty, "lenpfx = 16-bit little-endian length prefix");
    help_row(fp, tty, NULL, "--crc", "<mode>", "trailing CRC stripped + verified per frame");
    help_cont(fp, tty, "mode: none | ccitt (16) | ibm (16) | crc32");
    help_row(fp, tty, NULL, "--itm[=<port>]", "",
             "show the text a Cortex-M chip prints on SWO (port 0)");
    help_row(fp, tty, NULL, "--can", "<rate>[,<opts>]",
             "CAN through an slcan adapter, listening only");
    help_cont(fp, tty, "rate: 10k to 1M. Ctrl+A i lists the IDs");
    help_cont(fp, tty, "opts: tx (may send), canable, fd=2M, fd=5M");
    fputc('\n', fp);

    /* Advanced I/O */
    fprintf(fp, "%sADVANCED I/O%s\n", HEAD, RST);
    help_row(fp, tty, NULL, "--threaded", "", "drain serial on a worker thread → SPSC ring");
    help_cont(fp, tty, "reduces UART-latency jitter at >= 1 Mbaud");
    help_row(fp, tty, NULL, "--autobaud", "", "probe common rates after open, pick best");
    help_cont(fp, tty, "ignores -b; can be re-run interactively via Ctrl+A A");
    fputc('\n', fp);

    /* HTTP / streaming */
    fprintf(fp, "%sHTTP & STREAMING%s\n", HEAD, RST);
    help_row(fp, tty, NULL, "--http", "<port>", "start HTTP server (built-in HTML at /)");
    help_cont(fp, tty, "GET /stream = SSE, GET /ws = WebSocket,");
    help_cont(fp, tty, "GET /api/state, POST /api/send, GET /metrics");
    help_row(fp, tty, NULL, "--webroot", "<dir>", "serve static files from <dir> (.. blocked)");
    help_row(fp, tty, NULL, "--http-cors", "", "CORS headers for GET/OPTIONS (read-only)");
    help_row(fp, tty, NULL, "--http-token", "<tok>",
             "require Bearer <tok> on POST /tx, /api/send");
    help_row(fp, tty, NULL, "--metrics", "<path>", "AF_UNIX socket emitting Prometheus text");
    fputc('\n', fp);

    /* Sessions / integration */
    fprintf(fp, "%sSESSIONS & INTEGRATION%s\n", HEAD, RST);
    help_row(fp, tty, NULL, "--detach", "<name>",
             "run in the background and open it here; it survives this window");
    help_row(fp, tty, NULL, "--headless", NULL, "with --detach: start without opening it");
    help_row(fp, tty, NULL, "--attach", "<name>",
             "open a running session in this window (Ctrl+A d leaves it)");
    help_row(fp, tty, NULL, "--take", NULL, "with --attach: take it from another window");
    help_row(fp, tty, NULL, "--sessions", NULL, "list running sessions");
    help_row(fp, tty, NULL, "--filter", "<cmd>",
             "pipe RX through `sh -c <cmd>` before display");
    help_cont(fp, tty, "e.g. --filter 'grep -v noise'");
    help_row(fp, tty, NULL, "--diff", "<a> <b>", "diff two capture files and exit");
    help_row(fp, tty, NULL, "--script", "<file>", "run a script (Ctrl+A z)");
    help_cont(fp, tty, "with --dump: exit with the script's status");
    help_row(fp, tty, NULL, "--script-check", "<file>", "check a script for mistakes and exit");
    fputc('\n', fp);

    /* Clipboard */
    fprintf(fp, "%sCLIPBOARD%s\n", HEAD, RST);
    help_row(fp, tty, NULL, "--osc52", "", "push selection to system clipboard (default ON)");
    help_row(fp, tty, NULL, "--no-osc52", "",
             "disable OSC 52 (if your terminal misrenders it)");
    fputc('\n', fp);

    /* Display & input */
    fprintf(fp, "%sDISPLAY & INPUT%s\n", HEAD, RST);
    help_row(fp, tty, "-x", "--hex", "", "render RX as hex dump");
    help_row(fp, tty, "-e", "--echo", "", "start with local echo on");
    help_row(fp, tty, NULL, "--fullscreen", NULL,
             "let the device draw the whole screen (Ctrl+A v)");
    help_row(fp, tty, NULL, "--theme", "<name>", "dark (default), light or mono");
    help_row(fp, tty, NULL, "--no-color", "", "disable RX log-level colouring");
    help_row(fp, tty, NULL, "--no-sgr", "",
             "neutralize ALL device escapes (default: filter to SGR colour only)");
    help_row(fp, tty, NULL, "--ts", "", "start with timestamp display on");
    help_row(fp, tty, NULL, "--watch", "<pattern>",
             "highlight matching lines (repeatable, up to 8)");
    help_row(fp, tty, NULL, "--watch-beep", "", "BEL on watch match");
    help_row(fp, tty, NULL, "--macro", "F<n>=<str>",
             "bind macro to F1..F12 (\\r \\n \\t \\xNN; repeatable)");
    help_row(fp, tty, NULL, "--map-out", "<mode>", "rewrite outgoing line endings");
    help_row(fp, tty, NULL, "--map-in", "<mode>", "rewrite incoming line endings");
    help_cont(fp, tty, "mode: none | cr | lf | crlf | cr-crlf | lf-crlf");
    fputc('\n', fp);

    /* Profiles */
    fprintf(fp, "%sPROFILES%s\n", HEAD, RST);
    help_row(fp, tty, NULL, "--profile", "<name>",
             "load ~/.config/zyterm/<name>.conf at startup");
    help_cont(fp, tty, "reloads when the file is edited");
    help_row(fp, tty, NULL, "--profile-save", "<name>",
             "snapshot current settings to that profile and exit");
    help_row(fp, tty, NULL, "--no-config", "",
             "ignore config.conf and the settings saved for this port");
    help_cont(fp, tty, "save them with Ctrl+A o, then s");
    help_row(fp, tty, NULL, "--history", "",
             "keep what you send, in a private file per adapter");
    help_row(fp, tty, NULL, "--no-history", "", "don't (default)");
    fputc('\n', fp);

    /* Event hooks */
    fprintf(fp, "%sEVENT HOOKS%s\n", HEAD, RST);
    help_row(fp, tty, NULL, "--on-match", "/RE/=CMD",
             "shell CMD when an RX line matches POSIX ERE");
    help_cont(fp, tty, "use 'send:BYTES' to inject TX (\\r \\n \\xNN escapes)");
    help_row(fp, tty, NULL, "--on-connect", "<cmd>",
             "fire after device opens (also on reconnect)");
    help_row(fp, tty, NULL, "--on-disconnect", "<cmd>", "fire when device closes / hangs up");
    help_cont(fp, tty, "env: ZYTERM_PORT, ZYTERM_BAUD, ZYTERM_LINE, ZYTERM_PATTERN,");
    help_cont(fp, tty, "ZYTERM_MATCH, ZYTERM_1 to ZYTERM_9 (the groups)");
    help_row(fp, tty, NULL, "--extract", "'/RE/=FILE,name,..'",
             "add a CSV row (or .jsonl) for each line that matches");
    fputc('\n', fp);

    /* Misc */
    fprintf(fp, "%sHELP%s\n", HEAD, RST);
    help_row(fp, tty, "-h", "--help", "", "show this help");
    help_row(fp, tty, "-V", "--version", "", "print version and exit");
    fputc('\n', fp);

    /* Interactive */
    fprintf(fp, "%sINTERACTIVE%s\n", HEAD, RST);
    fprintf(
        fp,
        "  %sCtrl+A%s        command menu  %s(press ? for full list \xc2\xb7 q/x quit \xc2\xb7 "
        "p pause \xc2\xb7 l log \xc2\xb7 / search \xc2\xb7 o settings \xc2\xb7 r "
        "reconnect)%s\n",
        B, RST, MUT, RST);
    fprintf(fp, "  %sF1..F12%s       fire bound macros\n", B, RST);
    fprintf(fp, "  %sPgUp%s/%sPgDn%s     scroll back / forward through scrollback\n", B, RST, B,
            RST);
    fprintf(fp,
            "  %sn%s / %sN%s         %s(in scroll mode after Ctrl+A /)%s next / prev match\n",
            B, RST, B, RST, MUT, RST);
    fprintf(fp, "  %sUp%s/%sDown%s       line history       %sLeft%s/%sRight%s  cursor move\n",
            B, RST, B, RST, B, RST, B, RST);
    fprintf(fp, "  %sTab%s           remote completion (sync-and-flush)\n", B, RST);
    fprintf(fp, "  %sCtrl+U%s        clear line         %sCtrl+W%s  delete word\n", B, RST, B,
            RST);
    fprintf(fp, "  %sCtrl+L%s        clear screen       %sCtrl+C%s  send ETX to remote\n", B,
            RST, B, RST);

    fprintf(fp, "\n%sExamples%s\n", HEAD, RST);
    fprintf(fp, "  %s$%s %szyterm /dev/ttyUSB0 -b 115200%s\n", DIM, RST, B, RST);
    fprintf(fp, "  %s$%s %szyterm --match-vid-pid 1a86:7523 --map-out crlf%s\n", DIM, RST, B,
            RST);
    fprintf(fp, "  %s$%s %szyterm tcp://lab-pi.local:23000 -l boot.log%s\n", DIM, RST, B, RST);
    fprintf(fp, "  %s$%s %szyterm --autobaud --frame slip --crc ccitt /dev/ttyUSB0%s\n", DIM,
            RST, B, RST);
    fprintf(fp, "  %s$%s %szyterm --http 8080 --webroot ./web /dev/ttyACM0%s\n", DIM, RST, B,
            RST);
    fprintf(fp,
            "  %s$%s %szyterm --detach mydev /dev/ttyUSB0%s  "
            "%s# then: zyterm --attach mydev%s\n\n",
            DIM, RST, B, RST, DIM, RST);
}

static unsigned parse_baud(const char *s) {
    errno           = 0;
    char         *e = NULL;
    unsigned long v = strtoul(s, &e, 10);
    if (errno || !e || *e != 0 || v == 0 || v > 20000000UL)
        zt_die("zyterm: invalid baud rate: %s", s);
    return (unsigned)v;
}

static zt_line_want parse_line(const char *flag, const char *s) {
    if (!strcmp(s, "on")) return ZT_LINE_ON;
    if (!strcmp(s, "off")) return ZT_LINE_OFF;
    zt_die("zyterm: %s must be on or off, not \"%s\"", flag, s);
}

static void ensure_stdin_fd(void) {
    if (fcntl(STDIN_FILENO, F_GETFD) >= 0 || errno != EBADF) return;

    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0) zt_die("zyterm: open(/dev/null): %s", strerror(errno));
    if (fd != STDIN_FILENO) {
        if (dup2(fd, STDIN_FILENO) < 0) {
            int saved_errno = errno;
            close(fd);
            errno = saved_errno;
            zt_die("zyterm: dup2(/dev/null, stdin): %s", strerror(errno));
        }
        close(fd);
    }
}

/* Free every heap field the option parse may have allocated on @c, plus
 * scrollback and history. Safe at any early-return point — unset fields are
 * NULL and free(NULL) is a no-op. Consolidates the cleanup the --replay /
 * --attach / --diff / -h / -V / --profile-save early returns previously did
 * only partially, leaking the rest under embedded reuse (ZT-018, INVARIANTS §1). */
static void cleanup_ctx(zt_ctx *c) {
    pcapng_close(c);
    can_free(c);
    scrollback_free(c);
    history_free(c);
    snippets_free(c);
    for (int i = 0; i < c->log.watch_count; i++)
        free(c->log.watch[i]);
    for (int i = 0; i < ZT_MACRO_COUNT; i++)
        free(c->ext.macros[i]);
    for (int i = 0; i < c->log.bookmark_count; i++)
        free(c->log.bookmark_notes[i]);
    hooks_free(c);
    extract_free(c);
    free(c->tui.paste);
    free(c->ext.filter_cmd);
    free(c->net.metrics_path);
    free(c->net.session_name);
    free(c->net.http_webroot);
    free(c->net.http_token);
    free((void *)c->serial.device);
}

int zyterm_main(int argc, char **argv) {
    zt_trace("zyterm_main: enter argc=%d argv0=%s", argc, argv && argv[0] ? argv[0] : "(null)");
    /* reset globals & getopt in case we're re-entered from zy */
    zt_g_quit  = 0;
    zt_g_winch = 0;
#if defined(__GLIBC__)
    optind = 0;
#else
    optind = 1;
#if defined(optreset)
    optreset = 1;
#endif
#endif

    /* Embedded/noninteractive callers can arrive with fd 0 already closed.
     * If we open the serial device first in that state, it steals descriptor 0
     * and zyterm loses its separate stdin/EOF source. Binding stdin to
     * /dev/null preserves the invariant that serial and input stay distinct. */
    ensure_stdin_fd();

    zt_ctx c;
    memset(&c, 0, sizeof c);
    c.serial.fd            = -1;
    c.log.fd               = -1;
    c.net.http_fd          = -1;
    c.ext.filter_stdin_fd  = -1;
    c.ext.filter_stdout_fd = -1;
    c.net.metrics_fd       = -1;
    c.net.session_fd       = -1;
    c.serial.baud          = 115200;
    c.serial.data_bits     = 8;
    c.serial.parity        = 'n';
    c.serial.stop_bits     = 1;
    c.serial.flow          = 0;
    serial_use_lock(true);
    c.proto.pace_char_ms  = ZT_FLUSH_DELAY_US / 1000; /* as for a typed line */
    c.core.reconnect      = true;                     /* auto-reconnect on hang-up by default */
    c.core.replay_speed   = 1.0;
    c.log.line_start      = true;
    c.proto.tx_line_start = true;
    c.tui.mouse_tracking  = true; /* on → zyterm captures mouse so the wheel
                                   * scrolls scrollback AND click-drag does
                                   * an in-app text selection (copied to
                                   * the system clipboard via OSC 52 on
                                   * release). Toggle OFF with Ctrl+A m
                                   * to fall back to the host terminal's
                                   * native selection (no app-level wheel). */
    theme_init(&c);
    c.proto.color_on      = true;
    c.proto.osc52_enabled = true;   /* on \u2192 in-app selection copies straight to
                                     * the system clipboard via OSC 52 on every
                                     * left-button release (or right-click on an
                                     * existing selection). Disable with --no-osc52
                                     * if your terminal misrenders the escape. */
    c.proto.sgr_passthrough = true; /* on → device-emitted SGR colour renders;
                                     * other escapes (OSC/cursor/title) stay
                                     * neutralized (ADR-0009). --no-sgr for the
                                     * strict default-deny posture. */
    c.tui.hist_view = 0;
    c.log.sb_lines  = calloc(ZT_SCROLLBACK_CAP, sizeof(char *));
    if (!c.log.sb_lines) zt_die("zyterm: out of memory (scrollback)");

    /* Wire the RX/TX dependency-inversion sinks before any subsystem runs, so
     * proto/ext/net modules reach render_rx and the send primitives through the
     * ctx rather than by naming loop/render symbols (INVARIANTS §8). */
    loop_wire_sinks(&c);

    enum {
        OPT_NOCOLOR = 0x1000,
        OPT_TS,
        OPT_DUMP,
        OPT_DATA,
        OPT_PARITY,
        OPT_STOP,
        OPT_FLOW,
        OPT_DTR,
        OPT_RTS,
        OPT_RS485,
        OPT_CAN,
        OPT_ITM,
        OPT_PCAPNG,
        OPT_SCRIPT,
        OPT_SCRIPT_CHECK,
        OPT_TAKE,
        OPT_HEADLESS,
        OPT_SESSIONS,
        OPT_SEND,
        OPT_FULLSCREEN,
        OPT_RECEIVE,
        OPT_PROTOCOL,
        OPT_PACE,
        OPT_RECONNECT,
        OPT_NO_RECONNECT,
        OPT_NO_LOCK,
        OPT_LIST,
        OPT_WATCH,
        OPT_WATCH_BEEP,
        OPT_LOG_MAX,
        OPT_TX_TS,
        OPT_REPLAY,
        OPT_REPLAY_SPEED,
        OPT_MACRO,
        OPT_FRAME,
        OPT_CRC,
        OPT_LOG_FORMAT,
        OPT_FILTER,
        OPT_METRICS,
        OPT_HTTP,
        OPT_WEBROOT,
        OPT_HTTP_CORS,
        OPT_HTTP_TOKEN,
        OPT_DETACH,
        OPT_ATTACH,
        OPT_PROFILE,
        OPT_PROFILE_SAVE,
        OPT_NO_CONFIG,
        OPT_HISTORY,
        OPT_NO_HISTORY,
        OPT_OSC52,
        OPT_NO_OSC52,
        OPT_NO_SGR,
        OPT_THEME,
        OPT_MUTE_DBG,
        OPT_MUTE_INF,
        OPT_THREADED,
        OPT_AUTOBAUD,
        OPT_DIFF,
        OPT_MAP_OUT,
        OPT_MAP_IN,
        OPT_PORT_GLOB,
        OPT_MATCH_VID_PID,
        OPT_REC,
        OPT_ON_MATCH,
        OPT_EXTRACT,
        OPT_ON_CONNECT,
        OPT_ON_DISCONNECT,
    };
    static const struct option lo[] = {
        {"baud", required_argument, NULL, 'b'},
        {"log", required_argument, NULL, 'l'},
        {"hex", no_argument, NULL, 'x'},
        {"echo", no_argument, NULL, 'e'},
        {"no-color", no_argument, NULL, OPT_NOCOLOR},
        {"ts", no_argument, NULL, OPT_TS},
        {"dump", required_argument, NULL, OPT_DUMP},
        {"data", required_argument, NULL, OPT_DATA},
        {"parity", required_argument, NULL, OPT_PARITY},
        {"stop", required_argument, NULL, OPT_STOP},
        {"flow", required_argument, NULL, OPT_FLOW},
        {"dtr", required_argument, NULL, OPT_DTR},
        {"rts", required_argument, NULL, OPT_RTS},
        {"rs485", optional_argument, NULL, OPT_RS485},
        {"can", required_argument, NULL, OPT_CAN},
        {"itm", optional_argument, NULL, OPT_ITM},
        {"pcapng", required_argument, NULL, OPT_PCAPNG},
        {"script", required_argument, NULL, OPT_SCRIPT},
        {"script-check", required_argument, NULL, OPT_SCRIPT_CHECK},
        {"take", no_argument, NULL, OPT_TAKE},
        {"headless", no_argument, NULL, OPT_HEADLESS},
        {"sessions", no_argument, NULL, OPT_SESSIONS},
        {"send", required_argument, NULL, OPT_SEND},
        {"fullscreen", no_argument, NULL, OPT_FULLSCREEN},
        {"receive", required_argument, NULL, OPT_RECEIVE},
        {"protocol", required_argument, NULL, OPT_PROTOCOL},
        {"pace", required_argument, NULL, OPT_PACE},
        {"reconnect", no_argument, NULL, OPT_RECONNECT},
        {"no-reconnect", no_argument, NULL, OPT_NO_RECONNECT},
        {"no-lock", no_argument, NULL, OPT_NO_LOCK},
        {"list", no_argument, NULL, OPT_LIST},
        {"watch", required_argument, NULL, OPT_WATCH},
        {"watch-beep", no_argument, NULL, OPT_WATCH_BEEP},
        {"log-max-kb", required_argument, NULL, OPT_LOG_MAX},
        {"tx-ts", no_argument, NULL, OPT_TX_TS},
        {"replay", required_argument, NULL, OPT_REPLAY},
        {"replay-speed", required_argument, NULL, OPT_REPLAY_SPEED},
        {"macro", required_argument, NULL, OPT_MACRO},
        {"frame", required_argument, NULL, OPT_FRAME},
        {"crc", required_argument, NULL, OPT_CRC},
        {"log-format", required_argument, NULL, OPT_LOG_FORMAT},
        {"filter", required_argument, NULL, OPT_FILTER},
        {"metrics", required_argument, NULL, OPT_METRICS},
        {"http", required_argument, NULL, OPT_HTTP},
        {"webroot", required_argument, NULL, OPT_WEBROOT},
        {"http-cors", no_argument, NULL, OPT_HTTP_CORS},
        {"http-token", required_argument, NULL, OPT_HTTP_TOKEN},
        {"detach", required_argument, NULL, OPT_DETACH},
        {"attach", required_argument, NULL, OPT_ATTACH},
        {"profile", required_argument, NULL, OPT_PROFILE},
        {"profile-save", required_argument, NULL, OPT_PROFILE_SAVE},
        {"no-config", no_argument, NULL, OPT_NO_CONFIG},
        {"history", no_argument, NULL, OPT_HISTORY},
        {"no-history", no_argument, NULL, OPT_NO_HISTORY},
        {"osc52", no_argument, NULL, OPT_OSC52},
        {"no-osc52", no_argument, NULL, OPT_NO_OSC52},
        {"no-sgr", no_argument, NULL, OPT_NO_SGR},
        {"theme", required_argument, NULL, OPT_THEME},
        {"mute-dbg", no_argument, NULL, OPT_MUTE_DBG},
        {"mute-inf", no_argument, NULL, OPT_MUTE_INF},
        {"threaded", no_argument, NULL, OPT_THREADED},
        {"autobaud", no_argument, NULL, OPT_AUTOBAUD},
        {"diff", required_argument, NULL, OPT_DIFF},
        {"map-out", required_argument, NULL, OPT_MAP_OUT},
        {"map-in", required_argument, NULL, OPT_MAP_IN},
        {"port-glob", required_argument, NULL, OPT_PORT_GLOB},
        {"match-vid-pid", required_argument, NULL, OPT_MATCH_VID_PID},
        {"rec", required_argument, NULL, OPT_REC},
        {"on-match", required_argument, NULL, OPT_ON_MATCH},
        {"extract", required_argument, NULL, OPT_EXTRACT},
        {"on-connect", required_argument, NULL, OPT_ON_CONNECT},
        {"on-disconnect", required_argument, NULL, OPT_ON_DISCONNECT},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {0, 0, 0, 0},
    };

    /* What a flag sets, no settings file changes, in whatever order they come. */
    static const struct {
        int         opt;
        const char *key;
    } fixes[] = {
        {'b', "baud"},
        {OPT_AUTOBAUD, "baud"},
        {OPT_DATA, "data_bits"},
        {OPT_PARITY, "parity"},
        {OPT_STOP, "stop_bits"},
        {OPT_FLOW, "flow"},
        {OPT_RECONNECT, "reconnect"},
        {OPT_NO_RECONNECT, "reconnect"},
        {OPT_OSC52, "osc52"},
        {OPT_NO_OSC52, "osc52"},
        {OPT_FRAME, "frame"},
        {OPT_CAN, "frame"},
        {OPT_ITM, "frame"},
        {OPT_CRC, "crc"},
        {OPT_LOG_FORMAT, "log_format"},
        {OPT_MAP_OUT, "map_out"},
        {OPT_MAP_IN, "map_in"},
        {OPT_THEME, "theme"},
        {OPT_PACE, "pace"},
        {OPT_HISTORY, "history"},
        {OPT_NO_HISTORY, "history"},
        {OPT_WATCH_BEEP, "watch_beep"},
        {'e', "echo"},
        {'x', "hex"},
        {OPT_TS, "timestamps"},
        {OPT_NOCOLOR, "level_colors"},
        {OPT_NO_SGR, "device_colors"},
        {OPT_MUTE_DBG, "hide_dbg"},
        {OPT_MUTE_INF, "hide_inf"},
        {OPT_TX_TS, "tx_timestamps"},
    };
    const char   *profiles[8];
    int           n_profiles = 0;
    bool          no_config = false, history_flag = false;
    const char   *log_path          = NULL;
    const char   *profile_save_name = NULL;
    const char   *attach_name       = NULL;
    const char   *pcap_path         = NULL;
    const char   *script_path       = NULL;
    bool          attach_take = false, headless = false;
    int           dump_secs = -1;
    const char   *send_path = NULL, *receive_path = NULL;
    zt_xfer_proto xfer_proto = ZT_XFER_YMODEM;
    int           opt;
    while ((opt = getopt_long(argc, argv, "b:l:xehV", lo, NULL)) != -1) {
        for (size_t i = 0; i < sizeof fixes / sizeof fixes[0]; i++)
            if (fixes[i].opt == opt) profile_fix_key(&c, fixes[i].key);
        switch (opt) {
        case 'b': c.serial.baud = parse_baud(optarg); break;
        case 'l': log_path = optarg; break;
        case 'x': c.log.hex_mode = true; break;
        case 'e': c.proto.local_echo = true; break;
        case OPT_NOCOLOR: c.proto.color_on = false; break;
        case OPT_TS: c.proto.show_ts = true; break;
        case OPT_DUMP:
            dump_secs = atoi(optarg);
            if (dump_secs < 0) dump_secs = 0;
            break;
        case OPT_DATA: {
            int v = atoi(optarg);
            if (v < 5 || v > 8) zt_die("zyterm: --data must be 5..8");
            c.serial.data_bits = v;
            break;
        }
        case OPT_PARITY: {
            char p = optarg[0] ? (char)tolower((unsigned char)optarg[0]) : 'n';
            if (p != 'n' && p != 'e' && p != 'o') zt_die("zyterm: --parity must be n|e|o");
            c.serial.parity = p;
            break;
        }
        case OPT_STOP: {
            int v = atoi(optarg);
            if (v != 1 && v != 2) zt_die("zyterm: --stop must be 1 or 2");
            c.serial.stop_bits = v;
            break;
        }
        case OPT_FLOW: {
            char f = optarg[0] ? (char)tolower((unsigned char)optarg[0]) : 'n';
            if (f == 'n' || f == '0')
                c.serial.flow = 0;
            else if (f == 'r' || f == 'c')
                c.serial.flow = 1; /* rts/cts */
            else if (f == 'x' || f == 's')
                c.serial.flow = 2; /* xon/xoff */
            else
                zt_die("zyterm: --flow must be n|r|x");
            break;
        }
        case OPT_DTR: c.serial.dtr = parse_line("--dtr", optarg); break;
        case OPT_RTS: c.serial.rts = parse_line("--rts", optarg); break;
        case OPT_RS485: {
            const char *bad = rs485_parse(&c, optarg);
            if (bad) zt_die("zyterm: --rs485: can't use \"%s\"", bad);
            break;
        }
        case OPT_FULLSCREEN: c.tui.full_start = true; break;
        case OPT_SEND: send_path = optarg; break;
        case OPT_RECEIVE: receive_path = optarg; break;
        case OPT_PROTOCOL:
            if (!strcmp(optarg, "ymodem"))
                xfer_proto = ZT_XFER_YMODEM;
            else if (!strcmp(optarg, "xmodem"))
                xfer_proto = ZT_XFER_XMODEM;
            else if (!strcmp(optarg, "zmodem"))
                xfer_proto = ZT_XFER_ZMODEM;
            else if (!strcmp(optarg, "text"))
                xfer_proto = ZT_XFER_TEXT;
            else
                zt_die("zyterm: --protocol must be ymodem, xmodem, zmodem or text");
            break;
        case OPT_PACE:
            if (!pace_parse(&c, optarg))
                zt_die("zyterm: --pace is a time per line, or per line and character: "
                       "20ms or 20ms,2ms");
            break;
        case OPT_RECONNECT: c.core.reconnect = true; break;
        case OPT_NO_RECONNECT: c.core.reconnect = false; break;
        case OPT_NO_LOCK: serial_use_lock(false); break;
        case OPT_WATCH: {
            if (c.log.watch_count >= ZT_WATCH_MAX)
                zt_die("zyterm: too many --watch (max %d)", ZT_WATCH_MAX);
            c.log.watch[c.log.watch_count++] = strdup(optarg);
            break;
        }
        case OPT_WATCH_BEEP: c.log.watch_beep = true; break;
        case OPT_LOG_MAX: {
            long kb = atol(optarg);
            if (kb <= 0) zt_die("zyterm: --log-max-kb must be > 0");
            c.log.max_bytes = (uint64_t)kb * 1024ULL;
            break;
        }
        case OPT_TX_TS: c.proto.tx_ts = true; break;
        case OPT_REPLAY: c.core.replay_path = optarg; break;
        case OPT_REPLAY_SPEED: {
            c.core.replay_speed = atof(optarg);
            if (c.core.replay_speed < 0) c.core.replay_speed = 0;
            break;
        }
        case OPT_MACRO: {
            /* format: F<n>=<string>, n in 1..12 */
            const char *eq = strchr(optarg, '=');
            if (!eq || (optarg[0] != 'F' && optarg[0] != 'f'))
                zt_die("zyterm: --macro format is F<n>=<string>");
            int n = atoi(optarg + 1);
            if (n < 1 || n > ZT_MACRO_COUNT)
                zt_die("zyterm: --macro F<n>: n must be 1..%d", ZT_MACRO_COUNT);
            free(c.ext.macros[n - 1]);
            c.ext.macros[n - 1] = strdup(eq + 1);
            char key[16];
            snprintf(key, sizeof key, "macro%d", n);
            profile_fix_key(&c, key);
            break;
        }
        case OPT_FRAME: {
            if (!strcmp(optarg, "raw"))
                c.proto.mode = ZT_FRAME_RAW;
            else if (!strcmp(optarg, "cobs"))
                c.proto.mode = ZT_FRAME_COBS;
            else if (!strcmp(optarg, "slip"))
                c.proto.mode = ZT_FRAME_SLIP;
            else if (!strcmp(optarg, "hdlc"))
                c.proto.mode = ZT_FRAME_HDLC;
            else if (!strcmp(optarg, "lenpfx"))
                c.proto.mode = ZT_FRAME_LENPFX;
            else
                zt_die("zyterm: --frame must be raw|cobs|slip|hdlc|lenpfx");
            break;
        }
        case OPT_CRC: {
            if (!strcmp(optarg, "none"))
                c.proto.crc_mode = ZT_CRC_NONE;
            else if (!strcmp(optarg, "ccitt"))
                c.proto.crc_mode = ZT_CRC_CCITT;
            else if (!strcmp(optarg, "ibm"))
                c.proto.crc_mode = ZT_CRC_IBM;
            else if (!strcmp(optarg, "crc32"))
                c.proto.crc_mode = ZT_CRC_CRC32;
            else
                zt_die("zyterm: --crc must be none|ccitt|ibm|crc32");
            break;
        }
        case OPT_LOG_FORMAT: {
            if (!strcmp(optarg, "text"))
                c.log.format = ZT_LOG_TEXT;
            else if (!strcmp(optarg, "json"))
                c.log.format = ZT_LOG_JSON;
            else if (!strcmp(optarg, "raw"))
                c.log.format = ZT_LOG_RAW;
            else if (!strcmp(optarg, "candump"))
                c.log.format = ZT_LOG_CANDUMP;
            else
                zt_die("zyterm: --log-format must be text|json|raw|candump");
            break;
        }
        case OPT_FILTER:
            free(c.ext.filter_cmd);
            c.ext.filter_cmd = strdup(optarg);
            break;
        case OPT_METRICS:
            free(c.net.metrics_path);
            c.net.metrics_path = strdup(optarg);
            break;
        case OPT_HTTP: {
            /* ZT-020 (INVARIANTS §7): range-validate the port instead of an
             * atoi() that silently truncated to uint16 / accepted garbage. */
            char *end = NULL;
            long  pv  = strtol(optarg, &end, 10);
            if (end == optarg || *end != '\0' || pv < 1 || pv > 65535)
                zt_die("zyterm: --http port must be 1-65535");
            c.net.http_port = (int)pv;
            break;
        }
        case OPT_WEBROOT:
            free(c.net.http_webroot);
            c.net.http_webroot = strdup(optarg);
            break;
        case OPT_HTTP_CORS: c.net.http_cors = true; break;
        case OPT_HTTP_TOKEN:
            free(c.net.http_token);
            c.net.http_token = strdup(optarg);
            break;
        case OPT_DETACH:
            free(c.net.session_name);
            c.net.session_name = strdup(optarg);
            break;
        case OPT_ATTACH: attach_name = optarg; break;
        case OPT_CAN: {
            const char *bad = can_setup(&c, optarg);
            if (bad) zt_die("zyterm: --can: can't use \"%s\"", bad);
            break;
        }
        case OPT_ITM: {
            const char *bad = itm_setup(&c, optarg);
            if (bad) zt_die("zyterm: --itm: \"%s\" is not a port from 0 to 255", bad);
            break;
        }
        case OPT_PCAPNG: pcap_path = optarg; break;
        case OPT_SCRIPT: script_path = optarg; break;
        case OPT_SCRIPT_CHECK: {
            int rc = script_check(optarg);
            cleanup_ctx(&c);
            return rc;
        }
        case OPT_LIST: {
            int rc = port_print_list();
            cleanup_ctx(&c);
            return rc;
        }
        case OPT_TAKE: attach_take = true; break;
        case OPT_HEADLESS: headless = true; break;
        case OPT_SESSIONS: {
            int rc = session_list();
            cleanup_ctx(&c);
            return rc;
        }
        case OPT_PROFILE:
            /* Loaded after the flags are known, which are stronger. */
            if (n_profiles == (int)(sizeof profiles / sizeof profiles[0]))
                zt_die("zyterm: too many --profile");
            profiles[n_profiles++] = optarg;
            c.ext.profile_name     = optarg;
            break;
        case OPT_PROFILE_SAVE:
            /* Snapshot every CLI-supplied setting AFTER the parse loop
             * finishes (so flags coming after --profile-save are also
             * captured) and exit before opening the serial device. */
            profile_save_name = optarg;
            break;
        case OPT_NO_CONFIG: no_config = true; break;
        case OPT_HISTORY: c.ext.history_on = history_flag = true; break;
        case OPT_NO_HISTORY: c.ext.history_on = false; break;
        case OPT_OSC52: c.proto.osc52_enabled = true; break;
        case OPT_NO_OSC52: c.proto.osc52_enabled = false; break;
        case OPT_NO_SGR: c.proto.sgr_passthrough = false; break;
        case OPT_THEME: {
            zt_theme t;
            if (!theme_parse(optarg, &t))
                zt_die("zyterm: --theme must be dark, light or mono, not \"%s\"", optarg);
            theme_set(&c, t);
            break;
        }
        case OPT_MUTE_DBG: c.log.mute_dbg = true; break;
        case OPT_MUTE_INF: c.log.mute_inf = true; break;
        case OPT_THREADED: c.serial.spsc_enabled = true; break;
        case OPT_AUTOBAUD:
            c.serial.baud = 0; /* sentinel: probe after open fails */
            break;
        case OPT_DIFF: {
            const char *a = optarg;
            if (optind >= argc) zt_die("zyterm: --diff needs two file args");
            const char *b  = argv[optind++];
            int         rc = diff_run(a, b);
            cleanup_ctx(&c);
            return rc;
        }
        case OPT_MAP_OUT:
            if (eol_parse(optarg, &c.proto.map_out) < 0)
                zt_die("zyterm: --map-out must be none|cr|lf|crlf|cr-crlf|lf-crlf");
            break;
        case OPT_MAP_IN:
            if (eol_parse(optarg, &c.proto.map_in) < 0)
                zt_die("zyterm: --map-in must be none|cr|lf|crlf|cr-crlf|lf-crlf");
            break;
        case OPT_PORT_GLOB: c.serial.port_glob = optarg; break;
        case OPT_MATCH_VID_PID: {
#if !defined(__linux__)
            zt_die("zyterm: --match-vid-pid needs Linux; use --port-glob");
#endif
            /* format: VVVV:PPPP, hex (e.g. 0403:6001 = FT232R) */
            char *colon = strchr(optarg, ':');
            if (!colon) zt_die("zyterm: --match-vid-pid must be VVVV:PPPP (hex)");
            char         *end = NULL;
            unsigned long v   = strtoul(optarg, &end, 16);
            if (end != colon || v > 0xFFFFu) zt_die("zyterm: --match-vid-pid: bad vendor id");
            unsigned long p = strtoul(colon + 1, &end, 16);
            if (*end != '\0' || p > 0xFFFFu) zt_die("zyterm: --match-vid-pid: bad product id");
            c.serial.match_vid = (uint16_t)v;
            c.serial.match_pid = (uint16_t)p;
            break;
        }
        case OPT_REC: c.log.rec_path = optarg; break;
        case OPT_ON_MATCH: (void)hooks_register(&c, ZT_HOOK_EVENT_MATCH, optarg); break;
        case OPT_EXTRACT: {
            const char *bad = extract_add(&c, optarg);
            if (bad) zt_die("zyterm: --extract %s: %s", optarg, bad);
            break;
        }
        case OPT_ON_CONNECT: (void)hooks_register(&c, ZT_HOOK_EVENT_CONNECT, optarg); break;
        case OPT_ON_DISCONNECT:
            (void)hooks_register(&c, ZT_HOOK_EVENT_DISCONNECT, optarg);
            break;
        case 'V':
            printf("zyterm " ZT_VERSION "\n");
            cleanup_ctx(&c);
            return 0;
        case 'h':
            usage(argv[0]);
            cleanup_ctx(&c);
            return 0;
        default:
            usage(argv[0]);
            cleanup_ctx(&c);
            return 2;
        }
    }

    if (attach_name) {
        int rc = session_attach(attach_name, attach_take);
        cleanup_ctx(&c);
        return rc == 0 ? 0 : 1;
    }
    /* Weakest first: defaults for every port, then the profile. A saved profile holds
     * only what was asked for. */
    c.ext.cli_watches = c.log.watch_count;
    if (!no_config && !profile_save_name) settings_load_defaults(&c);
    for (int i = 0; i < n_profiles; i++)
        if (profile_load(&c, profiles[i]) != 0)
            zt_warn("zyterm: --profile %s: %s", profiles[i], strerror(errno));
    c.ext.base_theme    = c.tui.theme;
    c.ext.base_osc52    = c.proto.osc52_enabled;
    c.ext.base_history  = c.ext.history_on && !history_flag; /* so that "s" keeps a flag */
    c.ext.settings_auto = !no_config && n_profiles == 0;

    if (headless && !c.net.session_name) zt_die("zyterm: --headless needs --detach NAME");

    if (send_path && receive_path) zt_die("zyterm: use either --send or --receive");
    bool transfer = send_path || receive_path;
    if (receive_path && xfer_proto == ZT_XFER_TEXT)
        zt_die("zyterm: --protocol text only sends; use --dump to receive");
    if (c.proto.can && (transfer || c.proto.mode != ZT_FRAME_RAW || c.serial.baud == 0))
        zt_die("zyterm: --can can't be combined with a transfer, --frame or --autobaud");
    if (c.proto.itm.on &&
        (transfer || c.proto.can || c.proto.mode != ZT_FRAME_RAW || c.serial.baud == 0))
        zt_die("zyterm: --itm can't be combined with a transfer, --frame, --can or --autobaud");
    if (c.log.format == ZT_LOG_CANDUMP && !c.proto.can)
        zt_die("zyterm: --log-format candump needs --can");
    if (transfer && dump_secs >= 0) zt_die("zyterm: --dump can't be combined with a transfer");
    if (transfer && script_path)
        zt_die(
            "zyterm: --script can't be combined with a transfer; use sendfile in the script");

    /* --profile-save NAME: snapshot all CLI-supplied settings and exit
     * before touching the serial device. <DEVICE> is optional here —
     * if given it's saved as part of the profile. */
    if (profile_save_name) {
        if (optind < argc) {
            /* Own the device string here too: cleanup_ctx() below free()s
             * c.serial.device, so aliasing the non-heap argv[optind] would
             * free an argv pointer — the ZT-001 ownership trap, still live
             * on this one path (ZT-030). Free any heap copy a prior
             * --profile set (ZT-016), then strdup so the free is valid. */
            free((void *)c.serial.device);
            c.serial.device = strdup(argv[optind]);
            if (!c.serial.device) zt_die("zyterm: out of memory (device)");
        }
        int rc = profile_save(&c, profile_save_name);
        if (rc != 0)
            fprintf(stderr, "zyterm: --profile-save %s: %s\n", profile_save_name,
                    strerror(errno));
        else
            fprintf(stderr, "zyterm: saved profile '%s'\n", profile_save_name);
        cleanup_ctx(&c);
        return rc == 0 ? 0 : 1;
    }

    const char *ex_file = NULL, *ex_bad = extract_open(&c, &ex_file);
    if (ex_bad) zt_die("zyterm: --extract: %s: %s", ex_file, ex_bad);

    /* replay mode: no device needed */
    if (c.core.replay_path) {
        if (pcap_path) zt_die("zyterm: --pcapng needs a port; a replay has none");
        /* A prior --profile may have strdup'd a device into c.serial.device;
         * free it before aliasing the non-heap replay_path so it isn't leaked
         * under embedded reuse (ZT-048; the ZT-016 free-before-assign twin). */
        free((void *)c.serial.device);
        c.serial.device = c.core.replay_path;
        if (log_path) {
            c.log.path = log_path;
            c.log.fd   = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
            if (c.log.fd < 0) zt_die("zyterm: open(%s): %s", log_path, strerror(errno));
            struct stat st;
            if (fstat(c.log.fd, &st) == 0) c.log.bytes = (uint64_t)st.st_size;
        }
        install_signals();
        int rc = run_replay(&c);
        if (c.log.fd >= 0) close(c.log.fd);
        /* device aliases the non-heap replay_path here — null it so cleanup_ctx
         * doesn't free an argv pointer (the ZT-001 ownership trap). */
        c.serial.device = NULL;
        cleanup_ctx(&c);
        return rc;
    }

    if (optind >= argc && c.serial.device && !c.serial.port_glob && !c.serial.match_vid &&
        !c.serial.match_pid) {
        /* --profile supplied device=; nothing to resolve. */
    } else if (optind >= argc) {
        /* No positional device — accept it only when discovery hints are
         * present, in which case we resolve a real path before opening. */
        bool  hints = c.serial.port_glob || c.serial.match_vid || c.serial.match_pid;
        char *found = NULL;
        if (hints) {
            found = port_discover(c.serial.port_glob, c.serial.match_vid, c.serial.match_pid);
            if (!found) zt_die("zyterm: no device matched --port-glob / --match-vid-pid");
        } else if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) {
            install_signals();
            found = port_pick(&c);
            if (!found) {
                cleanup_ctx(&c);
                return 0;
            }
        } else {
            usage(argv[0]);
            cleanup_ctx(&c);
            return 2;
        }
        free((void *)c.serial.device); /* a --profile may have set a heap copy (ZT-016) */
        c.serial.device = found;
    } else {
        /* Own the device string on every path so profile_load() and
         * port_rediscover() can free()+strdup() it safely (ZT-001/ZT-002),
         * and a device= set earlier by --profile isn't leaked (ZT-016).
         * The discovery path above already returns a strdup'd buffer. */
        free((void *)c.serial.device);
        c.serial.device = strdup(argv[optind]);
        if (!c.serial.device) zt_die("zyterm: out of memory (device)");
        profile_fix_key(&c, "device"); /* not for a reload of the profile to change */
    }
    if (settings_load(&c)) log_notice(&c, "using your saved settings: %s", c.ext.settings_file);
    history_open(&c);

    if (log_path) {
        c.log.path = log_path;
        c.log.fd   = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (c.log.fd < 0) zt_die("zyterm: open(%s): %s", log_path, strerror(errno));
        struct stat st;
        if (fstat(c.log.fd, &st) == 0) c.log.bytes = (uint64_t)st.st_size;
    }

    /* Before the port is opened: a mistake in the script must not reset a board. */
    if (script_path && script_start(&c, script_path) != 0)
        zt_die("zyterm: the script was not started");

    install_signals();
    c.serial.is_socket = transport_is_url(c.serial.device);
    c.serial.telnet    = c.serial.is_socket && strncmp(c.serial.device, "telnet://", 9) == 0;
    if (c.serial.is_socket && (c.serial.dtr || c.serial.rts || c.serial.rs485))
        zt_die("zyterm: --dtr, --rts and --rs485 need a local serial port");
    if (c.serial.rts && serial_rts_owner(&c))
        zt_die("zyterm: --rts can't be used here: %s controls RTS", serial_rts_owner(&c));
    /* --autobaud sets serial.baud = 0 as a sentinel for "discover the
     * rate by probing". setup_serial() doesn't understand that value;
     * open at a sane default first, then let autobaud_probe() close +
     * reopen across a fixed list of common rates and pick the one with
     * the highest printable-ASCII ratio. */
    bool autobaud_pending = (c.serial.baud == 0);
    if (autobaud_pending) c.serial.baud = 115200;

    /* Cold start: try a non-fatal open first. If the device simply isn't here
     * yet (unplugged USB, tcp:// peer still booting) and auto-reconnect is on
     * — the default — boot straight into the wait-for-device UI instead of
     * dying, mirroring the hot-unplug behaviour. Any other failure (bad perms,
     * not a TTY, --no-reconnect) falls through to setup_serial() for the exact
     * diagnostic + exit. */
    /* Said first: a running session holds the port too, and "the port is in use"
     * would be the less helpful of the two. */
    if (c.net.session_name && !transfer && dump_secs < 0 && session_running(c.net.session_name))
        zt_die("zyterm: --detach %s: this session is already running", c.net.session_name);
    c.serial.fd = try_reopen_serial(c.serial.device, c.serial.baud, c.serial.data_bits,
                                    c.serial.parity, c.serial.stop_bits, c.serial.flow);
    if (c.serial.fd < 0) {
        int open_err = errno;
        /* Only the interactive UI can wait for a device; a headless --dump
         * capture with no device should fail fast. */
        if (c.core.reconnect && dump_secs < 0 && !transfer &&
            serial_open_err_transient(open_err)) {
            c.tui.disconnected    = true;
            c.tui.never_connected = true;
        } else {
            /* Reproduce the precise fatal error (setup_serial zt_die()s). */
            errno       = open_err;
            c.serial.fd = setup_serial(c.serial.device, c.serial.baud, c.serial.data_bits,
                                       c.serial.parity, c.serial.stop_bits, c.serial.flow);
        }
    }
    char line_err[160];
    if (serial_apply_lines(&c, line_err, sizeof line_err) != 0)
        zt_die("zyterm: %s: %s", c.serial.device, line_err);
    if (line_err[0]) zt_warn("zyterm: %s", line_err);
    if (autobaud_pending && c.serial.fd >= 0) {
        log_notice(&c, "autobaud: probing common rates \xe2\x80\xa6");
        if (autobaud_probe(&c) != 0)
            zt_warn("autobaud: no printable traffic detected; staying at %u", c.serial.baud);
    } else if (autobaud_pending) {
        log_notice(&c, "autobaud: deferred \xe2\x80\x94 device offline; will open at %u baud",
                   c.serial.baud);
    }

    /* ── start subsystems that were configured via CLI flags ── */
    if (dump_secs >= 0 || transfer) {
        /* --dump runs its own capture loop that serves none of these. Opening
         * the sockets anyway left clients hanging on them, and a reader thread
         * would compete with the capture for bytes on the same device. */
        if (c.net.http_port > 0 || c.net.metrics_path || c.ext.filter_cmd ||
            c.net.session_name || c.serial.spsc_enabled)
            zt_warn("zyterm: --dump, --send and --receive ignore --http, --metrics, --filter, "
                    "--detach and --threaded");
        c.serial.spsc_enabled = false;
    } else {
        if (c.net.session_name) {
            bool bg = !zt_g_embedded;
            if (bg && (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))) headless = true;
            c.net.background = bg;
            if (session_detach(&c, c.net.session_name) != 0) {
                if (bg)
                    zt_die("zyterm: --detach %s: %s", c.net.session_name,
                           errno == EADDRINUSE ? "this session is already running"
                                               : strerror(errno));
                zt_warn("zyterm: --detach %s: %s", c.net.session_name, strerror(errno));
            }
            /* Before any thread or child process exists: those would stay behind
             * in the foreground process. */
            int rc = 0, split = bg ? session_background(&c, headless, &rc) : 0;
            if (split < 0) zt_die("zyterm: --detach: %s", strerror(errno));
            if (split > 0) {
                if (c.serial.fd >= 0) close(c.serial.fd);
                if (c.log.fd >= 0) close(c.log.fd);
                close(c.net.session_fd); /* the session still listens on its copy */
                script_stop(&c, NULL);
                cleanup_ctx(&c);
                return rc;
            }
        }
        /* A service the user asked for that can't start must not fail silently. */
        if (c.net.http_port > 0 && http_start(&c, c.net.http_port) != 0)
            zt_warn("zyterm: --http %d: %s", c.net.http_port, strerror(errno));
        if (c.net.metrics_path && metrics_start(&c, c.net.metrics_path) != 0)
            zt_warn("zyterm: --metrics %s: %s", c.net.metrics_path, strerror(errno));
        if (c.ext.filter_cmd && filter_start(&c, c.ext.filter_cmd) != 0)
            zt_warn("zyterm: --filter: %s", strerror(errno));
    }
    if (pcap_path && pcapng_open(&c, pcap_path) != 0) {
        if (errno == EEXIST)
            zt_die("zyterm: --pcapng %s exists and is not a pcapng file", pcap_path);
        zt_die("zyterm: --pcapng %s: %s", pcap_path, strerror(errno));
    }
    can_open(&c);
    /* The reader thread dups c.serial.fd; only start it once we hold a live
     * one. On a cold-start wait the reconnect loop starts it via
     * rx_thread_unpause() the moment the device appears. */
    if (c.serial.spsc_enabled && c.serial.fd >= 0) rx_thread_start(&c);

    if (c.ext.profile_name) (void)profile_watch_start(&c, c.ext.profile_name);

    /* Fire CONNECT hooks once after subsystems boot and the serial fd
     * is open. Reconnect-loop wakes also fire on every successful
     * re-open via reconnect.c — including the first open when we booted
     * waiting for the device, so don't fire here in that case. */
    if (c.serial.fd >= 0) hooks_on_event(&c, ZT_HOOK_EVENT_CONNECT);

    if (c.log.rec_path) {
        if (cast_record_open(&c, c.log.rec_path) != 0)
            zt_die("zyterm: --rec %s: %s", c.log.rec_path, strerror(errno));
    }

    int rc;
    if (transfer)
        rc = run_transfer(&c, xfer_proto, send_path != NULL,
                          send_path ? send_path : receive_path);
    else
        rc = dump_secs >= 0 ? run_dump(&c, dump_secs) : run_interactive(&c);

    /* ── Restore terminal FIRST — before any cleanup that could crash.
     * The atexit(restore_terminal) registered inside run_interactive /
     * run_replay is a safety net, but it fires only after ALL other
     * cleanup.  If scrollback_free / history_free or a subsystem stop
     * faults, the atexit handler never runs and the parent shell is
     * left in raw-mode + alt-screen (appears "stuck"). */
    ob_flush();
    cast_record_close(&c);
    restore_terminal();

    /* Standalone UX: hand control back on a fresh line so the parent shell
     * prompt does not get rendered adjacent to stale command text. For the
     * embedded builtin path, leave prompt ownership to the host shell. */
    if (!zt_g_embedded) (void)zt_write_cstr(STDOUT_FILENO, "\r\n");

    /* Safety net: if any cleanup step below hangs (e.g. close() on a
     * disconnected USB-serial device), SIGALRM will terminate us after
     * 3 seconds.  The terminal is already restored at this point.
     *
     * When embedded inside zy, the default SIGALRM action (terminate)
     * would also kill the host shell — so we only arm the watchdog
     * when running as a standalone process. */
    if (!zt_g_embedded) alarm(3);

    /* Close serial fd early — this unblocks the rx thread (if active)
     * so pthread_join in rx_thread_stop returns promptly. */
    if (c.serial.fd >= 0) {
        can_close(&c);
        serial_restore_rs485(&c);
        close(c.serial.fd);
        c.serial.fd = -1;
    }

    /* ── stop subsystems ── */
    script_stop(&c, NULL);
    can_free(&c);
    rx_thread_stop(&c);
    http_stop(&c);
    metrics_stop(&c);
    session_stop(&c);
    filter_stop(&c);
    profile_watch_stop(&c);
    hooks_on_event(&c, ZT_HOOK_EVENT_DISCONNECT);
    hooks_free(&c);
    extract_free(&c);

    if (c.log.fd >= 0) close(c.log.fd);
    scrollback_free(&c);
    history_free(&c);
    snippets_free(&c);
    for (int i = 0; i < c.log.watch_count; i++)
        free(c.log.watch[i]);
    for (int i = 0; i < ZT_MACRO_COUNT; i++)
        free(c.ext.macros[i]);
    for (int i = 0; i < c.log.bookmark_count; i++)
        free(c.log.bookmark_notes[i]);
    free(c.tui.paste);
    free(c.ext.filter_cmd);
    free(c.net.metrics_path);
    free(c.net.session_name);
    free(c.net.http_webroot);
    free(c.net.http_token);
    free((void *)c.serial.device); /* heap-owned on every path that reaches here (ZT-001) */
    return rc;
}

#ifndef ZYTERM_NO_MAIN
int main(int argc, char **argv) {
    return zyterm_main(argc, argv);
}
#endif
