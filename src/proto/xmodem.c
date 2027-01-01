/**
 * @file xmodem.c
 * @brief File transfer: XMODEM and YMODEM built in, ZMODEM through lrzsz.
 *
 *     receiver: 'C' 'C' ...   (asks for CRC blocks; NAK asks for checksums)
 *     sender:   SOH|STX  n  ~n  128|1024 bytes  crc
 *     receiver: ACK, or NAK to have the block sent again
 *     sender:   EOT           receiver: ACK
 *
 * YMODEM puts a block 0 with the file name and size before each file and ends
 * the batch with an empty one.
 *
 * Every wait goes through io_wait(). The main loop wires it to a function that
 * also serves the keyboard, the screen and the network clients, so a transfer
 * never freezes them and Esc can end it (INVARIANTS §3). Unwired, as in the unit
 * tests, it is a plain poll().
 *
 * Everything read here comes from the device and is untrusted, the file name in
 * block 0 most of all: see safe_name().
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/proto.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define XM_SOH        0x01 /* 128-byte block  */
#define XM_STX        0x02 /* 1024-byte block */
#define XM_EOT        0x04
#define XM_ACK        0x06
#define XM_BS         0x08
#define XM_NAK        0x15
#define XM_CAN        0x18
#define XM_C          'C'
#define XM_PAD        0x1A

#define XM_RETRY      10
#define XM_TIMEOUT_MS 1000
#define XM_HANDSHAKE  60 /* seconds to wait for the other side to start */
#define XM_ACK_MS     5000

/* Results of the read functions below zero. */
#define IO_TIMEOUT -1
#define IO_END     -2 /* cancelled here, link gone, or cancelled by the device */

/* ------------------------------ I/O --------------------------------------- */

__attribute__((format(printf, 2, 3))) static int fail(zt_ctx *c, const char *fmt, ...) {
    if (c->xfer.err[0]) return -1; /* the first reason is the real one */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->xfer.err, sizeof c->xfer.err, fmt, ap);
    va_end(ap);
    return -1;
}

static void begin(zt_ctx *c, const char *path) {
    c->xfer.err[0] = '\0';
    c->xfer.done = c->xfer.total = 0;
    c->xfer.pos = c->xfer.len = 0;
    const char *base          = strrchr(path, '/');
    snprintf(c->xfer.name, sizeof c->xfer.name, "%s", base ? base + 1 : path);
}

/* >0: something in @p p is ready. 0: nothing for @p ms. -1: cancelled. */
static int io_wait(zt_ctx *c, struct pollfd *p, size_t n, int ms) {
    if (c->core.io_wait) return c->core.io_wait(c, p, n, ms);
    int r;
    do
        r = zt_poll(p, n, ms);
    while (r < 0 && errno == EINTR);
    return r;
}

/* Milliseconds @p n bytes need on the wire. A 1K block takes a second at 9600
 * baud and half a minute at 300, all of it queued in the kernel by the time the
 * sender starts to wait for an answer. */
static int wire_ms(const zt_ctx *c, size_t n) {
    if (c->serial.is_socket || c->serial.baud == 0) return 0;
    return (int)(n * 10u * 1000u / c->serial.baud);
}

/* Next byte from the device, telnet negotiation removed. */
static int get(zt_ctx *c, int ms) {
    for (;;) {
        while (c->xfer.pos < c->xfer.len) {
            unsigned char b = c->xfer.buf[c->xfer.pos++];
            if (!c->serial.telnet || telnet_rx_filter(&c->serial.telnet_rx_st, &b, 1)) return b;
        }
        struct pollfd p = {.fd = c->serial.fd, .events = POLLIN};
        int           r = io_wait(c, &p, 1, ms);
        if (r == 0) return IO_TIMEOUT;
        if (r < 0) {
            fail(c, "cancelled");
            return IO_END;
        }
        ssize_t n = read(c->serial.fd, c->xfer.buf, sizeof c->xfer.buf);
        if (n > 0) {
            pcapng_now(c, false, c->xfer.buf, (size_t)n);
            c->xfer.pos = 0;
            c->xfer.len = (size_t)n;
            c->core.rx_bytes += (uint64_t)n;
            continue;
        }
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        /* A VMIN=0 tty reads 0 when idle; with HUP, or on a socket, it is over. */
        if (n == 0 && !c->serial.is_socket && !(p.revents & (POLLHUP | POLLERR)))
            return IO_TIMEOUT;
        fail(c, "the connection was lost");
        return IO_END;
    }
}

