/**
 * @file transport.c
 * @brief Network transports: tcp://, telnet://, rfc2217://
 *
 * Lets zyterm talk to a remote serial server (ser2net, esp-link, USB-IP,
 * SSH-tunneled tty) the same way it talks to a local /dev/ttyUSB0:
 *
 *   zyterm tcp://lab-pi.local:23000
 *   zyterm telnet://192.168.1.50:2000
 *   zyterm --baud 115200 rfc2217://server:2217   (NYI — see below)
 *
 * The trick is that zyterm's runtime already operates on @c c->serial.fd
 * via poll(2) / read(2) / write(2), all of which work on connected
 * sockets unchanged. So we only need to:
 *
 *   1. Detect URL-shaped device strings up front;
 *   2. Open a TCP socket (with sane keep-alive defaults) instead of open(2);
 *   3. Tell the rest of the code "this is a socket, skip TTY ioctls"
 *      via @c c->serial.is_socket; and
 *   4. For telnet:// only — escape outgoing 0xFF and strip incoming
 *      Telnet IAC sequences so a real telnet server doesn't get
 *      confused.
 *
 * RFC 2217 (Telnet COM-PORT-OPTION) carries baud/data-bits/parity over
 * the wire; that's a larger negotiation surface so it's deliberately
 * stubbed here with an actionable error. The hook points are in place
 * for a future pass to wire it.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/serial.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Upper bound on a single connect() attempt. A blocking connect to a
 * firewalled peer (SYNs silently dropped) would otherwise hang for the
 * whole kernel timeout (~127s), freezing the reconnect loop and the UI
 * (ZT-037, INVARIANTS §3). Bounded polling keeps the loop responsive;
 * a timed-out attempt returns ETIMEDOUT, which reconnect treats as a
 * transient error and retries. */
#define ZT_CONNECT_TIMEOUT_MS 2000

/* ── URL parsing ──────────────────────────────────────────────────────── */

bool transport_is_url(const char *device) {
    if (!device) return false;
    return strncmp(device, "tcp://", 6) == 0 || strncmp(device, "telnet://", 9) == 0 ||
           strncmp(device, "rfc2217://", 10) == 0;
}

/** Split a URL into scheme / host / port. Caller-owned char buffers. */
static int parse_url(const char *url, char *scheme, size_t scs, char *host, size_t hcs,
                     char *port, size_t pcs) {
    const char *colon = strstr(url, "://");
    if (!colon) return -1;
    size_t schl = (size_t)(colon - url);
    if (schl + 1 > scs) return -1;
    memcpy(scheme, url, schl);
    scheme[schl]     = '\0';

    const char *rest = colon + 3;
    /* Bracketed IPv6 literal: [fe80::1]:23 */
    if (*rest == '[') {
        const char *end = strchr(rest, ']');
        if (!end || end[1] != ':') return -1;
        size_t hl = (size_t)(end - rest - 1);
        if (hl + 1 > hcs) return -1;
        memcpy(host, rest + 1, hl);
        host[hl] = '\0';
        snprintf(port, pcs, "%s", end + 2);
        return 0;
    }
    const char *p = strrchr(rest, ':');
    if (!p) return -1;
    size_t hl = (size_t)(p - rest);
    if (hl == 0 || hl + 1 > hcs) return -1;
    memcpy(host, rest, hl);
    host[hl] = '\0';
    snprintf(port, pcs, "%s", p + 1);
    return 0;
}

/* ── socket open ──────────────────────────────────────────────────────── */

/* Why the last transport_open() failed. Every failure is returned, never fatal
 * here: the reconnect loop calls this too, and dying on a DNS hiccup there threw
 * away a live session that only had to wait (ZT-060). setup_serial() turns this
 * text into the fatal startup diagnostic. */
#define ERR_CAP 384
static char s_last_error[ERR_CAP];

const char *transport_last_error(void) {
    return s_last_error[0] ? s_last_error : strerror(errno);
}

__attribute__((format(printf, 3, 4))) static int fail(char why[ERR_CAP], int err,
                                                      const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, ERR_CAP, fmt, ap);
    va_end(ap);
    errno = err;
    return -1;
}

/* Wait for a non-blocking connect to finish, within ZT_CONNECT_TIMEOUT_MS
 * overall. A signal (SIGWINCH from a terminal resize) restarts the wait rather
 * than failing the attempt. Returns 0 or an errno value. */
