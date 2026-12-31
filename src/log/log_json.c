/**
 * @file log_json.c
 * @brief Structured JSONL log output.
 *
 * When `c->log.format == ZT_LOG_JSON`, each RX/TX payload, plus every
 * zyterm notice, is appended to the log file as one JSON object per line:
 *
 *   {"ts":"2025-05-14T09:22:31.443Z","dir":"rx","n":42,"b":"..."}
 *   {"ts":"...","dir":"tx","n":3,"b":"abc"}
 *   {"ts":"...","ev":"reconnect","msg":"opened /dev/ttyUSB0"}
 *
 * Printable ASCII and valid UTF-8 are emitted verbatim; control bytes and
 * bytes that are not part of a valid UTF-8 sequence become `\u00xx`. This keeps
 * logs grep-friendly while every record stays valid JSON.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-truncation"
static void iso_ts(char out[static 32]) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    snprintf(out, 32, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", tm.tm_year + 1900, tm.tm_mon + 1,
             tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(ts.tv_nsec / 1000000L));
}
#pragma GCC diagnostic pop

int zt_utf8_seq(const unsigned char *s, size_t n) {
    if (n == 0) return -1;
    unsigned char b  = s[0];
    unsigned char lo = 0x80, hi = 0xBF; /* allowed range of the second byte */
    int           len;
    if (b >= 0xC2 && b <= 0xDF)
        len = 2;
    else if (b >= 0xE0 && b <= 0xEF) {
        len = 3;
        if (b == 0xE0) lo = 0xA0; /* overlong */
        if (b == 0xED) hi = 0x9F; /* UTF-16 surrogates */
    } else if (b >= 0xF0 && b <= 0xF4) {
        len = 4;
        if (b == 0xF0) lo = 0x90; /* overlong */
        if (b == 0xF4) hi = 0x8F; /* above U+10FFFF */
    } else
        return 0;
    for (int i = 1; i < len; i++) {
        if ((size_t)i >= n) return -1;
        if (s[i] < lo || s[i] > hi) return 0;
        lo = 0x80;
        hi = 0xBF;
    }
    return len;
}

size_t zt_json_escape(const unsigned char *in, size_t n, char *out) {
    static const char hex[] = "0123456789abcdef";
    size_t            o     = 0;
    for (size_t i = 0; i < n;) {
        unsigned char b = in[i];
        if (b >= 0x20 && b < 0x7F) {
            if (b == '"' || b == '\\') out[o++] = '\\';
            out[o++] = (char)b;
            i++;
            continue;
        }
        if (b >= 0x80) {
            int len = zt_utf8_seq(in + i, n - i);
            if (len > 0) {
                memcpy(out + o, in + i, (size_t)len);
                o += (size_t)len;
                i += (size_t)len;
                continue;
            }
        }
        out[o++] = '\\';
        if (b == '\n')
            out[o++] = 'n';
        else if (b == '\r')
            out[o++] = 'r';
        else if (b == '\t')
            out[o++] = 't';
        else {
            memcpy(out + o, "u00", 3);
            out[o + 3] = hex[b >> 4];
            out[o + 4] = hex[b & 15];
            o += 5;
        }
        i++;
    }
    return o;
}

/* Payload bytes per NDJSON record; a larger burst spans several records. */
#define JSON_SEG 1024

static void emit(zt_ctx *c, const char *dir, const unsigned char *buf, size_t n) {
    if (!c || c->log.fd < 0 || c->log.format != ZT_LOG_JSON) return;
    char ts[40];
    iso_ts(ts);
    /* Segment the payload so a burst larger than one record's escape buffer is
     * logged in full across multiple NDJSON records, instead of truncating "b"
     * while "n" still reported the full length (ZT-040). line[] holds the 6x
     * worst case plus the fixed fields, so nothing here can truncate and each
     * record's "n" matches its "b". Segments share the read's timestamp. */
    size_t off = 0;
    while (off < n) {
        size_t seg = n - off > JSON_SEG ? JSON_SEG : n - off;
        /* Don't cut a multibyte character in half at a segment boundary. */
        if (off + seg < n) {
            size_t back = 0;
            while (back < 3 && (buf[off + seg - back] & 0xC0) == 0x80)
                back++;
            if ((buf[off + seg - back] & 0xC0) == 0xC0) seg -= back;
        }
        char line[JSON_SEG * 6 + 128];
        int  h = snprintf(line, sizeof line, "{\"ts\":\"%s\",\"dir\":\"%s\",\"n\":%zu,\"b\":\"",
                          ts, dir, seg);
        if (h < 0) return;
        size_t len = (size_t)h + zt_json_escape(buf + off, seg, line + h);
        memcpy(line + len, "\"}\n", 3);
        log_write_raw(c, (const unsigned char *)line, len + 3);
        off += seg;
    }
    log_rotate_if_needed(c);
}

void log_json_rx(zt_ctx *c, const unsigned char *buf, size_t n) {
    emit(c, "rx", buf, n);
}
void log_json_tx(zt_ctx *c, const unsigned char *buf, size_t n) {
    emit(c, "tx", buf, n);
}

void log_json_event(zt_ctx *c, const char *event, const char *fmt, ...) {
    if (!c || c->log.fd < 0 || c->log.format != ZT_LOG_JSON) return;
    char ts[40];
    iso_ts(ts);
    char    msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    size_t mlen = strlen(msg);
    char   line[sizeof msg * 6 + 256];
    int    h = snprintf(line, sizeof line - sizeof msg * 6 - 4,
                        "{\"ts\":\"%s\",\"ev\":\"%s\",\"msg\":\"", ts, event);
    if (h < 0) return;
    size_t len = (size_t)h;
    if (len > sizeof line - sizeof msg * 6 - 5) len = sizeof line - sizeof msg * 6 - 5;
    len += zt_json_escape((const unsigned char *)msg, mlen, line + len);
    memcpy(line + len, "\"}\n", 3);
    log_write_raw(c, (const unsigned char *)line, len + 3);
}
