/**
 * @file screen_filter.c
 * @brief What a device may do to the operator's terminal in full-screen mode
 *        (ADR-0011).
 *
 * In this mode the terminal draws the device's output itself, so cursor moves,
 * erasing, colours and screen modes pass. What could act outside the screen does
 * not: strings (OSC, DCS, APC, PM, SOS and screen's ESC k: clipboard, title,
 * hyperlinks), window operations, printing, erasing the terminal's own history,
 * and keyboard modes that would re-encode Ctrl+A, the way out.
 *
 * It is an allow-list. Sequences are collected, checked and written again from
 * their parts, so nothing malformed gets through, and blocked ones vanish. The
 * state is caller-owned and bounded, and survives read() boundaries.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/proto.h"

#include <stdio.h>
#include <string.h>

enum { GROUND, ESC, ESC_INTER, CSI, CSI_SKIP, STRING, STRING_ESC };

/* A device that opens a string and never ends it would blank the screen for
 * good. After this many bytes the rest is shown as text. */
#define STRING_MAX 4096u

typedef struct {
    unsigned char *p;
    size_t         n;
} sink;

static void put(sink *o, const void *p, size_t n) {
    memcpy(o->p + o->n, p, n);
    o->n += n;
}

static void put1(sink *o, unsigned char b) {
    o->p[o->n++] = b;
}

static bool dec_mode_ok(unsigned v) {
    switch (v) {
    case 1:    /* cursor keys */
    case 5:    /* reverse screen */
    case 6:    /* origin */
    case 7:    /* wrap */
    case 9:    /* mouse, X10 */
    case 12:   /* cursor blink */
    case 25:   /* cursor visible */
    case 45:   /* reverse wrap */
    case 47:   /* alternate screen: 47, 1047, 1048, 1049 */
    case 66:   /* keypad */
    case 69:   /* left and right margins */
    case 1000: /* mouse: 1000 … 1006, 1015 */
    case 1002:
    case 1003:
    case 1004: /* focus reports */
    case 1005:
    case 1006:
    case 1015:
    case 1047:
    case 1048:
    case 1049:
    case 2004: /* bracketed paste */
    case 2026: /* synchronized output */ return true;
    default: return false;
    }
}

/* Set or reset modes: keep only the allowed numbers of a list. */
static void csi_modes(zt_screen_parser *st, bool dec, unsigned char final, const unsigned *v,
                      int n, sink *o) {
    char out[ZT_SGR_PARAM_CAP * 2];
    int  len = 0;
    for (int i = 0; i < n; i++) {
        if (dec ? !dec_mode_ok(v[i]) : v[i] != 4 && v[i] != 20) continue;
        if (dec && (v[i] == 47 || v[i] == 1047 || v[i] == 1049)) st->alt = final == 'h';
        len += snprintf(out + len, sizeof out - (size_t)len, "%s%u", len ? ";" : "", v[i]);
    }
    if (!len) return;
    put(o, dec ? "\033[?" : "\033[", dec ? 3 : 2);
    put(o, out, (size_t)len);
    put1(o, final);
}

static void csi_end(zt_screen_parser *st, unsigned char final, sink *o) {
    /* Split into [marker] parameters [intermediates]; anything else is malformed. */
    size_t        i = 0, e = st->len;
    unsigned char mark = 0, inter = 0;
    if (i < e && st->buf[i] >= '<' && st->buf[i] <= '?') mark = st->buf[i++];
    if (i < e && st->buf[e - 1] < 0x30) inter = st->buf[--e];
    unsigned v[ZT_SGR_PARAM_CAP + 1] = {0};
    int      n                       = 1;
    for (size_t k = i; k < e; k++) {
        unsigned char b = st->buf[k];
        if (b == ';' || b == ':')
            v[n++] = 0;
        else if (b < '0' || b > '9')
            return;
        else if ((v[n - 1] = v[n - 1] * 10 + (b - '0')) > 99999)
            return; /* no real use, and REP with a huge count hangs terminals */
    }

    if (inter) {
        bool ok = !mark && ((inter == ' ' && final == 'q') || (inter == '!' && final == 'p'));
        if (!ok) return; /* cursor style, soft reset */
    } else if (final == 'h' || final == 'l') {
        if (mark == 0 || mark == '?') csi_modes(st, mark == '?', final, v, n, o);
        return;
    } else if (mark == '?') {
        if (final != 'J' && final != 'K' && final != 'n') return;
    } else if (mark) {
        if (mark != '>' || final != 'c') return; /* who are you? */
    } else {
        if (!strchr("@ABCDEFGHIJKLMPSTXZ`abcdefgmnrsu", final)) return;
        if (final == 'T' && n > 1) return; /* highlight tracking: waits for a reply */
    }
    if (final == 'J')
        for (int k = 0; k < n; k++)
            if (v[k] == 3) return; /* the terminal's history is the operator's */
    put(o, "\033[", 2);
    put(o, st->buf, st->len);
    put1(o, final);
}