static int wait_connected(int fd) {
    struct timespec t0, t;
    now(&t0);
    for (;;) {
        now(&t);
        int left = ZT_CONNECT_TIMEOUT_MS - (int)(ts_diff_sec(&t, &t0) * 1000.0);
        if (left <= 0) return ETIMEDOUT;
        struct pollfd pc = {.fd = fd, .events = POLLOUT};
        int           pr = zt_poll(&pc, 1, left);
        if (pr < 0) {
            if (errno == EINTR && !zt_g_quit) continue;
            return errno;
        }
        if (pr == 0) return ETIMEDOUT;
        int       soerr = 0;
        socklen_t slen  = sizeof soerr;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0) return errno;
        return soerr;
    }
}

/* Runs on the helper thread too: no zt_ctx, and nothing static. */
static int open_url(const char *url, char why[ERR_CAP]) {
    char scheme[16], host[256], port[16];
    why[0] = '\0';
    if (parse_url(url, scheme, sizeof scheme, host, sizeof host, port, sizeof port) < 0)
        return fail(why, EINVAL, "bad transport URL: %s (expected scheme://host:port)", url);

    if (!strcmp(scheme, "rfc2217"))
        return fail(why, EINVAL,
                    "rfc2217:// is not yet implemented; "
                    "for now use 'ser2net' in raw mode and connect with tcp://%s:%s",
                    host, port);

    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc            = getaddrinfo(host, port, &hints, &res);
    /* EAI_AGAIN (resolver unreachable) may clear up; anything else — unknown
     * host, bad service — is a configuration error the operator must see. */
    if (rc != 0)
        return fail(why, rc == EAI_AGAIN ? EHOSTUNREACH : EINVAL, "%s://%s:%s: %s", scheme,
                    host, port, gai_strerror(rc));

    int fd         = -1;
    int last_errno = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        /* Non-blocking connect (SOCK_NONBLOCK up front, not fcntl'd after)
         * so a dead/firewalled peer is bounded to ZT_CONNECT_TIMEOUT_MS
         * instead of the ~127s kernel timeout. The fd stays non-blocking,
         * which is what the caller expects anyway. ZT-037. */
        fd = zt_socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK,
                       ai->ai_protocol);
        if (fd < 0) {
            last_errno = errno;
            continue;
        }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0)
            break; /* immediate (e.g. loopback) */
        if (errno == EINPROGRESS) {
            last_errno = wait_connected(fd);
            if (last_errno == 0) break; /* connection established */
        } else {
            last_errno = errno;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);

    if (fd < 0) {
        errno = last_errno ? last_errno : ECONNREFUSED;
        return -1;
    }

    /* Sane defaults for an interactive serial bridge:
     *   - TCP_NODELAY: characters go out as the user types them
     *   - SO_KEEPALIVE: detect dead peers (lab-pi yanked from the wall)
     *   - O_NONBLOCK: matches what zyterm expects from setup_serial(). */
    int yes = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
    (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &yes, sizeof yes);

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    return fd;
}

int transport_open(const char *url, bool *out_telnet) {
    if (out_telnet) *out_telnet = strncmp(url, "telnet://", 9) == 0;
    return open_url(url, s_last_error);
}

/* ── the same on a helper thread ──────────────────────────────────────── */

/* One attempt. Main and the thread each hold a reference, and whoever lets go last
 * closes and frees everything, so main can walk away from a name lookup, which
 * cannot be cancelled. The fields are written before the byte goes into the pipe
 * and read after it came out. */
typedef struct {
    atomic_int refs;
    int        done[2];
    int        fd, err;
    char       why[ERR_CAP];
    char       url[];
} attempt;

static attempt *s_attempt;

static void     attempt_release(attempt *a) {
    if (atomic_fetch_sub(&a->refs, 1) != 1) return;
    if (a->fd >= 0) close(a->fd);
    close(a->done[0]);
    close(a->done[1]);
    free(a);
}

static void *attempt_main(void *arg) {
    attempt *a = arg;
    a->fd      = open_url(a->url, a->why);
    a->err     = a->fd < 0 ? errno : 0;
    while (write(a->done[1], "", 1) < 0 && errno == EINTR) {}
    attempt_release(a);
    return NULL;
}

