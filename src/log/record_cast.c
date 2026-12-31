/**
 * @file record_cast.c
 * @brief Asciinema cast v2 session recorder.
 *
 * Captures every byte that leaves zyterm for the user's terminal (i.e.
 * after rendering, escape sequences and all) and writes them to disk in
 * the standard asciinema cast v2 format. The result plays back in
 * `asciinema play file.cast`, embeds in the asciinema web player, and
 * round-trips through tools like agg (cast -> GIF/SVG).
 *
 * Format (one JSON object per line):
 *   header:  {"version":2,"width":80,"height":24,"timestamp":1700000000,
 *             "env":{"TERM":"xterm-256color","SHELL":"/bin/bash"}}
 *   events:  [t_seconds, "o", "data string"]
 *
 * Tap point: ob_flush() in core.c calls cast_record_o() with the bytes
 * about to hit STDOUT, so what we record is exactly what the user sees.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* Single-recording state. zyterm only ever runs one --rec at a time. */
static FILE           *s_fp = NULL;
static struct timespec s_t0 = {0};
/* Tail of a UTF-8 character cut by a read()/flush boundary, held for the next
 * event: each event string has to be valid on its own. */
static unsigned char s_carry[4];
static size_t        s_carry_len = 0;

/* ── helpers ───────────────────────────────────────────────────────────── */

static double now_rel(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)(t.tv_sec - s_t0.tv_sec) + (double)(t.tv_nsec - s_t0.tv_nsec) / 1e9;
}

static void json_write_escaped(FILE *fp, const unsigned char *buf, size_t n) {
    char esc[1024 * 6];
    while (n > 0) {
        size_t seg = n > 1024 ? 1024 : n;
        /* keep a multibyte character whole across our own segments */
        for (int k = 0; seg < n && k < 3 && (buf[seg] & 0xC0) == 0x80; k++)
            seg--;
        fwrite(esc, 1, zt_json_escape(buf, seg, esc), fp);
        buf += seg;
        n -= seg;
    }
}

static void terminal_size(int *cols, int *rows) {
    struct winsize w = {0};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col && w.ws_row) {
        *cols = w.ws_col;
        *rows = w.ws_row;
    } else {
        *cols = 80;
        *rows = 24;
    }
}

/* ── public API ────────────────────────────────────────────────────────── */

int cast_record_open(zt_ctx *c, const char *path) {
    if (!path || !*path) {
        errno = EINVAL;
        return -1;
    }
    if (s_fp) cast_record_close(c);
    s_carry_len = 0;

    s_fp        = fopen(path, "wb");
    if (!s_fp) return -1;

    /* Line-buffered so a Ctrl+C still leaves a parseable file on disk. */
    setvbuf(s_fp, NULL, _IOLBF, 0);

    int cols, rows;
    terminal_size(&cols, &rows);

    const char *term  = getenv("TERM") ? getenv("TERM") : "xterm-256color";
    const char *shell = getenv("SHELL") ? getenv("SHELL") : "/bin/sh";

    /* Header line. We escape TERM/SHELL just in case (paranoia for
     * unusual env values). */
    fputs("{\"version\":2,\"width\":", s_fp);
    fprintf(s_fp, "%d,\"height\":%d,\"timestamp\":%lld,", cols, rows, (long long)time(NULL));
    fputs("\"env\":{\"TERM\":\"", s_fp);
    json_write_escaped(s_fp, (const unsigned char *)term, strlen(term));
    fputs("\",\"SHELL\":\"", s_fp);
    json_write_escaped(s_fp, (const unsigned char *)shell, strlen(shell));
    fputs("\"},\"title\":\"zyterm " ZT_VERSION "\"}\n", s_fp);

    clock_gettime(CLOCK_MONOTONIC, &s_t0);
    if (c) c->log.rec_path = path;
    ob_set_record_callback(cast_record_o);
    return 0;
}

void cast_record_o(const unsigned char *buf, size_t n) {
    if (!s_fp || !buf || !n) return;

    /* Finish a character carried over from the previous event. */
    unsigned char joined[8];
    size_t        jn = s_carry_len;
    if (jn > 0) {
        memcpy(joined, s_carry, jn);
        while (n > 0 && zt_utf8_seq(joined, jn) < 0) {
            joined[jn++] = *buf++;
            n--;
        }
        s_carry_len = 0;
        if (zt_utf8_seq(joined, jn) < 0) { /* still incomplete: keep waiting */
            memcpy(s_carry, joined, jn);
            s_carry_len = jn;
            return;
        }
    }
    /* Hold back an incomplete character at the end. */
    for (size_t back = 1; back <= 3 && back <= n; back++) {
        unsigned char b = buf[n - back];
        if ((b & 0xC0) == 0x80) continue;
        if (b >= 0xC0 && zt_utf8_seq(buf + n - back, back) < 0) {
            memcpy(s_carry, buf + n - back, back);
            s_carry_len = back;
            n -= back;
        }
        break;
    }
    if (jn == 0 && n == 0) return;

    fprintf(s_fp, "[%.6f, \"o\", \"", now_rel());
    json_write_escaped(s_fp, joined, jn);
    json_write_escaped(s_fp, buf, n);
    fputs("\"]\n", s_fp);
}

void cast_record_close(zt_ctx *c) {
    if (!s_fp) return;
    ob_set_record_callback(NULL);
    fflush(s_fp);
    fclose(s_fp);
    s_fp = NULL;
    if (c) c->log.rec_path = NULL;
}

/* Embedded-run reset: a fresh zyterm_main() in the same long-lived process must
 * not inherit a half-open recording from the previous run. Detach the output
 * callback, close the file, and clear the clock so the next --rec starts fresh.
 * Registered via a constructor so core's zt_embed_reset() runs it without core
 * naming us — modules reach DOWN to register; core never reaches up (Phase 7,
 * INVARIANTS §8). */
static void record_cast_embed_reset(void) {
    if (s_fp) {
        ob_set_record_callback(NULL);
        fclose(s_fp);
        s_fp = NULL;
    }
    s_t0        = (struct timespec){0};
    s_carry_len = 0;
}

__attribute__((constructor)) static void record_cast_register_embed_reset(void) {
    zt_register_embed_reset(record_cast_embed_reset);
}
