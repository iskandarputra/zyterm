/**
 * @file    serial.h
 * @brief   Serial port setup, fast I/O paths, kernel UART counters, autobaud.
 *
 * Module: @c serial/. Wraps Linux/macOS-specific syscalls (termios2, BOTHER,
 * IOSSIOSPEED, TIOCGICOUNT, TIOCMGET) behind portable APIs.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_SERIAL_H_
#define ZYTERM_INTERNAL_SERIAL_H_

#include "core.h"

/* ── serial/serial.c ───────────────────────────────────────────────────── */
int set_custom_baud(int fd, unsigned baud);
/** True when a failed initial open()/connect (errno @c err) means "device not
 *  present yet" and the cold-start path should wait rather than abort. */
bool serial_open_err_transient(int err);
int  setup_serial(const char *path, unsigned baud, int data_bits, char parity, int stop_bits,
                  int flow);
int  apply_flow(int fd, int flow);
int  apply_char_format(int fd, int data_bits, char parity, int stop_bits);
/** Set (or clear) output line @p bit, TIOCM_DTR or TIOCM_RTS. */
int serial_set_line(int fd, int bit, bool on);
/** NULL if RTS is the operator's to set, else why the driver owns it. */
const char *serial_rts_owner(const zt_ctx *c);
/** Parse the --rs485 option list. Returns NULL, or the word it can't use. */
const char *rs485_parse(zt_ctx *c, const char *opts);
/** Apply --rs485, --dtr and --rts to the open port. Call after every (re)open.
 *  Returns 0, or -1 with the reason in @p err. Options the driver dropped are
 *  not an error: they are named in @p err with a return of 0. */
int serial_apply_lines(zt_ctx *c, char *err, size_t cap);
/** Put back the RS-485 settings found at the first open. */
void serial_restore_rs485(zt_ctx *c);
/** Should opening a port lock it against other programs that lock theirs (the
 *  default)? Without it two programs each get a part of the received data. */
void serial_use_lock(bool on);
/** Does a running program hold a lock file for @p path in @p dir? minicom and other
 *  older programs use those, normally in /var/lock, and ignore flock. */
bool serial_lock_file_held(const char *dir, const char *path);
/** Take or drop the lock. Returns -1 with errno EBUSY if another program has it. */
int serial_lock(int fd, bool lock);
int try_reopen_serial(const char *path, unsigned baud, int data_bits, char parity,
                      int stop_bits, int flow);

/* ── serial/tty_stats.c ────────────────────────────────────────────────── */
void        tty_stats_poll(zt_ctx *c);  /**< per HUD tick. */
void        tty_stats_flush(zt_ctx *c); /**< TCFLSH on reconnect. */
const char *tty_stats_modem_str(unsigned mask, char *buf, size_t cap);

/* ── serial/port_discover.c ────────────────────────────────────────────── */
/** Probe a TTY's USB ancestor in sysfs. Returns 1 if both @c vid and @c pid
 *  match (a zero argument means "any"), 0 if no match, -1 if the device has
 *  no USB ancestor (e.g. a real UART or a PTY). */
int port_match_vid_pid(const char *device_path, uint16_t vid, uint16_t pid);

/** A serial port and what its USB adapter says about itself. The texts come from
 *  the device; they hold printable ASCII only. */
typedef struct {
    char     path[256];
    char     product[64], maker[64], serial[64];
    char     socket[32]; /**< USB socket it is plugged into, e.g. "1-4.2".    */
    uint16_t vid, pid;   /**< 0 when it is not a USB adapter.                 */
    int      iface;      /**< USB interface number, -1 if unknown.            */
    bool     usable;     /**< This user may open it.                          */
} zt_port;

/** Fill @p out with the ports that exist, USB adapters first. Opens none of them:
 *  that can restart a board. Returns how many. */
int  port_list(zt_port *out, int max);
void port_describe(const char *path, zt_port *p);
/** "CP2102 USB to UART, Silicon Labs  #0001" */
const char *port_title(const zt_port *p, char *buf, size_t cap);
/** For tests: read another folder than /sys/class/tty and /dev. NULL resets. */
void port_set_roots(const char *sys, const char *dev);

/** Find the first device matching @c glob_pat (e.g. `/dev/ttyUSB*`) and,
 *  if @c vid is non-zero, the given USB vendor:product. Returns a malloc'd
 *  path the caller must free, or NULL when nothing matches. */
char *port_discover(const char *glob_pat, uint16_t vid, uint16_t pid);

/** Re-resolve @c c->serial.device using the current discovery hints
 *  (port_glob / match_vid / match_pid). Returns 1 if the path changed,
 *  0 if unchanged or no hints set, -1 on no-match. */
int port_rediscover(zt_ctx *c);

/* ── serial/transport.c ────────────────────────────────────────────────── */
/** True if @c device looks like a transport URL we handle natively. */
bool transport_is_url(const char *device);

/** Open a connected TCP socket for the URL. Sets @c *out_telnet to true
 *  when the scheme requires Telnet IAC escaping (telnet://). Returns the
 *  fd, or -1 on connect failure (errno set). zt_die() on bad URL. */
int transport_open(const char *url, bool *out_telnet);
/** The same without blocking, for the reconnect loop: the first call starts the
 *  attempt on a helper thread, later ones collect it. Returns the fd, or -1 with
 *  errno EINPROGRESS while it runs and the reason once it failed. */
int transport_open_async(const char *url);
/** Readable when transport_open_async() has a result, or -1 with no attempt running. */
int transport_async_fd(void);
/** Forget a running attempt. Its socket is closed if it still succeeds. */
void transport_async_drop(void);
/** Human-readable reason the last attempt failed. */
const char *transport_last_error(void);

/** Strip Telnet IAC sequences in-place from an incoming buffer.
 *  @c st carries the parser across read boundaries. Returns the number
 *  of bytes remaining after stripping. */
size_t telnet_rx_filter(uint8_t *state, unsigned char *buf, size_t n);

/** Escape outgoing 0xFF bytes by doubling them. Writes at most 2*n
 *  bytes into @c out. Returns bytes written. */
size_t telnet_tx_escape(const unsigned char *in, size_t n, unsigned char *out, size_t out_cap);

#endif /* ZYTERM_INTERNAL_SERIAL_H_ */