static int attempt_start(const char *url) {
    size_t   n = strlen(url) + 1;
    attempt *a = calloc(1, sizeof *a + n);
    if (!a) return -1;
    memcpy(a->url, url, n);
    a->fd = -1;
    atomic_init(&a->refs, 2);
    if (zt_pipe2(a->done, O_CLOEXEC) != 0) {
        free(a);
        return -1;
    }
    pthread_t      t;
    pthread_attr_t at;
    sigset_t       saved;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    zt_thread_sigmask_begin(&saved);
    int rc = pthread_create(&t, &at, attempt_main, a);
    zt_thread_sigmask_end(&saved);
    pthread_attr_destroy(&at);
    if (rc != 0) {
        atomic_store(&a->refs, 1);
        attempt_release(a);
        errno = rc;
        return -1;
    }
    s_attempt = a;
    return 0;
}

int transport_async_fd(void) {
    return s_attempt ? s_attempt->done[0] : -1;
}

void transport_async_drop(void) {
    if (s_attempt) attempt_release(s_attempt);
    s_attempt = NULL;
}

__attribute__((constructor)) static void attempt_register_embed_reset(void) {
    zt_register_embed_reset(transport_async_drop);
}

int transport_open_async(const char *url) {
    attempt *a = s_attempt;
    if (!a) {
        if (attempt_start(url) == 0) errno = EINPROGRESS;
        return -1;
    }
    struct pollfd p = {.fd = a->done[0], .events = POLLIN};
    if (zt_poll(&p, 1, 0) <= 0) {
        errno = EINPROGRESS;
        return -1;
    }
    char b;
    (void)!read(a->done[0], &b, 1);
    int fd = a->fd, err = a->err;
    a->fd = -1;
    memcpy(s_last_error, a->why, sizeof s_last_error);
    transport_async_drop();
    errno = err;
    return fd;
}

/* ── Telnet IAC handling ──────────────────────────────────────────────── */

/* Parser states for telnet_rx_filter. */
enum {
    TS_DATA = 0, /* normal data flow                                  */
    TS_IAC,      /* saw 0xFF, awaiting next byte                      */
    TS_OPT,      /* saw IAC + WILL/WONT/DO/DONT, awaiting option byte */
    TS_SB,       /* inside sub-negotiation, scanning for IAC SE       */
    TS_SB_IAC,   /* inside SB and just saw IAC                        */
};

/* Telnet command bytes we care about. */
#define IAC  0xFF
#define SB   0xFA
#define SE   0xF0
#define WILL 0xFB
#define WONT 0xFC
#define DO   0xFD
#define DONT 0xFE

size_t telnet_rx_filter(uint8_t *state, unsigned char *buf, size_t n) {
    uint8_t st = state ? *state : TS_DATA;
    size_t  w  = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = buf[i];
        switch (st) {
        case TS_DATA:
            if (b == IAC) {
                st = TS_IAC;
            } else {
                buf[w++] = b;
            }
            break;
        case TS_IAC:
            if (b == IAC) {
                buf[w++] = IAC;
                st       = TS_DATA;
            } else if (b == WILL || b == WONT || b == DO || b == DONT) {
                st = TS_OPT;
            } else if (b == SB) {
                st = TS_SB;
            } else {
                st = TS_DATA; /* drop 2-byte cmd */
            }
            break;
        case TS_OPT:
            /* Drop the option byte. We are deliberately silent — most
             * ser2net configurations don't actually negotiate, and a
             * passive client that ignores everything reaches the
             * ser2net "data" state by default. */
            st = TS_DATA;
            break;
        case TS_SB:
            if (b == IAC) st = TS_SB_IAC;
            /* else: drop sub-negotiation payload. */
            break;
        case TS_SB_IAC:
            if (b == SE) {
                st = TS_DATA;
            } else if (b == IAC) {
                st = TS_SB; /* escaped 0xFF inside SB; drop */
            } else {
                st = TS_SB;
            }
            break;
        }
    }
    if (state) *state = st;
    return w;
}

size_t telnet_tx_escape(const unsigned char *in, size_t n, unsigned char *out, size_t out_cap) {
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        if (w >= out_cap) break;
        out[w++] = in[i];
        if (in[i] == IAC) {
            if (w >= out_cap) {
                w--;
                break;
            } /* don't split the pair */
            out[w++] = IAC;
        }
    }
    return w;
}
