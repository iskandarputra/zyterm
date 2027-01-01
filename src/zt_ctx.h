/**
 * @file    zt_ctx.h
 * @brief   Compile-time tunables and the shared @ref zt_ctx context struct.
 *
 * Every module in zyterm operates on a single @ref zt_ctx instance that
 * carries all runtime state: open file descriptors, input buffers,
 * rendering flags, scrollback ring, and mode toggles. Keeping this in one
 * header avoids circular `#include`s between modules and lets the compiler
 * inline member accesses aggressively.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_ZT_CTX_H
#define ZYTERM_ZT_CTX_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <termios.h>
#include <time.h>

#if defined(__linux__)
/** @brief Linux extension for arbitrary baud rates via @c BOTHER.
 *  Re-declared here because `<asm/termbits.h>` conflicts with `<termios.h>`. */
struct termios2 {
    tcflag_t c_iflag, c_oflag, c_cflag, c_lflag;
    cc_t     c_line;
    cc_t     c_cc[19];
    speed_t  c_ispeed, c_ospeed;
};
#ifndef TCGETS2
#define TCGETS2 _IOR('T', 0x2A, struct termios2)
#endif
#ifndef TCSETS2
#define TCSETS2 _IOW('T', 0x2B, struct termios2)
#endif
#ifndef BOTHER
#define BOTHER 0010000
#endif
#ifndef CBAUD
#define CBAUD 0010017
#endif
#elif defined(__APPLE__)
#include <IOKit/serial/ioss.h>
#endif

/** @name Compile-time limits @{ */
#define ZT_INPUT_CAP      4096       /**< Max chars in the on-screen input line.   */
#define ZT_LINEBUF_CAP    4096       /**< Max chars in a single log/render line.   */
#define ZT_READ_CHUNK     65536      /**< Largest single read() from serial/stdin. */
#define ZT_SNIPPET_MAX    200        /**< Lines read from the snippets file.       */
#define ZT_HISTORY_CAP    1000       /**< Command-history ring capacity.           */
#define ZT_FLUSH_DELAY_US 2000       /**< Stdout output buffer flush delay.        */
#define ZT_HUD_REFRESH_MS 500        /**< HUD repaint cadence.                     */
#define ZT_SCROLLBACK_CAP 10000      /**< Scrollback ring-buffer line count.       */
#define ZT_WATCH_MAX      8          /**< Max @c --watch patterns.                 */
#define ZT_MACRO_COUNT    12         /**< F1..F12.                                 */
#define ZT_SEARCH_CAP     128        /**< Max chars in a search query.             */
#define ZT_RECONNECT_MS   1000       /**< Reconnect-loop poll interval.            */
#define PATH_MAX_LEN      1024       /**< Max length for log path / device path.   */
#define ZT_BOOKMARK_MAX   64         /**< Max user-set scrollback bookmarks.       */
#define ZT_SPARK_HIST     32         /**< Throughput sparkline sample depth.       */
#define ZT_SPSC_CAP       (1u << 20) /**< Reader-thread SPSC ring (1 MiB).         */
#define ZT_VERSION        "1.7.0"
#define ZT_SGR_PARAM_CAP  64 /**< Max CSI param/intermediate bytes buffered. */
/** @} */

/** @name Device-RX SGR-only filter (ADR-0009) @{ */
/** Bounded CSI parser state for the device-RX SGR filter. Lives in
 *  @ref zt_ctx::proto so a sequence split across read() chunks resumes
 *  correctly. NONE is the zero-init default. See INVARIANTS §6. */
typedef enum { ZT_SGR_NONE = 0, ZT_SGR_ESC, ZT_SGR_CSI } zt_sgr_state;

typedef struct {
    zt_sgr_state  state;                 /**< NONE / ESC seen / in CSI.        */
    unsigned char buf[ZT_SGR_PARAM_CAP]; /**< CSI params+intermediates only.   */
    size_t        len;                   /**< Bytes used in @c buf.            */
} zt_sgr_parser;