/* The byte after ESC. */
static void esc_end(zt_screen_parser *st, unsigned char b, sink *o) {
    st->state = GROUND;
    st->len   = 0;
    if (b == '[')
        st->state = CSI;
    else if (b && strchr("]PX^_k", b)) {
        st->state = STRING;
        st->count = 0;
    } else if (b == 'c') {
        /* Full reset. A real one could end the operator's own modes and history. */
        static const char soft[] = "\033[!p\033[r\033(B\033[m\033[H\033[2J";
        put(o, soft, sizeof soft - 1);
    } else if (b && strchr("()*+#", b)) {
        st->state  = ESC_INTER;
        st->buf[0] = b;
    } else if (b && strchr(" %$-./", b)) {
        st->state  = ESC_INTER; /* swallowed with its final byte */
        st->buf[0] = 0;
    } else if (b && strchr("78DEHMNOZ=>", b)) {
        put1(o, 0x1B);
        put1(o, b);
    }
}

/* Whole UTF-8 characters only. Lone high bytes may be C1 controls to a terminal
 * that is not in UTF-8 mode, and so may U+0080 … U+009F. */
static void text(zt_screen_parser *st, unsigned char b, sink *o) {
    if (b < 0x80) {
        if (st->ulen) put1(o, '?');
        st->ulen = 0;
        if (b >= 0x20 && b != 0x7F)
            put1(o, b);
        else if (b >= 0x07 && b <= 0x0F) /* BEL … CR, and shift in and out */
            put1(o, b);
        return;
    }
    if (b >= 0xC0) {
        if (st->ulen) put1(o, '?');
        st->ulen  = 0;
        st->uneed = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : 2;
        if (b < 0xC2 || b > 0xF4) {
            put1(o, '?');
            return;
        }
        st->ubuf[st->ulen++] = b;
        return;
    }
    if (!st->ulen) {
        put1(o, '?');
        return;
    }
    unsigned char a   = st->ubuf[0];
    bool          bad = st->ulen == 1 &&
               ((a == 0xC2 && b < 0xA0) || (a == 0xE0 && b < 0xA0) || (a == 0xED && b > 0x9F) ||
                (a == 0xF0 && b < 0x90) || (a == 0xF4 && b > 0x8F));
    st->ubuf[st->ulen++] = b;
    if (bad) {
        st->ulen = 0;
        put1(o, '?');
    } else if (st->ulen == st->uneed) {
        put(o, st->ubuf, st->ulen);
        st->ulen = 0;
    }
}

static void feed(zt_screen_parser *st, unsigned char b, sink *o) {
    /* CAN and SUB end any sequence. */
    if (st->state != GROUND && (b == 0x18 || b == 0x1A)) {
        st->state = GROUND;
        return;
    }
    switch (st->state) {
    case ESC:
        if (b != 0x1B) esc_end(st, b, o);
        return;
    case ESC_INTER:
        st->state = GROUND;
        if (st->buf[0] && b >= 0x30 && b <= 0x7E) {
            put1(o, 0x1B);
            put1(o, st->buf[0]);
            put1(o, b);
        } else if (b == 0x1B)
            st->state = ESC;
        return;
    case CSI:
    case CSI_SKIP:
        if (b == 0x1B)
            st->state = ESC;
        else if (b >= 0x40 && b <= 0x7E) {
            if (st->state == CSI) csi_end(st, b, o);
            st->state = GROUND;
        } else if (b >= 0x20 && b <= 0x3F) {
            if (st->len < sizeof st->buf)
                st->buf[st->len++] = b;
            else
                st->state = CSI_SKIP;
        } else {
            st->state = GROUND; /* cut short: this byte starts something new */
            text(st, b, o);
        }
        return;
    case STRING:
        if (b == 0x1B)
            st->state = STRING_ESC;
        else if (b == 0x07 || ++st->count > STRING_MAX)
            st->state = GROUND;
        return;
    case STRING_ESC: /* ESC \ ends the string; any other ESC starts a sequence */
        if (b == '\\')
            st->state = GROUND;
        else if (b != 0x1B)
            esc_end(st, b, o);
        return;
    default:
        if (b == 0x1B) {
            if (st->ulen) put1(o, '?');
            st->ulen  = 0;
            st->state = ESC;
        } else
            text(st, b, o);
    }
}

size_t screen_filter(zt_screen_parser *st, const unsigned char *in, size_t n,
                     unsigned char *out) {
    sink o = {.p = out};
    for (size_t i = 0; i < n; i++)
        feed(st, in[i], &o);
    return o.n;
}
