/**
 * @file    serial.c
 * @brief   Serial-port setup, baud selection, and flow control.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/serial.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------ serial ----------------------------------- */

static speed_t baud_to_speed(unsigned b) {
    switch (b) {
    case 50: return B50;
    case 75: return B75;
    case 110: return B110;
    case 134: return B134;
    case 150: return B150;
    case 200: return B200;
    case 300: return B300;
    case 600: return B600;
    case 1200: return B1200;
    case 1800: return B1800;
    case 2400: return B2400;
    case 4800: return B4800;
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
#ifdef B460800
    case 460800: return B460800;
#endif
#ifdef B500000
    case 500000: return B500000;
#endif
#ifdef B576000
    case 576000: return B576000;
#endif
#ifdef B921600
    case 921600: return B921600;
#endif
#ifdef B1000000
    case 1000000: return B1000000;
#endif
#ifdef B1152000
    case 1152000: return B1152000;
#endif
#ifdef B1500000
    case 1500000: return B1500000;
#endif
#ifdef B2000000
    case 2000000: return B2000000;
#endif
#ifdef B2500000
    case 2500000: return B2500000;
#endif
#ifdef B3000000
    case 3000000: return B3000000;
#endif
#ifdef B3500000
    case 3500000: return B3500000;
#endif
#ifdef B4000000
    case 4000000: return B4000000;
#endif
    default: return (speed_t)-1;
    }
}

#if defined(__APPLE__)
static int      s_custom_fd; /* has speed s_custom, which termios can't express */
static unsigned s_custom;
#endif

int set_custom_baud(int fd, unsigned baud) {
#if defined(__linux__)
    struct termios2 t2;
    if (ioctl(fd, TCGETS2, &t2) < 0) return -1;
    t2.c_cflag &= ~(tcflag_t)CBAUD;
    t2.c_cflag |= BOTHER;
    t2.c_ispeed = baud;
    t2.c_ospeed = baud;
    return ioctl(fd, TCSETS2, &t2);
#elif defined(__APPLE__)
    struct termios t;
    speed_t        sp = (speed_t)baud;
    if (baud_to_speed(baud) == (speed_t)-1) { /* the driver forgets it with every tcsetattr() */
        if (ioctl(fd, IOSSIOSPEED, &sp) != 0) return -1;
        s_custom_fd = fd;
        s_custom    = baud;
        return 0;
    }
    s_custom = 0;
    if (tcgetattr(fd, &t) != 0 || cfsetspeed(&t, sp) != 0) return -1;
    return tcsetattr(fd, TCSANOW, &t);
#else
    (void)fd;
    (void)baud;
    errno = ENOSYS;
    return -1;
#endif
}

/* True when a failed initial open()/connect should be treated as "the device
 * just isn't here yet" rather than a hard configuration error. This is the
 * same policy the hot-unplug reconnect loop already applies at runtime, lifted
 * to the cold-start path: launching with the cable unplugged (or a tcp:// peer
 * that hasn't come up) parks in the wait-for-device UI instead of dying.
 *
 * Deliberately NOT transient: EACCES (permission — typically a permanent
 * dialout-group problem the user must fix, so we surface it) and ENOTTY /
 * everything else (a real misconfiguration like pointing at a regular file). */
bool serial_open_err_transient(int err) {
    switch (err) {
    /* local tty: device node absent or no hardware behind it */
    case ENOENT: /* /dev node not created — USB adapter unplugged   */
    case ENXIO:  /* node exists, nothing answering behind it        */
    case ENODEV: /* driver/device went away                         */
    /* tcp:// / telnet:// / rfc2217:// peer not reachable yet */
    case ECONNREFUSED:
    case ETIMEDOUT:
    case EHOSTUNREACH:
    case ENETUNREACH:
    case ECONNRESET:
    case EHOSTDOWN:
    case ENETDOWN: return true;
    default: return false;
    }
}

/* Set the 8N1-style character format bits in @p t. */
static void set_char_format(struct termios *t, int data_bits, char parity, int stop_bits) {
    t->c_cflag &= ~(tcflag_t)(CSIZE | PARENB | PARODD | CSTOPB);
    switch (data_bits) {
    case 5: t->c_cflag |= CS5; break;
    case 6: t->c_cflag |= CS6; break;
    case 7: t->c_cflag |= CS7; break;
    default: t->c_cflag |= CS8; break;
    }
    if (parity == 'e' || parity == 'E')
        t->c_cflag |= PARENB;
    else if (parity == 'o' || parity == 'O')
        t->c_cflag |= PARENB | PARODD;
    if (stop_bits == 2) t->c_cflag |= CSTOPB;
}

static void set_flow(struct termios *t, int flow) {
    t->c_cflag &= ~(tcflag_t)CRTSCTS;
    t->c_iflag &= ~(tcflag_t)(IXON | IXOFF | IXANY);
    if (flow == 1) t->c_cflag |= CRTSCTS;
    if (flow == 2) t->c_iflag |= IXON | IXOFF;
}

/* Put an open tty into raw mode with the requested line settings. Returns NULL
 * on success, else the name of the step that failed with errno set. */
static const char *configure_tty(int fd, unsigned baud, int data_bits, char parity,
                                 int stop_bits, int flow) {
    struct termios t;
    if (tcgetattr(fd, &t) < 0) return "tcgetattr";
    t.c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL);
    t.c_oflag &= ~(tcflag_t)OPOST;
    t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    set_char_format(&t, data_bits, parity, stop_bits);
    set_flow(&t, flow);
    t.c_cflag |= CREAD | CLOCAL;
    t.c_cc[VMIN]  = 0;
    t.c_cc[VTIME] = 0;

    speed_t sp    = baud_to_speed(baud);
    if (sp != (speed_t)-1) {
        cfsetispeed(&t, sp);
        cfsetospeed(&t, sp);
    }
    if (tcsetattr(fd, TCSANOW, &t) < 0) return "tcsetattr";
    if (sp == (speed_t)-1 && set_custom_baud(fd, baud) < 0) return "custom baud";
    return NULL;
}