/** Parser of the full-screen filter (ADR-0011, proto/screen_filter.c). */
typedef struct {
    int           state;
    unsigned char buf[ZT_SGR_PARAM_CAP]; /**< CSI parameters.                  */
    size_t        len;
    unsigned      count;   /**< Length of a swallowed string.    */
    unsigned char ubuf[4]; /**< Unfinished UTF-8 character.      */
    unsigned char ulen, uneed;
    bool          alt; /**< The device is on the alternate screen. */
} zt_screen_parser;
/** Most bytes screen_filter() makes out of @p n. */
#define ZT_SCREEN_OUT_CAP(n) ((n) * 12 + 96)

/** Disposition @ref sgr_feed returns for one device byte. */
typedef enum {
    ZT_SGR_ACT_HOLD,     /**< Byte consumed mid-sequence; render nothing.      */
    ZT_SGR_ACT_EMIT_SGR, /**< A complete allowed SGR is in out[]; emit it.     */
    ZT_SGR_ACT_INERT,    /**< Render out[] as inert caret-notation text.       */
    ZT_SGR_ACT_REPROCESS /**< Render out[] inert, then re-feed the byte.       */
} zt_sgr_act;
/** @} */

/** @brief Logical frame modes for the @ref framing module.
 *
 * When not @c ZT_FRAME_RAW, the framing decoder groups bytes into frames and
 * renders one scrollback entry per frame (with optional CRC check). */
typedef enum {
    ZT_FRAME_RAW    = 0, /**< No framing — line-based raw text mode (default). */
    ZT_FRAME_COBS   = 1, /**< Consistent-Overhead Byte Stuffing (RFC-esque).   */
    ZT_FRAME_SLIP   = 2, /**< RFC 1055 SLIP (0xC0 terminator + escape).        */
    ZT_FRAME_HDLC   = 3, /**< HDLC-ish (0x7E flag + 0x7D escape, no bit stuf). */
    ZT_FRAME_LENPFX = 4, /**< <len16 LE><payload> length-prefixed frames.      */
    ZT_FRAME__COUNT
} zt_frame_mode;

/** @brief CRC algorithms available via @c --crc / @c Ctrl+A C. */
typedef enum {
    ZT_CRC_NONE  = 0,
    ZT_CRC_CCITT = 1, /**< CRC-16-CCITT-FALSE (poly 0x1021, init 0xFFFF).      */
    ZT_CRC_IBM   = 2, /**< CRC-16-IBM / Modbus (poly 0xA001 reflected).        */
    ZT_CRC_CRC32 = 3, /**< CRC-32 (poly 0xEDB88320 reflected, a.k.a. PKZIP).   */
    ZT_CRC__COUNT
} zt_crc_mode;

/** What a piece of UI text means. Drawing code names one of these and theme.c
 *  decides how it looks (INVARIANTS §6). */
typedef enum {
    ZT_ROLE_TEXT = 0, /**< The terminal's own foreground.                       */
    ZT_ROLE_STRONG,   /**< Names and titles.                                    */
    ZT_ROLE_MUTED,    /**< Labels, timestamps, hints.                           */
    ZT_ROLE_FAINT,    /**< Rules and borders only, too low-contrast for words.  */
    ZT_ROLE_ACCENT,   /**< Keys, prompt, sparkline.                             */
    ZT_ROLE_OK,
    ZT_ROLE_WARN,
    ZT_ROLE_ERR,
    ZT_ROLE__COUNT
} zt_role;

/** Colours the terminal can show. */
typedef enum {
    ZT_DEPTH_256 = 0, /**< Default: safe nearly everywhere.                     */
    ZT_DEPTH_TRUE,
    ZT_DEPTH_16,
    ZT_DEPTH_NONE, /**< Bold, dim and reverse only.                          */
    ZT_DEPTH__COUNT
} zt_depth;

/** The operator's choice (--theme, profile, settings). Mono uses no colour at all,
 *  only bold, dim and reverse. */
typedef enum {
    ZT_THEME_DARK = 0,
    ZT_THEME_LIGHT,
    ZT_THEME_MONO,
    ZT_THEME__COUNT,
} zt_theme;

/** What the operator asked of an output line (DTR or RTS). */
typedef enum { ZT_LINE_KEEP = 0, ZT_LINE_ON, ZT_LINE_OFF } zt_line_want;

