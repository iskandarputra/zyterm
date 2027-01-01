/**
 * @file logio.c
 * @brief Log file, watch patterns, command history
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/log.h"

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

/* ------------------------------ log file --------------------------------- */

void log_rotate_if_needed(zt_ctx *c) {
    if (c->log.fd < 0 || !c->log.max_bytes || c->log.bytes < c->log.max_bytes) return;
    if (!c->log.path) return;
    /* Not in the middle of a line: its second half would start the next file, with a
     * time stamp of its own (ZT-092). Unless the line never ends. */
    bool open_line = !c->log.line_start || (c->proto.tx_ts && !c->proto.tx_line_start);
    if (c->log.format == ZT_LOG_TEXT && open_line && c->log.bytes / 2 < c->log.max_bytes)
        return;
    char rot[PATH_MAX_LEN];
    snprintf(rot, sizeof rot, "%s.1", c->log.path);
    close(c->log.fd);
    c->log.fd = -1;
    /* ZT-010: surface rotation failures instead of silently losing the log.
     * On rename failure (ENOSPC, cross-device, …) we still reopen so the live
     * tail keeps appending; on reopen failure the log goes quiet and we warn,
     * so the operator isn't left believing logging is still on. */
    if (rename(c->log.path, rot) != 0)
        log_notice(c, "log rotate: rename %s failed: %s", c->log.path, strerror(errno));
    c->log.fd = open(c->log.path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (c->log.fd < 0)
        log_notice(c, "log rotate: reopen %s failed: %s", c->log.path, strerror(errno));
    c->log.bytes = 0;
}

void log_write_raw(zt_ctx *c, const unsigned char *buf, size_t n) {
    while (c->log.fd >= 0 && n > 0) {
        ssize_t w = write(c->log.fd, buf, n);
        if (w > 0) {
            c->log.bytes += (uint64_t)w;
            buf += w;
            n -= (size_t)w;
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        /* Disk full, quota, I/O error: say so — a log with silent holes is
         * worse than no log. */
        set_flash(c, "log write failed: %s", w < 0 ? strerror(errno) : "short write");
        return;
    }
}

/* Format "[YYYY-MM-DD HH:MM:SS.mmm]<tag> " into @p s. Only re-runs localtime_r
 * and the date formatting when the second changes. */
static size_t format_ts(char *s, size_t cap, const char *tag) {
    static time_t   cached_sec = -1;
    static char     cached[48];
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if (ts.tv_sec != cached_sec) {
        struct tm tm;
        localtime_r(&ts.tv_sec, &tm);
        strftime(cached, sizeof cached, "%Y-%m-%d %H:%M:%S", &tm);
        cached_sec = ts.tv_sec;
    }
    int n =
        snprintf(s, cap, "[%s.%03ld]%s ", cached, (long)(ts.tv_nsec / 1000000), tag ? tag : "");
    return n < 0 ? 0 : (size_t)n < cap ? (size_t)n : cap - 1;
}

void log_emit_ts(zt_ctx *c, const char *tag) {
    if (c->log.fd < 0) return;
    char s[80];
    log_write_raw(c, (unsigned char *)s, format_ts(s, sizeof s, tag));
}

/* RX path — adds a timestamp at line starts. The whole chunk is assembled in
 * one buffer and written with as few write(2)s as possible: one per line-span
 * still cost two syscalls per RX line. All lines of a chunk share the time the
 * chunk was read. RAW logs are byte-exact, so they get no timestamp; JSON
 * records are written by log_json_rx() and must not be interleaved with text
 * (ZT-055). */
void log_write(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (c->log.fd < 0 || !n || c->log.format == ZT_LOG_JSON) return;
    if (c->log.format == ZT_LOG_RAW) {
        log_write_raw(c, buf, n);
        log_rotate_if_needed(c);
        return;
    }
    char          ts[80];
    size_t        tsn = format_ts(ts, sizeof ts, NULL);
    unsigned char out[8192];
    size_t        o = 0, i = 0;
    while (i < n) {
        const unsigned char *nl   = memchr(buf + i, '\n', n - i);
        size_t               span = nl ? (size_t)(nl - (buf + i)) + 1 : n - i;
        if (o + tsn + span > sizeof out) {
            log_write_raw(c, out, o);
            o = 0;
        }
        if (c->log.line_start) {
            memcpy(out + o, ts, tsn);
            o += tsn;
        }
        if (o + span > sizeof out) { /* one span bigger than the buffer */
            log_write_raw(c, out, o);
            o = 0;
            log_write_raw(c, buf + i, span);
        } else {
            memcpy(out + o, buf + i, span);
            o += span;
        }
        i += span;
        c->log.line_start = nl != NULL;
        /* Here, because at full speed a chunk hardly ever ends with a line. */
        if (nl && c->log.max_bytes && c->log.bytes + o >= c->log.max_bytes) {
            log_write_raw(c, out, o);
            o = 0;
            log_rotate_if_needed(c);
        }
    }
    log_write_raw(c, out, o);
    log_rotate_if_needed(c);
}

/* TX path — logs what we send when tx_ts is on: "->"-prefixed lines in text
 * mode, "dir":"tx" records in JSON mode. A RAW log is an RX capture. */
void log_write_tx(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (c->log.fd < 0 || !n || !c->proto.tx_ts || c->log.format == ZT_LOG_RAW) return;
    if (c->log.format == ZT_LOG_JSON) {
        log_json_tx(c, buf, n);
        return;
    }
    size_t i = 0;
    while (i < n) {
        if (c->proto.tx_line_start) {
            log_emit_ts(c, " ->");
            c->proto.tx_line_start = false;
        }
        /* one write(2) per line-span, ending at the first '\n' or '\r'. */
        size_t j = i;
        while (j < n && buf[j] != '\n' && buf[j] != '\r')
            j++;
        size_t span = (j < n) ? (j - i + 1) : (n - i);
        log_write_raw(c, buf + i, span);
        i += span;
        if (j < n) c->proto.tx_line_start = true;
    }
    log_rotate_if_needed(c);
}

/* ------------------------------ pattern match ---------------------------- */

int watch_match(const zt_ctx *c, const unsigned char *line, size_t len) {
    for (int i = 0; i < c->log.watch_count; i++) {
        const char *p = c->log.watch[i];
        if (!p || !*p) continue;
        size_t plen = strlen(p);
        if (memmem(line, len, p, plen)) return i + 1;
    }
    return 0;
}

/* ------------------------------ history ---------------------------------- */

void history_push(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (!n) return;
    if (c->tui.hist_count > 0) {
        int last = (c->tui.hist_head + c->tui.hist_count - 1) % ZT_HISTORY_CAP;
        if (c->tui.hist[last] && strlen(c->tui.hist[last]) == n &&
            memcmp(c->tui.hist[last], buf, n) == 0)
            return;
    }
    char *s = malloc(n + 1);
    if (!s) return;
    memcpy(s, buf, n);
    s[n] = 0;
    if (c->tui.hist_count < ZT_HISTORY_CAP) {
        int idx          = (c->tui.hist_head + c->tui.hist_count) % ZT_HISTORY_CAP;
        c->tui.hist[idx] = s;
        c->tui.hist_count++;
    } else {
        free(c->tui.hist[c->tui.hist_head]);
        c->tui.hist[c->tui.hist_head] = s;
        c->tui.hist_head              = (c->tui.hist_head + 1) % ZT_HISTORY_CAP;
    }
}

const char *history_at(zt_ctx *c, int back) {
    if (back <= 0 || back > c->tui.hist_count) return NULL;
    int idx = (c->tui.hist_head + c->tui.hist_count - back) % ZT_HISTORY_CAP;
    return c->tui.hist[idx];
}

void history_free(zt_ctx *c) {
    for (int i = 0; i < ZT_HISTORY_CAP; i++) {
        free(c->tui.hist[i]);
        c->tui.hist[i] = NULL;
    }
}
