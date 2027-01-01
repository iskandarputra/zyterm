/**
 * @file pcapng.c
 * @brief --pcapng: what crossed the port, in both directions, for Wireshark.
 *
 * Every read() and every write() becomes one packet of link type 250
 * (LINKTYPE_RTAC_SERIAL), which Wireshark decodes by itself: 12 bytes with the
 * time, direction and modem lines, then the bytes exactly as on the wire.
 *
 * Each packet is one write(), so the file is complete up to the last packet
 * whatever happens to zyterm. A file is continued by starting a new section,
 * which pcapng allows.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/log.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#define SHB_TYPE      0x0A0D0D0Au
#define BYTE_ORDER_ID 0x1A2B3C4Du
#define IDB_TYPE      1u
#define EPB_TYPE      6u
#define LINK_RTAC     250u
#define PACKET_MAX    65536u /* well below Wireshark's limit of 256 KiB */

enum { EV_TX = 1, EV_RX = 2 };

/* pcapng is written in the machine's own byte order; BYTE_ORDER_ID tells which. */
static size_t put32(unsigned char *p, size_t at, uint32_t v) {
    memcpy(p + at, &v, 4);
    return at + 4;
}

static size_t put_option(unsigned char *p, size_t at, uint16_t code, const void *v, size_t n) {
    uint16_t len = (uint16_t)n;
    memcpy(p + at, &code, 2);
    memcpy(p + at + 2, &len, 2);
    memset(p + at + 4, 0, (n + 3) & ~(size_t)3);
    memcpy(p + at + 4, v, n);
    return at + 4 + ((n + 3) & ~(size_t)3);
}

/* End the options of the block that began at @p from and set its two lengths. */
static size_t end_block(unsigned char *p, size_t from, size_t at) {
    at           = put32(p, at, 0);
    uint32_t len = (uint32_t)(at + 4 - from);
    put32(p, from + 4, len);
    return put32(p, at, len);
}

/* All of it or nothing: half a packet would make the rest unreadable. */
static int write_all(int fd, struct iovec *v, int count) {
    size_t done = 0;
    while (count > 0) {
        ssize_t w = writev(fd, v, count);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            int   e  = w < 0 ? errno : ENOSPC;
            off_t at = lseek(fd, 0, SEEK_CUR);
            if (done && at >= (off_t)done) (void)!ftruncate(fd, at - (off_t)done);
            errno = e;
            return -1;
        }
        done += (size_t)w;
        for (size_t left = (size_t)w; count > 0;) {
            if (left < v->iov_len) {
                v->iov_base = (char *)v->iov_base + left;
                v->iov_len -= left;
                break;
            }
            left -= v->iov_len;
            v++;
            count--;
        }
    }
    return 0;
}

int pcapng_open(zt_ctx *c, const char *path) {
    int fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC | O_NONBLOCK, 0644);
    if (fd < 0) return -1;
    struct stat st;
    uint32_t    magic = 0;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        (st.st_size > 0 && (pread(fd, &magic, 4, 0) != 4 || magic != SHB_TYPE))) {
        close(fd);
        errno = EEXIST; /* something else: leave it alone */
        return -1;
    }

    unsigned char       b[512];
    static const char   app[] = "zyterm " ZT_VERSION;
    const unsigned char nano  = 9;
    const char         *dev   = c->serial.device ? c->serial.device : "serial";
    size_t              at    = put32(b, 0, SHB_TYPE);
    at                        = put32(b, at + 4, BYTE_ORDER_ID);
    const uint16_t version[2] = {1, 0};
    memcpy(b + at, version, 4);
    memset(b + at + 4, 0xFF, 8); /* section length: not known */
    at             = put_option(b, at + 12, 4, app, sizeof app - 1);
    at             = end_block(b, 0, at);
    size_t idb     = at;
    at             = put32(b, at, IDB_TYPE);
    at             = put32(b, at + 4, LINK_RTAC);
    at             = put32(b, at, 0); /* no limit on the packet size */
    at             = put_option(b, at, 2, dev, strnlen(dev, 255));
    at             = put_option(b, at, 9, &nano, 1);
    at             = end_block(b, idb, at);

    struct iovec v = {b, at};
    if (write_all(fd, &v, 1) != 0) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    c->log.pcap_fd = fd;
    c->log.pcap_on = true;
    return 0;
}

static unsigned char line_bits(const zt_ctx *c) {
    static const struct {
        unsigned      tiocm;
        unsigned char bit;
    } k[]             = {{TIOCM_CTS, 0x01}, {TIOCM_CAR, 0x02}, {TIOCM_DSR, 0x04},
                         {TIOCM_RTS, 0x08}, {TIOCM_DTR, 0x10}, {TIOCM_RNG, 0x20}};
    unsigned char out = 0;
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (c->serial.modem_lines & k[i].tiocm) out |= k[i].bit;
    return out;
}

void pcapng_packet(zt_ctx *c, bool tx, const struct timespec *t, const unsigned char *buf,
                   size_t n) {
    /* --dump and transfers don't poll the lines themselves; this limits its own rate. */
    if (c->log.pcap_on && n > 0 && c->serial.fd >= 0) tty_stats_poll(c);
    while (c->log.pcap_on && n > 0) {
        uint32_t      k = n > PACKET_MAX ? PACKET_MAX : (uint32_t)n;

        unsigned char h[40], tail[24] = {0};
        uint64_t      ns  = (uint64_t)t->tv_sec * 1000000000u + (uint64_t)t->tv_nsec;
        uint32_t      pad = (4 - k % 4) % 4; /* the 12-byte header keeps it aligned */
        size_t        at  = put32(h, 0, EPB_TYPE);
        at                = put32(h, at + 4, 0); /* the only interface */
        at                = put32(h, at, (uint32_t)(ns >> 32));
        at                = put32(h, at, (uint32_t)ns);
        at                = put32(h, at, k + 12);
        at                = put32(h, at, k + 12);
        uint32_t s = (uint32_t)t->tv_sec, us = (uint32_t)(t->tv_nsec / 1000);
        for (int i = 0; i < 4; i++) { /* this part is always big-endian */
            h[at + (size_t)i]     = (unsigned char)(s >> (24 - 8 * i));
            h[at + 4 + (size_t)i] = (unsigned char)(us >> (24 - 8 * i));
        }
        h[at + 8]  = tx ? EV_TX : EV_RX;
        h[at + 9]  = line_bits(c);
        h[at + 10] = h[at + 11] = 0;
        at += 12;

        const uint32_t dir = tx ? 2 : 1; /* epb_flags: outbound or inbound */
        size_t         e   = put_option(tail, pad, 2, &dir, 4);
        e                  = put32(tail, e, 0);
        uint32_t total     = (uint32_t)(at + k + e + 4);
        put32(h, 4, total);
        e                 = put32(tail, e, total);

        struct iovec v[3] = {{h, at}, {(void *)(uintptr_t)buf, k}, {tail, e}};
        if (write_all(c->log.pcap_fd, v, 3) != 0) {
            int err = errno;
            pcapng_close(c);
            log_notice(c, "the Wireshark file ends here: %s", strerror(err));
        }
        buf += k;
        n -= k;
    }
}

void pcapng_now(zt_ctx *c, bool tx, const unsigned char *buf, size_t n) {
    if (!c->log.pcap_on) return;
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    pcapng_packet(c, tx, &t, buf, n);
}

void pcapng_close(zt_ctx *c) {
    if (c->log.pcap_on) close(c->log.pcap_fd);
    c->log.pcap_on = false;
}