/** @brief Log file format. */
typedef enum {
    ZT_LOG_TEXT = 0, /**< Line-prefixed human-readable (default).                */
    ZT_LOG_JSON = 1, /**< NDJSON/JSONL stream: one JSON object per line.         */
    ZT_LOG_RAW  = 2, /**< Raw byte capture (splice(2) fast path when possible). */
    ZT_LOG__COUNT,
    ZT_LOG_CANDUMP /**< CAN frames as `candump -l`; only with --can. */
} zt_log_format;

/** @brief Line-ending translation modes for `--map-out` / `--map-in`.
 *
 * Some firmware expects bare CR, others bare LF, others CRLF. Rather
 * than force the user to retype with `Ctrl+V <CR>` tricks, zyterm can
 * translate end-of-line bytes on the wire. Mappings are direction-
 * independent: the same enum value picks both an outgoing and an
 * incoming rewrite, applied symmetrically.
 *
 * | mode             | outgoing (typed → device) | incoming (device → screen) |
 * |------------------|---------------------------|----------------------------|
 * | NONE             | passthrough                | passthrough                |
 * | CR               | LF → CR                    | CR → LF                    |
 * | LF               | CR → LF                    | LF → CR                    |
 * | CRLF             | LF → CRLF, lone CR → CRLF  | CRLF → LF                  |
 * | CR_CRLF          | CR → CRLF                  | CRLF → CR                  |
 * | LF_CRLF          | LF → CRLF                  | CRLF → LF                  |
 *
 * State is per-direction (a one-byte "saw_cr" latch) so multi-byte
 * sequences split across read() boundaries still round-trip correctly. */
typedef enum {
    ZT_EOL_NONE    = 0,
    ZT_EOL_CR      = 1,
    ZT_EOL_LF      = 2,
    ZT_EOL_CRLF    = 3,
    ZT_EOL_CR_CRLF = 4,
    ZT_EOL_LF_CRLF = 5,
    ZT_EOL__COUNT
} zt_eol_map;

/** @brief Per-direction state for the line-ending translator.
 *  @c saw_cr is set when the previous input byte was a CR and the
 *  active mode coalesces CRLF pairs. */
typedef struct {
    uint8_t saw_cr;
} zt_eol_state;

/* ---------------------------- global (signal-safe) state ------------------ */
extern volatile sig_atomic_t zt_g_quit;  /**< Set by SIGINT/TERM/HUP/QUIT. */
extern volatile sig_atomic_t zt_g_winch; /**< Set by SIGWINCH.             */

extern struct termios        zt_g_orig_stdin;
extern int                   zt_g_orig_stdin_fl;
extern bool                  zt_g_stdin_saved;
extern bool                  zt_g_ui_active;
/** Non-zero when zyterm is running embedded inside the zy shell.
 *  Used to suppress process-terminating behaviour (alarm, _exit)
 *  that would also kill the host shell. */
extern bool zt_g_embedded;

/* Embed bail-out hook \u2014 see the matching definitions in core.c.
 * The host arms the jump buffer with sigsetjmp() before calling
 * zyterm_main(); fatal paths siglongjmp() back to it so the host
 * shell survives. Disarm with zt_embed_disarm() on a normal return. */
#include <setjmp.h>
extern sigjmp_buf zt_g_embed_jmp;
extern bool       zt_g_embed_jmp_armed;
void              zt_embed_disarm(void);

/** Decoder state of --itm. */
typedef struct {
    bool     on;
    bool     chain;  /**< In a packet that goes on while bit 7 is set. */
    bool     wanted; /**< The data being read is from our port. */
    bool     text;   /**< Some text arrived. */
    uint8_t  port, page;
    uint8_t  left;  /**< Data bytes still to come. */
    uint8_t  zeros; /**< Zero bytes in a row, for synchronisation. */
    unsigned lost, others;
} zt_itm;

/**
 * @struct zt_ctx
 * @brief  Master runtime context passed to every subsystem.
 *
 * All fields are owned by the process; most are mutated only by the main
 * thread (zyterm uses a high-priority reader thread for serial I/O).
 * Signal handlers only touch the `g_*` globals above.
 */