static int put_raw(zt_ctx *c, const unsigned char *p, size_t n) {
    while (n > 0) {
        struct timespec start;
        clock_gettime(CLOCK_REALTIME, &start);
        ssize_t w = write(c->serial.fd, p, n);
        if (w > 0) {
            pcapng_packet(c, true, &start, p, (size_t)w);
            p += w;
            n -= (size_t)w;
            c->core.tx_bytes += (uint64_t)w;
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            return fail(c, "write failed: %s", strerror(errno));
        /* Full TX queue: wait for room (ZT-061). */
        struct pollfd pf = {.fd = c->serial.fd, .events = POLLOUT};
        int           r  = io_wait(c, &pf, 1, XM_ACK_MS + wire_ms(c, 4096));
        if (r < 0) return fail(c, "cancelled");
        if (r == 0) return fail(c, "the port accepts no data (flow control?)");
    }
    return 0;
}

static int put(zt_ctx *c, const unsigned char *p, size_t n) {
    if (!c->serial.telnet) return put_raw(c, p, n);
    unsigned char esc[512];
    while (n > 0) {
        size_t k = n < sizeof esc / 2 ? n : sizeof esc / 2;
        if (put_raw(c, esc, telnet_tx_escape(p, k, esc, sizeof esc)) != 0) return -1;
        p += k;
        n -= k;
    }
    return 0;
}

static int put1(zt_ctx *c, unsigned char b) {
    return put(c, &b, 1);
}

/* Tell the other side to stop. Two CANs are enough; the backspaces wipe what a
 * shell echoes if nobody was listening. */
static void send_cancel(zt_ctx *c) {
    static const unsigned char s[] = {XM_CAN, XM_CAN, XM_CAN, XM_CAN, XM_CAN,
                                      XM_BS,  XM_BS,  XM_BS,  XM_BS,  XM_BS};
    ssize_t                    w   = c->serial.fd >= 0 ? write(c->serial.fd, s, sizeof s) : 0;
    if (w > 0) pcapng_now(c, true, s, (size_t)w);
}

/* Throw away input until the line has been quiet for @p ms. */
static int purge(zt_ctx *c, int ms) {
    int can = 0;
    for (int i = 0; i < 65536; i++) {
        int b = get(c, ms);
        if (b == IO_TIMEOUT) return 0;
        if (b == IO_END) return IO_END;
        can = b == XM_CAN ? can + 1 : 0;
        if (can >= 2) {
            fail(c, "cancelled by the device");
            return IO_END;
        }
    }
    return 0;
}

/* ------------------------------ sender ------------------------------------ */

/* Send one block (or an EOT) until it is ACKed, at most @p max times, waiting
 * @p ms for each answer. */
static int send_block(zt_ctx *c, const unsigned char *block, size_t n, int max, int ms) {
    for (int tries = 0; tries < max; tries++) {
        /* A late answer to the block before must not be taken for this one's. */
        if (purge(c, 0) != 0) return -1;
        if (put(c, block, n) != 0) return -1;
        for (int can = 0;;) {
            int b = get(c, ms + wire_ms(c, n));
            if (b == XM_ACK) return 0;
            if (b == IO_END) return -1;
            if (b == IO_TIMEOUT || b == XM_NAK) break;
            can = b == XM_CAN ? can + 1 : 0; /* anything else is line noise */
            if (can >= 2) return fail(c, "cancelled by the device");
        }
    }
    return fail(c, "no answer from the device after %d tries", max);
}

static int send_data(zt_ctx *c, int num, const unsigned char *data, size_t n, size_t size,
                     bool crc, unsigned char pad) {
    unsigned char b[3 + 1024 + 2];
    b[0] = size == 1024 ? XM_STX : XM_SOH;
    b[1] = (unsigned char)num;
    b[2] = (unsigned char)~num;
    memset(b + 3, pad, size);
    memcpy(b + 3, data, n);
    size_t end = 3 + size;
    if (crc) {
        unsigned v = crc16_xmodem(b + 3, size);
        b[end++]   = (unsigned char)(v >> 8);
        b[end++]   = (unsigned char)v;
    } else {
        unsigned char sum = 0;
        for (size_t i = 0; i < size; i++)
            sum = (unsigned char)(sum + b[3 + i]);
        b[end++] = sum;
    }
    /* An empty block 0 ends the batch. The files are safe by then, and a receiver
     * that leaves at once may take its last ACK with it: don't wait long. */
    if (num == 0 && data[0] == 0) return send_block(c, b, end, 3, XM_TIMEOUT_MS);
    return send_block(c, b, end, XM_RETRY, XM_ACK_MS);
}

static int send_body(zt_ctx *c, FILE *fp, size_t size, bool crc) {
    unsigned char data[1024];
    for (int num = 1;; num++) {
        size_t n = fread(data, 1, size, fp);
        if (n == 0) break;
        if (send_data(c, num, data, n, size, crc, XM_PAD) != 0) return -1;
        c->xfer.done += n;
    }
    if (ferror(fp)) return fail(c, "reading the file failed");
    unsigned char eot = XM_EOT;
    return send_block(c, &eot, 1, XM_RETRY, XM_ACK_MS);
}

/* Wait for the receiver to ask for data. Returns XM_C, XM_NAK or -1. Boards
 * print text first, and its capital Cs are no request: a request is followed by
 * silence or by more of the same. Text goes to the screen, where "command not
 * found" explains the failure. */
static int wait_receiver(zt_ctx *c, int seconds) {
    struct timespec t0, t;
    now(&t0);
    for (int can = 0;;) {
        now(&t);
        if (ts_diff_sec(&t, &t0) > seconds) return fail(c, "the device did not ask for a file");
        int b = get(c, XM_TIMEOUT_MS);
        if (b == IO_END) return -1;
        if (b == IO_TIMEOUT) continue;
        can = b == XM_CAN ? can + 1 : 0;
        if (can >= 2) return fail(c, "cancelled by the device");
        if (b == XM_C || b == XM_NAK) {
            int next = get(c, 50);
            if (next == IO_END) return -1;
            if (next == IO_TIMEOUT || next == b) return b;
            c->xfer.pos--; /* text: look at that byte again */
        }
        unsigned char ch = (unsigned char)b;
        if (c->core.rx_sink && b != XM_NAK && b != XM_CAN) c->core.rx_sink(c, &ch, 1);
    }
}

static FILE *open_source(zt_ctx *c, const char *path) {
    struct stat st;
    FILE       *fp = fopen(path, "rb");
    if (!fp || fstat(fileno(fp), &st) != 0) {
        fail(c, "%s: %s", path, strerror(errno));
        if (fp) fclose(fp);
        return NULL;
    }
    if (S_ISDIR(st.st_mode)) {
        fail(c, "%s is a directory", path);
        fclose(fp);
        return NULL;
    }
    c->xfer.total = (uint64_t)st.st_size;
    return fp;
}

int xmodem_send(zt_ctx *c, const char *path) {
    if (!c || c->serial.fd < 0 || !path) return -1;
    begin(c, path);
    FILE *fp = open_source(c, path);
    if (!fp) return -1;
    int want = wait_receiver(c, XM_HANDSHAKE);
    int rc   = want < 0 ? -1 : send_body(c, fp, 128, want == XM_C);
    fclose(fp);
    if (rc != 0) send_cancel(c);
    return rc;
}

int ymodem_send(zt_ctx *c, const char *path) {
    if (!c || c->serial.fd < 0 || !path) return -1;
    begin(c, path);
    FILE *fp = open_source(c, path);
    if (!fp) return -1;
    /* "name\0size", and the size must survive a very long name. */
    unsigned char head[128] = {0};
    int           n         = snprintf((char *)head, 100, "%s", c->xfer.name);
    if (n > 99) n = 99;
    snprintf((char *)head + n + 1, sizeof head - (size_t)n - 1, "%llu",
             (unsigned long long)c->xfer.total);
    int rc = -1;
    if (wait_receiver(c, XM_HANDSHAKE) >= 0 &&
        send_data(c, 0, head, sizeof head, 128, true, 0) == 0 && wait_receiver(c, 10) >= 0 &&
        send_body(c, fp, 1024, true) == 0) {
        rc = 0;
        /* The file is there. Close the batch, but a receiver that is already
         * gone changes nothing. */
        memset(head, 0, sizeof head);
        if (wait_receiver(c, 3) >= 0) (void)send_data(c, 0, head, sizeof head, 128, true, 0);
        c->xfer.err[0] = '\0';
    }
    fclose(fp);
    if (rc != 0) send_cancel(c);
    return rc;
}

/* ------------------------------ receiver ---------------------------------- */

typedef struct {
    unsigned char num;
    size_t        size;
    unsigned char data[1024];
} block;

enum { GOT_BLOCK, GOT_EOT, GOT_BAD, GOT_JUNK, GOT_NOTHING, GOT_END };

/* Read one block. A damaged one is GOT_BAD and bytes that are no block at all,
 * such as boot text, are GOT_JUNK; both come with the line already quiet so
 * that a NAK gets a clean answer. */
static int read_block(zt_ctx *c, block *b, bool crc, int ms) {
    int h = get(c, ms);
    if (h == IO_TIMEOUT) return GOT_NOTHING;
    if (h == IO_END) return GOT_END;
    if (h == XM_EOT) {
        /* A real EOT stands alone. Followed by more, it was a broken header. */
        int next = get(c, 50);
        if (next < 0) return GOT_EOT; /* also when the sender hangs up */
        return purge(c, 200) == 0 ? GOT_BAD : GOT_END;
    }
    if (h == XM_CAN && get(c, XM_TIMEOUT_MS) == XM_CAN) {
        fail(c, "cancelled by the device");
        return GOT_END;
    }
    if (h != XM_SOH && h != XM_STX) return purge(c, 200) == 0 ? GOT_JUNK : GOT_END;

    unsigned char raw[2 + 1024 + 2];
    b->size  = h == XM_STX ? 1024 : 128;
    size_t n = 2 + b->size + (crc ? 2 : 1);
    for (size_t i = 0; i < n; i++) {
        int x = get(c, XM_TIMEOUT_MS);
        if (x == IO_END) return GOT_END;
        if (x < 0) return GOT_BAD; /* cut short: silent for a second already */
        raw[i] = (unsigned char)x;
    }
    b->num = raw[0];
    memcpy(b->data, raw + 2, b->size);
    bool good = (raw[0] ^ raw[1]) == 0xFF;
    if (crc) {
        unsigned v = crc16_xmodem(b->data, b->size);
        good       = good && raw[n - 2] == (v >> 8) && raw[n - 1] == (v & 0xFF);
    } else {
        unsigned char sum = 0;
        for (size_t i = 0; i < b->size; i++)
            sum = (unsigned char)(sum + b->data[i]);
        good = good && raw[n - 1] == sum;
    }
    if (good) return GOT_BLOCK;
    return purge(c, 50) == 0 ? GOT_BAD : GOT_END;
}

static int store(zt_ctx *c, FILE *fp, const unsigned char *p, size_t n) {
    if (fwrite(p, 1, n, fp) != n)
        return fail(c, "writing the file failed: %s", strerror(errno));
    c->xfer.done += n;
    return 0;
}

/* Receive blocks 1, 2, 3 ... up to EOT. @p size is the length from block 0, or
 * -1 when unknown. XMODEM has no length, so the padding of the last block is
 * removed by guess; that needs one block of delay. */
static int receive_body(zt_ctx *c, FILE *fp, long long size, bool allow_sum) {
    block         b;
    unsigned char last[1024], num = 1;
    size_t        last_n  = 0;
    bool          started = false, nak = false, crc = true;
    int           bad = 0;
    for (int asked = 0;;) {
        if (!started && !nak) {
            if (asked++ >= XM_HANDSHAKE) return fail(c, "the device did not send a file");
            crc = !allow_sum || asked <= 5; /* then settle for checksums */
            if (put1(c, crc ? XM_C : XM_NAK) != 0) return -1;
        }
        nak     = false;
        int got = read_block(c, &b, crc, started ? 10 * XM_TIMEOUT_MS : XM_TIMEOUT_MS);
        if (got == GOT_END) return -1;
        if (got == GOT_EOT) {
            (void)put1(c, XM_ACK);
            while (size < 0 && last_n > 0 && last[last_n - 1] == XM_PAD)
                last_n--;
            if (last_n && store(c, fp, last, last_n) != 0) return -1;
            if (size >= 0 && c->xfer.done != (uint64_t)size)
                return fail(c, "the file is incomplete: got %llu of %lld bytes",
                            (unsigned long long)c->xfer.done, size);
            return 0;
        }
        /* Not started: ask again. A NAK now would ask for checksums. */
        if ((got == GOT_NOTHING || got == GOT_JUNK) && !started) continue;
        if (got == GOT_BAD || got == GOT_JUNK || got == GOT_NOTHING) {
            if (++bad > XM_RETRY) return fail(c, "too many damaged blocks");
            if (put1(c, XM_NAK) != 0) return -1;
            nak = true;
            continue;
        }
        if (b.num == (unsigned char)(num - 1)) { /* sent again: our ACK got lost */
            if (++bad > XM_RETRY) return fail(c, "the device repeats the same block");
            if (put1(c, XM_ACK) != 0) return -1;
            continue;
        }
        if (b.num != num) return fail(c, "a block is missing");
        started = true;
        bad     = 0;
        num++;
        if (size >= 0) {
            uint64_t left = (uint64_t)size - c->xfer.done;
            if (left && store(c, fp, b.data, left < b.size ? (size_t)left : b.size) != 0)
                return -1;
        } else {
            if (last_n && store(c, fp, last, last_n) != 0) return -1;
            memcpy(last, b.data, b.size);
            last_n = b.size;
        }
        if (put1(c, XM_ACK) != 0) return -1;
    }
}

int xmodem_receive(zt_ctx *c, const char *path) {
    if (!c || c->serial.fd < 0 || !path) return -1;
    begin(c, path);
    FILE *fp = fopen(path, "wb");
    if (!fp) return fail(c, "%s: %s", path, strerror(errno));
    int rc = receive_body(c, fp, -1, true);
    if (fclose(fp) != 0 && rc == 0) rc = fail(c, "%s: %s", path, strerror(errno));
    if (rc != 0) send_cancel(c);
    return rc;
}

/* Turn the name a device sent into one that is safe to create here: the last
 * path component, without control characters, and never hidden. */
static void safe_name(const unsigned char *in, size_t cap, char *out, size_t outcap) {
    size_t start = 0, end = strnlen((const char *)in, cap), n = 0;
    for (size_t i = 0; i < end; i++)
        if (in[i] == '/' || in[i] == '\\') start = i + 1;
    while (start < end && in[start] == '.')
        start++;
    for (size_t i = start; i < end && n + 1 < outcap; i++)
        out[n++] = in[i] < 0x20 || in[i] == 0x7F ? '_' : (char)in[i];
    out[n] = '\0';
    if (n == 0) snprintf(out, outcap, "received.bin");
}

/* Receive one named file into @p dir. It is written as NAME.part, so a broken
 * transfer never looks like a finished file, and it never replaces one. */
static int receive_file(zt_ctx *c, const char *dir, const unsigned char *head, size_t n) {
    char        name[128], part[PATH_MAX], final[PATH_MAX];
    size_t      len  = strnlen((const char *)head, n);
    long long   size = -1;
    const char *tail = (const char *)head + len + 1;
    safe_name(head, n, name, sizeof name);
    if (len + 1 < n && tail[0] >= '0' && tail[0] <= '9') {
        char num[24];
        snprintf(num, sizeof num, "%.*s", (int)(n - len - 1 < 20 ? n - len - 1 : 20), tail);
        size = strtoll(num, NULL, 10);
    }
    snprintf(c->xfer.name, sizeof c->xfer.name, "%s", name);
    c->xfer.done  = 0;
    c->xfer.total = size > 0 ? (uint64_t)size : 0;

    const char *d = dir && *dir ? dir : ".";
    if (snprintf(part, sizeof part, "%s/%s.part", d, name) >= (int)sizeof part)
        return fail(c, "the path is too long");
    int   fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
    FILE *fp = fd >= 0 ? fdopen(fd, "wb") : NULL;
    if (!fp) {
        if (fd >= 0) close(fd);
        return fail(c, "%s: %s", part, strerror(errno));
    }
    int rc = put1(c, XM_ACK);
    if (rc == 0) rc = receive_body(c, fp, size, false);
    if (fclose(fp) != 0 && rc == 0) rc = fail(c, "%s: %s", part, strerror(errno));
    if (rc != 0) return rc;
    for (int i = 0; i < 1000; i++) {
        if (i == 0)
            snprintf(final, sizeof final, "%s/%s", d, name);
        else
            snprintf(final, sizeof final, "%s/%s.%d", d, name, i);
        if (zt_rename_noreplace(part, final) == 0) {
            const char *base = strrchr(final, '/');
            snprintf(c->xfer.name, sizeof c->xfer.name, "%s", base + 1);
            return 0;
        }
        if (errno != EEXIST) break;
    }
    return fail(c, "%s: %s", final, strerror(errno));
}

int ymodem_receive(zt_ctx *c, const char *dir) {
    if (!c || c->serial.fd < 0) return -1;
    begin(c, "");
    c->xfer.files = 0;
    block b;
    int   rc = -1;
    for (int asked = 0, bad = 0;;) {
        if (asked++ >= (c->xfer.files ? 10 : XM_HANDSHAKE)) {
            /* A sender that leaves without closing the batch still sent its files. */
            rc = c->xfer.files ? 0 : fail(c, "the device did not send a file");
            break;
        }
        if (put1(c, XM_C) != 0) break;
        int got = read_block(c, &b, true, XM_TIMEOUT_MS);
        if (got == GOT_END) {
            if (c->xfer.files && !c->xfer.cancel) {
                c->xfer.err[0] = '\0';
                rc             = 0;
            }
            break;
        }
        if (got == GOT_EOT) { /* our ACK of the last EOT got lost */
            if (put1(c, XM_ACK) != 0) break;
            continue;
        }
        if (got == GOT_BAD && ++bad > XM_RETRY) {
            fail(c, "too many damaged blocks");
            break;
        }
        if (got != GOT_BLOCK) continue;
        if (b.num != 0) {
            fail(c, "this is not YMODEM (try XMODEM)");
            break;
        }
        if (b.data[0] == 0) { /* end of batch */
            (void)put1(c, XM_ACK);
            rc = 0;
            break;
        }
        if (receive_file(c, dir, b.data, b.size) != 0) break;
        c->xfer.files++;
        asked = bad = 0;
    }
    if (rc != 0) send_cancel(c);
    return rc;
}

/* ------------------------------ ZMODEM ------------------------------------ */

/* Run lrzsz's sz or rz and relay bytes between it and the port. */
static int zmodem_relay(zt_ctx *c, const char *dir, char *const argv[], const char *alt) {
    int to[2], from[2];
    if (zt_pipe2(to, O_CLOEXEC) != 0) return fail(c, "pipe: %s", strerror(errno));
    if (zt_pipe2(from, O_CLOEXEC) != 0) {
        close(to[0]);
        close(to[1]);
        return fail(c, "pipe: %s", strerror(errno));
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(to[0]);
        close(to[1]);
        close(from[0]);
        close(from[1]);
        return fail(c, "fork: %s", strerror(errno));
    }
    if (pid == 0) {
        /* chdir here, not in zyterm: the working directory is shared by the
         * whole process, and by the host when embedded. */
        if (dir && *dir && chdir(dir) != 0) _exit(126);
        dup2(to[0], STDIN_FILENO);
        dup2(from[1], STDOUT_FILENO);
        int nul = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (nul >= 0) dup2(nul, STDERR_FILENO); /* its progress would land on our screen */
        zt_child_reset_signals();
        execvp(argv[0], argv);
        execvp(alt, argv); /* Arch and Homebrew call them lsz and lrz */
        _exit(127);
    }
    close(to[0]);
    close(from[1]);
    fcntl(to[1], F_SETFL, O_NONBLOCK);

    /* `in` holds a whole xfer.buf: bytes left there would wait for the next poll. */
    unsigned char buf[4096], in[sizeof c->xfer.buf];
    size_t        in_n = 0, in_off = 0;
    int           idle      = 0;
    bool          cancelled = false;
    for (;;) {
        /* Take more from the device only once the child took the last piece. */
        struct pollfd p[3] = {
            {.fd = from[0], .events = POLLIN},
            {.fd = in_off < in_n ? -1 : c->serial.fd, .events = POLLIN},
            {.fd = in_off < in_n ? to[1] : -1, .events = POLLOUT},
        };
        int r = io_wait(c, p, 3, 1000);
        if (r < 0) {
            fail(c, "cancelled");
            cancelled = true;
            break;
        }
        if (r == 0) {
            if (++idle < 60) continue;
            fail(c, "nothing happened for a minute");
            cancelled = true;
            break;
        }
        idle = 0;
        if (p[0].revents) {
            ssize_t n = read(from[0], buf, sizeof buf);
            if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) break; /* it is done */
            if (n > 0) {
                if (put(c, buf, (size_t)n) != 0) {
                    cancelled = true;
                    break;
                }
                if (c->xfer.sending) c->xfer.done += (uint64_t)n;
            }
        }
        if (p[1].revents) {
            int b = get(c, 0); /* one read, then whatever is buffered */
            if (b == IO_END) {
                cancelled = true;
                break;
            }
            in_n = in_off = 0;
            while (b >= 0) {
                in[in_n++] = (unsigned char)b;
                b          = in_n < sizeof in && c->xfer.pos < c->xfer.len ? get(c, 0) : -1;
            }
            if (!c->xfer.sending) c->xfer.done += in_n;
        }
        if (in_off < in_n) {
            ssize_t w = write(to[1], in + in_off, in_n - in_off);
            if (w > 0)
                in_off += (size_t)w;
            else if (w < 0 && errno != EAGAIN && errno != EINTR)
                in_off = in_n; /* the child closed it; its exit follows */
        }
    }
    close(to[1]);
    close(from[0]);
    if (cancelled) {
        send_cancel(c);
        kill(pid, SIGTERM);
    }
    /* A wedged child must not hang zyterm: 3 s to leave, then SIGKILL. */
    int   status = 0;
    pid_t w      = 0;
    for (int i = 0; i < 60 && (w = waitpid(pid, &status, WNOHANG)) == 0; i++)
        usleep(50000);
    if (w == 0) {
        kill(pid, SIGKILL);
        (void)waitpid(pid, &status, 0);
    }
    if (cancelled) return -1;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 127)
        return fail(c, "ZMODEM needs the lrzsz package, which is not installed");
    if (WIFEXITED(status) && WEXITSTATUS(status) == 126) return fail(c, "can't open %s", dir);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return fail(c, "the transfer failed");
    return 0;
}

int zmodem_send(zt_ctx *c, const char *path) {
    if (!c || c->serial.fd < 0 || !path) return -1;
    begin(c, path);
    FILE *fp = open_source(c, path); /* a clear error beats sz's exit code */
    if (!fp) return -1;
    fclose(fp);
    char full[PATH_MAX];
    if (path[0] == '-')
        snprintf(full, sizeof full, "./%s", path);
    else
        snprintf(full, sizeof full, "%s", path);
    char *argv[] = {"sz", "-b", "-q", full, NULL};
    return zmodem_relay(c, NULL, argv, "lsz");
}

int zmodem_receive(zt_ctx *c, const char *dir) {
    if (!c || c->serial.fd < 0) return -1;
    begin(c, "");
    /* Restricted: no absolute paths and no "..". Rename instead of replacing. */
    char *argv[] = {"rz", "-b", "-q", "-R", "-E", NULL};
    return zmodem_relay(c, dir, argv, "lrz");
}