static bool s_no_lock;

void        serial_use_lock(bool on) {
    s_no_lock = !on;
}

bool serial_lock_file_held(const char *dir, const char *path) {
    /* "/dev/pts/8" is LCK..pts_8 */
    const char *dev = strncmp(path, "/dev/", 5) ? path : path + 5;
    char        file[PATH_MAX], text[16] = {0};
    int         n = snprintf(file, sizeof file, "%s/LCK..%s", dir, dev);
    if (n < 0 || (size_t)n >= sizeof file) return false;
    for (char *p = file + strlen(dir) + 1; *p; p++)
        if (*p == '/') *p = '_';
    int fd = open(file, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    ssize_t got = read(fd, text, sizeof text - 1);
    close(fd);
    long pid = got > 0 ? strtol(text, NULL, 10) : 0;
    /* A crashed program leaves its file behind. */
    return pid > 0 && pid <= INT_MAX && (kill((pid_t)pid, 0) == 0 || errno == EPERM);
}

static bool lock_file_held(const char *path) {
    char real[PATH_MAX];
    if (s_no_lock) return false;
    return serial_lock_file_held("/var/lock", path) ||
           (realpath(path, real) && serial_lock_file_held("/var/lock", real));
}

int serial_lock(int fd, bool lock) {
    if (s_no_lock || fd < 0 || flock(fd, lock ? LOCK_EX | LOCK_NB : LOCK_UN) == 0) return 0;
    if (errno != EWOULDBLOCK) return 0; /* this system can't lock a port: go on without */
    errno = EBUSY;
    return -1;
}

/* Shared open path. Returns the fd, or -1 with errno set and, when @p stage is
 * non-NULL, the failing step. The fd never outlives a failure: zt_die()
 * siglongjmps when embedded, so a caller that died with it open would leak it
 * for the life of the host (ZT-047). */
static int open_tty(const char *path, unsigned baud, int data_bits, char parity, int stop_bits,
                    int flow, const char **stage) {
    if (lock_file_held(path)) { /* before open(), which can restart a board */
        if (stage) *stage = "lock";
        errno = EBUSY;
        return -1;
    }
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (stage) *stage = "open";
        return -1;
    }
    /* Before the settings: they belong to the port, so changing them would already
     * disturb the program that has it open. */
    const char *failed = !isatty(fd) ? "isatty"
                         : serial_lock(fd, true) < 0
                             ? "lock"
                             : configure_tty(fd, baud, data_bits, parity, stop_bits, flow);
    if (failed) {
        int e = errno;
        close(fd);
        errno = e;
        if (stage) *stage = failed;
        return -1;
    }
    (void)tcflush(fd, TCIOFLUSH);
    return fd;
}

int setup_serial(const char *path, unsigned baud, int data_bits, char parity, int stop_bits,
                 int flow) {
    /* Network transport: tcp:// telnet:// — return a connected socket fd; the
     * rest of zyterm uses poll/read/write which are fd-agnostic. Baud and
     * framing are ignored on a socket; RFC 2217 would negotiate them on-wire. */
    if (transport_is_url(path)) {
        int fd = transport_open(path, NULL);
        if (fd < 0) zt_die("zyterm: connect %s: %s", path, transport_last_error());
        return fd;
    }

    const char *stage = "open";
    int         fd    = open_tty(path, baud, data_bits, parity, stop_bits, flow, &stage);
    if (fd >= 0) return fd;
    if (!strcmp(stage, "lock"))
        zt_die("zyterm: %s is in use by another program (--no-lock opens it anyway)", path);
    if (!strcmp(stage, "open")) zt_die("zyterm: open(%s): %s", path, strerror(errno));
    if (!strcmp(stage, "isatty")) zt_die("zyterm: %s is not a TTY", path);
    if (!strcmp(stage, "custom baud"))
        zt_die("zyterm: custom baud %u: %s", baud, strerror(errno));
    zt_die("zyterm: %s: %s", stage, strerror(errno));
}

static int apply_settings(int fd, struct termios *t) {
#if defined(__APPLE__)
    if (s_custom && s_custom_fd == fd) {
        cfsetspeed(t, B9600); /* anything termios accepts */
        return tcsetattr(fd, TCSANOW, t) != 0 ? -1 : set_custom_baud(fd, s_custom);
    }
#endif
    return tcsetattr(fd, TCSANOW, t);
}

/* Apply flow control change on an already-open fd (runtime toggle). */
int apply_flow(int fd, int flow) {
    struct termios t;
    if (tcgetattr(fd, &t) < 0) return -1;
    set_flow(&t, flow);
    return apply_settings(fd, &t);
}

/* Apply data bits / parity / stop bits on an already-open fd (settings menu). */
int apply_char_format(int fd, int data_bits, char parity, int stop_bits) {
    struct termios t;
    if (tcgetattr(fd, &t) < 0) return -1;
    set_char_format(&t, data_bits, parity, stop_bits);
    return apply_settings(fd, &t);
}

/* Non-fatal reopen for reconnect path: returns -1 on failure. */
int try_reopen_serial(const char *path, unsigned baud, int data_bits, char parity,
                      int stop_bits, int flow) {
    if (transport_is_url(path)) return transport_open(path, NULL);
    return open_tty(path, baud, data_bits, parity, stop_bits, flow, NULL);
}