typedef struct zt_ctx {
    struct {
        const char *device; /**< Serial device path, e.g. `/dev/ttyUSB0`. */
        unsigned    baud;   /**< Baud rate in bps.                        */
        int         fd;     /**< Serial FD, or -1 when disconnected.      */

        int         data_bits; /**< 5..8.                                    */
        char        parity;    /**< 'n' | 'e' | 'o'.                         */
        int         stop_bits; /**< 1 | 2.                                   */
        int         flow;      /**< 0=none, 1=rtscts, 2=xonxoff.             */

        /* Output lines set by the operator (--dtr, --rts, Ctrl+A w), applied
         * again after every reopen. Zero leaves the driver's choice alone. */
        zt_line_want dtr, rts;

        /* RS-485 (--rs485). Flags are SER_RS485_* from <linux/serial.h>. */
        bool          rs485;
        uint32_t      rs485_flags;
        uint32_t      rs485_before_ms, rs485_after_ms; /**< RTS delays.      */
        bool          rs485_saved;    /**< rs485_prev holds the old settings. */
        unsigned char rs485_prev[32]; /**< struct serial_rs485 found at open. */
        bool          reconnect;

        /* Tier 1 — port discovery (USB hot-plug, --port-glob, --match-vid-pid).
         * When set, reconnect_attempt() will re-resolve the device path on every
         * retry so a re-enumerated USB-serial adapter (USB0 → USB1 after replug)
         * is found again. The originally-selected device path is held in
         * @c device; the discovery hints survive across reconnects. */
        const char *port_glob; /**< e.g. "/dev/ttyUSB*", NULL = off.         */
        uint16_t    match_vid; /**< USB vendor id (0 = any / off).           */
        uint16_t    match_pid; /**< USB product id (0 = any / off).          */

        /* Tier 1 — TCP / telnet / RFC 2217 transport (--device tcp://host:port).
         * When @c is_socket is true, the fd is a connected stream socket and
         * tty-only ioctls (TIOCGICOUNT, TIOCMGET, tcsendbreak, custom baud)
         * silently no-op. @c telnet enables IAC escaping/stripping. */
        bool    is_socket;
        bool    telnet;       /**< TX 0xFF→0xFF 0xFF; strip RX IAC seq.    */
        uint8_t telnet_rx_st; /**< Telnet RX parser state (see transport.c).*/

        /* Tier 1 — line-state & kernel counters */
        unsigned        kern_frame_err;   /**< TIOCGICOUNT frame.                       */
        unsigned        kern_overrun_err; /**< TIOCGICOUNT overrun.                     */
        unsigned        kern_parity_err;  /**< TIOCGICOUNT parity.                      */
        unsigned        kern_brk;         /**< TIOCGICOUNT brk.                         */
        unsigned        kern_buf_overrun; /**< TIOCGICOUNT buf_overrun.                 */
        bool            kern_baselined;   /**< Counters above hold a post-open sample.  */
        unsigned        modem_lines;      /**< TIOCMGET mask (DCD/DTR/DSR/CTS/RI/RTS).  */
        struct timespec t_last_stats;     /**< Last TIOCGICOUNT poll time.              */

        /* Tier 1 — SPSC reader thread */
        bool  spsc_enabled;      /**< Reader thread is on.                     */
        int   spsc_wake_pipe[2]; /**< Main wakes via eventfd-ish pipe.         */
        void *spsc_impl;         /**< Opaque — defined in rx_thread.c.         */
        /* Bytes the --threaded worker dropped because the ring was full (reader
         * behind). Written by the worker (relaxed atomic), read by the main
         * thread for the HUD/metrics; spsc_dropped_seen is the main-thread
         * high-water mark used to flash only on a new drop. */
        _Atomic unsigned long long spsc_dropped;
        unsigned long long         spsc_dropped_seen;
    } serial;

    struct {
        int             rows, cols; /**< Current terminal size.                   */
        unsigned char   input_buf[ZT_INPUT_CAP]; /**< Editable input line bytes.      */
        size_t          input_len; /**< Valid length in @ref input_buf.          */
        size_t          sent_len;  /**< Prefix already committed to the device.  */
        size_t          cursor;    /**< Offset from @c sent_len into unsent.     */

        char           *hist[ZT_HISTORY_CAP];
        int             hist_count;
        int             hist_head;
        int             hist_view; /**< 0 = live edit, else back-step.           */

        bool            command_mode;
        bool            ui_dirty;
        char            flash[96];
        struct timespec flash_until;

        /* A paste, from ESC[200~ to ESC[201~. See paste_* in loop/input.c. */
        unsigned char *paste;
        size_t         paste_len, paste_cap;
        bool           pasting, paste_big;

        bool           full;  /**< Full-screen mode: the device owns the
                                   screen, zyterm draws nothing.       */
        bool full_start;      /**< --fullscreen.                      */
        bool full_prefix;     /**< Ctrl+A was pressed in that mode.    */
        bool popup_active;    /**< Command popup or dialog on-screen.       */
        bool disconnected;    /**< Reconnect popup is owning the screen —
                                    handle_cmd_key gates side-effecting
                                    keys behind this. */
        bool never_connected; /**< Cold start: the device was absent
                                   at launch and we have not opened a
                                   link yet. Flips the reconnect popup
                                   + HUD wording from "interrupted /
                                   reconnected" to "waiting / connected"
                                   and suppresses the spurious DISCONNECT
                                   hook on boot. Cleared on first open. */
        bool keybind_visible; /**< Ctrl+A k/? help popup on screen;
                                   ANY key but a page key dismisses it via the
                                   transient-overlay check at the top
                                   of handle_stdin_chunk. */

        /* open dialog: page shown, number of pages, and the box it covers
         * (height 0 once something else was painted over it) */
        int dialog_page, dialog_pages;
        int dialog_top, dialog_left, dialog_h, dialog_w;

        /* Tier 4 — settings menu (minicom-style) */
        bool     settings_mode; /**< Settings dialog is on-screen.            */
        int      settings_page; /**< 0=serial, 1=screen, 2=kbd, 3=logging.   */

        bool     lines_mode;  /**< DTR/RTS dialog (Ctrl+A w) is on-screen.     */
        unsigned lines_drawn; /**< Line states that dialog last showed.        */

        /* scrollback search */
        bool   search_mode;
        char   search_buf[ZT_SEARCH_CAP];
        size_t search_len;
        int    search_hits;
        int    search_current;
        int    search_line; /**< Last hit as 1 + line_from_bottom; 0 = none.   */
        bool   search_nav;  /**< On a hit: n/N move between hits, even when the
                                 hit is so new that nothing is scrolled back. */

        /* Unfinished escape sequence at the end of the last stdin read. */
        unsigned char key_pend[32];
        size_t        key_pend_len;

        /* bookmark list overlay (Ctrl+A [) */
        bool bookmark_mode;
        int  bookmark_num; /**< Digits typed so far.                      */

        /* The finder (Ctrl+A .) and the snippets it offers. The text shares the
         * name's allocation. */
        struct {
            char *name, *text;
        } snip[ZT_SNIPPET_MAX];
        int    snip_count;
        bool   fuzzy_mode;
        char   fuzzy_buf[ZT_SEARCH_CAP];
        size_t fuzzy_len;
        int    fuzzy_selected;

        /* log rename mini-input */
        bool   rename_mode;
        char   rename_buf[PATH_MAX_LEN];
        size_t rename_len;

        /* mouse */
        bool mouse_tracking; /**< Drag-motion (?1002h) toggle.             */
        bool sb_dragging;

        /* in-app text selection */
        bool sel_active;      /**< A selection currently exists.            */
        bool sel_dragging;    /**< Left button held + dragging.             */
        int  sel_anchor_line; /**< line_from_bottom where drag started.    */
        int  sel_anchor_col;  /**< 1-based codepoint col where drag start. */
        int  sel_end_line;    /**< line_from_bottom of current cursor.     */
        int  sel_end_col;     /**< 1-based codepoint col of current cursor.*/

        /* scrollback view state */
        int      sb_offset; /**< 0 = live view, >0 = scrolled back.       */
        bool     sb_redraw; /**< Deferred scrollback repaint pending.      */

        zt_theme theme;
        zt_depth term_depth; /**< What the terminal can show.               */
        zt_depth depth;      /**< What we use: NONE with the mono theme.    */

        /* Tier 1 — throughput sparkline */
        uint64_t rx_bps_hist[ZT_SPARK_HIST];
        int      rx_bps_head;
        double   rx_bps;
        uint64_t rx_bytes_last;
    } tui;

    struct {
        int           fd;                     /**< Log-file FD, or -1 when no active log.   */
        const char   *path;                   /**< Log file path.                           */
        char          path_buf[PATH_MAX_LEN]; /**< Backs path for auto-named / renamed logs. */
        zt_log_format format;                 /**< Log format (text, JSON, raw).            */
        uint64_t      bytes;
        uint64_t      max_bytes; /**< 0 = no rotation.                         */

        unsigned char line[ZT_LINEBUF_CAP];
        size_t        line_len;
        bool          line_start;

        unsigned      hex_col;
        bool          hex_mode;
        unsigned char hex_row[16]; /**< Accumulator for current hex dump row.   */
        unsigned      hex_row_len; /**< Valid bytes in hex_row (0..16).          */
        uint64_t      hex_offset;  /**< Running byte offset for hex dump addr.  */

        /* scrollback ring buffer */
        char **sb_lines;
        int    sb_count;
        int    sb_head;

        char  *watch[ZT_WATCH_MAX];
        int    watch_count;
        bool   watch_beep;

        /* Tier 3 — bookmarks */
        int   bookmarks[ZT_BOOKMARK_MAX]; /**< Scrollback offsets.             */
        char *bookmark_notes[ZT_BOOKMARK_MAX];
        int   bookmark_count;

        /* Tier 3 — log-level volume */
        bool mute_dbg;
        bool mute_inf;

        /* asciinema cast v2 recording (--rec) */
        const char *rec_path;

        /* --pcapng, see log/pcapng.c */
        int  pcap_fd; /**< Valid while pcap_on. */
        bool pcap_on;
    } log;

    struct {
        /* Tier 3 — metrics */
        int   metrics_fd; /**< Unix listening socket (-1 = off).        */
        char *metrics_path;

        /* Tier 3 — HTTP/SSE/WS bridge */
        int   http_fd; /**< TCP listening socket (-1 = off).         */
        int   http_port;
        void *http_impl;    /**< Opaque — defined in http.c.              */
        char *http_webroot; /**< User static-files dir ('\0' = built-in). */
        bool  http_cors;    /**< Emit permissive CORS headers.            */
        char *http_token;   /**< Bearer token gating POST /tx (NULL=off).  */

        /* Tier 3 — session (detach/attach) */
        int   session_fd; /**< Unix socket (for --detach host).         */
        char *session_name;
        bool  background; /**< This process is a background session.        */
        bool  has_viewer; /**< A terminal shows it: fds 0 to 2 are that one. */
        int   viewer_fd;  /**< Socket to the viewer process.                */
        int   ready_fd;   /**< --headless: tell the starter that we run.    */
    } net;

    struct {
        /* Tier 2 — framing + CRC */
        zt_frame_mode mode;
        unsigned char buf[ZT_LINEBUF_CAP];
        size_t        len;
        bool          escape; /**< SLIP/HDLC escape state.                  */
        uint32_t      rx_count;
        uint32_t      crc_err;

        /* Per-decoder accumulator state. Previously these lived in
         * file-static variables inside framing.c, which meant
         * (a) framing_reset() couldn't clear them on mode change, and
         * (b) the multi-pane code shared the same static storage across
         * panes, blending frames between devices. Hosting them in
         * @c proto keeps each session self-contained and cleanly
         * reset-able. */
        size_t        cobs_pending;  /**< Raw bytes buffered before 0x00 delimiter. */
        unsigned char len16_lenb[2]; /**< Two-byte little-endian length header.    */
        int           len16_have;    /**< 0/1/2 bytes of length header consumed.   */
        size_t        len16_need;    /**< Decoded payload length to collect.       */
        size_t        len16_skip;    /**< Payload bytes of an oversize frame left
                                          to discard.                              */

        zt_crc_mode crc_mode;
        bool        crc_append; /**< Auto-append CRC to TX frames.            */

        /* Tier 2 — device-RX SGR-only filter (ADR-0009). When on (default),
         * only well-formed SGR (CSI … m, params 0-9 ; :) reaches the
         * terminal; every other escape is neutralized to caret notation.
         * Off → strict default-deny (all escapes neutralized). @c passthrough
         * wins over this. */
        bool             sgr_passthrough; /**< SGR-filter mode (default ON).      */
        zt_sgr_parser    sgr;             /**< Bounded CSI parser, cross-chunk.   */
        zt_screen_parser screen;          /**< Full-screen filter, cross-chunk.   */
        bool             sgr_in_line;     /**< Device SGR emitted on the current
                                               line → append \033[0m at flush.    */

        /* Tier 2 — KGDB / raw passthrough */
        bool passthrough;     /**< Disable all line-editing + rendering.    */
        int  passthrough_esc; /**< "~." exit-parser state (0=line start,
                                   1=saw '~', 2=mid-line). Lives in ctx so it
                                   resets per embedded run instead of bleeding
                                   across as a function-static (Phase 7). */

        /* Tier 4 — clipboard (OSC 52) */
        bool   osc52_enabled;

        bool   local_echo;
        bool   color_on;
        bool   show_ts;
        bool   tx_ts;
        bool   tx_line_start;

        bool   tab_echo; /**< Capturing device completion echo.        */
        size_t tab_skip;

        /* UTF-8 continuation bytes still expected on the neutralized RX path,
         * so emit_inert_byte() can pass real multibyte sequences while still
         * neutralizing standalone C1 controls (0x80-0x9F) that would otherwise
         * drive a C1-honoring terminal — ZT-041 / INVARIANTS §6. */
        unsigned utf8_cont;
        /* The sequence is held here until it is complete and proven valid, so
         * neither an overlong form nor an encoded C1 control (U+0080-U+009F,
         * e.g. C2 9B = CSI) reaches the terminal (ZT-056). */
        unsigned char utf8_buf[4];
        unsigned      utf8_len;

        /* Tier 1 — line-ending translation (--map-out / --map-in). */
        zt_eol_map     map_out;
        zt_eol_map     map_in;
        zt_eol_state   eol_state_out;
        zt_eol_state   eol_state_in;

        int            pace_line_ms, pace_char_ms; /**< --pace, for text and pastes. */
        zt_itm         itm;      /**< --itm. See proto/itm.c.                */
        struct zt_can *can;      /**< --can, or NULL. See proto/can.c.       */
        bool           can_view; /**< The list of IDs is open (Ctrl+A i).    */
    } proto;

    struct {
        /* Tier 2 — filter subprocess */
        int   filter_stdin_fd;  /**< We write RX bytes here.                  */
        int   filter_stdout_fd; /**< We read transformed bytes back.          */
        int   filter_pid;       /**< Child PID; 0 when not active.            */
        char *filter_cmd;       /**< Shell cmdline e.g. "jq .".               */
        char *macros[ZT_MACRO_COUNT];

        /* config hot-reload (--profile + inotify); see ext/profile_watch.c */
        const char *profile_name;
        /* Settings that load by themselves; see ext/profile.c */
        bool               settings_auto;      /**< Off with --no-config or --profile. */
        char               settings_file[200]; /**< The file in use, or "".            */
        unsigned long long fixed_keys;         /**< Keys set by a flag.                */
        int                cli_watches;        /**< The first ones come from --watch.  */
        zt_theme           base_theme;         /**< What every port gets.              */
        bool               base_osc52, base_history;
        /* History on disk; see ext/history.c */
        bool history_on, history_failed;
        int  history_lines;          /**< In the file.                       */
        char history_file[PATH_MAX]; /**< "" until the port is known.        */
        int  profile_inotify_fd;
        int  profile_inotify_wd;
        /* Pending reload: set by an inotify event, run once the file is quiet. */
        char            profile_basename[256];
        struct timespec profile_event_at;
        bool            profile_reload_pending;
        /* Without inotify: the file as last seen. */
        struct timespec    profile_mtime;
        unsigned long long profile_ino;

        /* event hooks (--on-match / --on-connect / --on-disconnect).
         * Opaque to ctx consumers; managed entirely by ext/hooks.c. */
        void              *hooks;

        struct zt_extract *extract; /**< --extract, or NULL. See ext/extract.c. */

        /* --script / Ctrl+A z, ext/script.c */
        struct zt_script *script;        /**< The running one, or NULL.         */
        int               script_rc;     /**< Exit status of the last one.      */
        char              script_at[64]; /**< "file:line" for the status bar.  */
    } ext;

    struct {
        /* File transfer (proto/xmodem.c fills it in, the loop shows it) */
        bool          active;
        bool          sending;
        bool          cancel;      /**< The operator pressed Esc.             */
        char          name[128];   /**< File being transferred.               */
        char          err[200];    /**< Why the last transfer failed, or "".  */
        uint64_t      done, total; /**< Bytes; total 0 = not known.           */
        int           files;       /**< Finished files of a YMODEM batch.     */
        bool          text;        /**< Sending text: the screen stays as it is. */
        unsigned      lines;       /**< Text lines sent so far.               */
        unsigned char buf[2048];   /**< Read from the port, not used yet.     */
        size_t        pos, len;
        /* The prompt that starts one (Ctrl+A u / U): 1 path, 2 protocol. */
        int  ask;
        char path[PATH_MAX_LEN];
        bool ask_script; /**< The prompt asks for a script to run.        */
    } xfer;

    struct {
        /* Global stats, times and control */
        uint64_t        rx_bytes, tx_bytes, rx_lines;
        struct timespec t_start, t_last_hud, t_last_paint;
        bool            paused;
        bool            reconnect;

        /* replay-from-file mode */
        const char *replay_path;
        double      replay_speed;

        /* Dependency-inversion sinks, set once by the loop layer via
         * loop_wire_sinks() (src/loop/send.c). They let lower-layer modules
         * (proto framing/macros/passthrough, ext hooks, net session/http)
         * deliver a decoded RX line or inject device TX WITHOUT naming the
         * loop/render symbols that implement them — so the module dependency
         * chain stays acyclic and compiler-checkable (INVARIANTS §8). NULL
         * until wired; the loop wires them before any subsystem runs. */
        void (*rx_sink)(struct zt_ctx *c, const unsigned char *buf, size_t n);
        void (*tx_direct)(struct zt_ctx *c, const unsigned char *buf, size_t n);
        void (*tx_trickle)(struct zt_ctx *c, const unsigned char *buf, size_t n);
        /* Per-completed-line event dispatch (wired to hooks_on_line) so the
         * render pipeline fires ext-layer hooks without naming them; and the
         * local-input notifier (wired to http_notify_input) so the tui tells
         * the net bridge about typing without an up-call. NULL until wired. */
        void (*line_hook)(struct zt_ctx *c, const unsigned char *line, size_t len);
        void (*input_notify)(struct zt_ctx *c);
        /* End-of-frame: flush the assembling line so each decoded frame is its
         * own scrollback entry (wired to render_end_line). */
        void (*rx_frame_end)(struct zt_ctx *c);
        /* Wait inside a file transfer: poll @p p while the keyboard, screen and
         * services stay served. >0 ready, 0 nothing for @p ms, -1 cancelled. */
        int (*io_wait)(struct zt_ctx *c, struct pollfd *p, size_t n, int ms);
        /* Send a file for a script; proto as in zt_xfer_proto. 0, or -1 and xfer.err. */
        int (*send_file)(struct zt_ctx *c, int proto, const char *path);
    } core;
} zt_ctx;

/* Screen geometry. Row 1 is the status bar, then a thin rule when there is room
 * for one, then the output, then the input bar on the last row. Everything that
 * maps between rows and lines must use these two. */
#define ZT_RULE_MIN_ROWS 12

/** First (1-based) screen row of the output area. */
static inline int zt_body_top(const zt_ctx *c) {
    return c->tui.rows >= ZT_RULE_MIN_ROWS ? 3 : 2;
}
/** Number of rows in the output area, at least 1. */
static inline int zt_body_rows(const zt_ctx *c) {
    int n = c->tui.rows - zt_body_top(c);
    return n > 0 ? n : 1;
}

/** Where to poll for keys: nowhere while a background session has no window. */
static inline int zt_keys_fd(const zt_ctx *c) {
    return c->net.background && !c->net.has_viewer ? -1 : 0;
}

#endif /* ZYTERM_ZT_CTX_H */
