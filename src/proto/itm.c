/**
 * @file itm.c
 * @brief --itm: the text a Cortex-M chip prints on its SWO pin.
 *
 * The chip wraps everything it traces in small packets: a header byte, then
 * 1, 2 or 4 bytes. ITM_SendChar() and most printf() retargets use port 0. This
 * takes out the text of one port and skips the rest: other ports, time stamps
 * and hardware trace (DWT).
 *
 * A capture can start in the middle of a packet, so the first characters may be
 * wrong. Synchronisation packets, if the firmware sends them, end that at once.
 * Packets: ARMv7-M Architecture Reference Manual, appendix D4.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/proto.h"

#include <stdio.h>
#include <string.h>

const char *itm_setup(zt_ctx *c, const char *spec) {
    unsigned port = 0;
    if (spec) {
        if (!*spec) return spec;
        for (const char *p = spec; *p; p++) {
            if (*p < '0' || *p > '9' || port > 255) return spec;
            port = port * 10 + (unsigned)(*p - '0');
        }
        if (port > 255) return spec;
    }
    memset(&c->proto.itm, 0, sizeof c->proto.itm);
    c->proto.itm.on   = true;
    c->proto.itm.port = (uint8_t)port;
    return NULL;
}

/* After a reconnect the stream starts anywhere. */
void itm_reset(zt_ctx *c) {
    c->proto.itm.left   = 0;
    c->proto.itm.zeros  = 0;
    c->proto.itm.page   = 0;
    c->proto.itm.chain  = false;
    c->proto.itm.wanted = false;
}

static void header(zt_ctx *c, unsigned char b) {
    zt_itm *s = &c->proto.itm;
    if (b & 3) { /* data: 1, 2 or 4 bytes; bit 2 marks hardware trace */
        s->left   = (uint8_t)((b & 3) == 3 ? 4 : b & 3);
        s->wanted = !(b & 4) && s->page * 32 + (b >> 3) == s->port;
        if (!s->wanted) s->others++;
    } else if (b == 0x70) {
        s->lost++; /* the chip printed faster than the pin could send */
    } else if (b & 0x80) {
        s->chain = true; /* time stamp or extension: goes on while bit 7 is set */
    } else if ((b & 0x8F) == 0x08) {
        s->page = (uint8_t)(b >> 4 & 7); /* ports 32 and up */
    }
}

size_t itm_rx(zt_ctx *c, const unsigned char *buf, size_t n, unsigned char *out) {
    zt_itm *s = &c->proto.itm;
    size_t  k = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = buf[i];
        /* 47 zero bits and a one can't occur anywhere else. */
        if (b == 0x80 && s->zeros >= 5) {
            itm_reset(c);
            continue;
        }
        s->zeros = (uint8_t)(b ? 0 : s->zeros < 5 ? s->zeros + 1 : 5);
        if (s->left) {
            s->left--;
            if (s->wanted && b) { /* zeros pad text written as whole words */
                out[k++] = b;
                s->text  = true;
            }
        } else if (s->chain)
            s->chain = b & 0x80;
        else if (b)
            header(c, b);
    }
    return k;
}

void itm_status(const zt_ctx *c, char *out, size_t cap) {
    const zt_itm *s  = &c->proto.itm;
    int           at = snprintf(out, cap, "ITM %u", s->port);
    if (s->lost)
        snprintf(out + at, cap - (size_t)at, " %u lost", s->lost);
    else if (!s->text && s->others)
        snprintf(out + at, cap - (size_t)at, " other ports only");
}
