/**
 * @file extract.c
 * @brief `--extract '/RE/=FILE,name,...'`: values from the device's lines into a table.
 *
 * Each line that matches adds a row: the time, then one column per group of the
 * expression. A file name ending in .jsonl gets one JSON object per line, any other
 * CSV. An existing file is continued if its columns are the same.
 *
 * The values come from the device. A spreadsheet runs a cell that starts like a
 * formula, so such text gets a ' in front; real numbers stay numbers.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/ext.h"

#include <errno.h>
#include <fcntl.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_RULES 8
#define MAX_COLS  9
#define LINE_CAP  4096
/* Every byte of a line could be escaped, and appear in each (nested) group. */
#define ROW_CAP (LINE_CAP * 6 * MAX_COLS + 8192)

typedef struct {
    regex_t re;
    char   *spec; /* "file\0name\0name\0", cut up in place */
    char   *names[MAX_COLS];
    int     cols;
    int     fd;
    bool    json, failed;
} rule;

struct zt_extract {
    rule r[MAX_RULES];
    int  n;
    char row[ROW_CAP];
};

/* ── writing ──────────────────────────────────────────────────────────── */

/* A JSON number, which is also what every spreadsheet reads as one. A '+' or a
 * leading zero ("007") is not JSON; @p loose allows them, for CSV. */
static bool is_number(const char *s, size_t n, bool loose) {
    size_t i = 0;
    if (i < n && (s[i] == '-' || (loose && s[i] == '+'))) i++;
    size_t digits = i;
    while (i < n && s[i] >= '0' && s[i] <= '9')
        i++;
    if (i == digits || (!loose && s[digits] == '0' && i - digits > 1)) return false;
    if (i < n && s[i] == '.') {
        size_t frac = ++i;
        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
        if (i == frac) return false;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '-' || s[i] == '+')) i++;
        size_t ex = i;
        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
        if (i == ex) return false;
    }
    return i == n;
}

static size_t csv_cell(const char *s, size_t n, char *out) {
    size_t k       = 0;
    bool   formula = n && strchr("=+-@\t\r", s[0]) && !is_number(s, n, true);
    bool   quote   = formula || memchr(s, ',', n) || memchr(s, '"', n) || memchr(s, '\r', n) ||
                 memchr(s, '\n', n) || (n && (s[0] == ' ' || s[n - 1] == ' '));
    if (quote) out[k++] = '"';
    if (formula) out[k++] = '\'';
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '"') out[k++] = '"';
        out[k++] = s[i];
    }
    if (quote) out[k++] = '"';
    return k;
}

static size_t json_value(const char *s, size_t n, char *out) {
    if (is_number(s, n, false)) {
        memcpy(out, s, n);
        return n;
    }
    out[0]   = '"';
    size_t k = 1 + zt_json_escape((const unsigned char *)s, n, out + 1);
    out[k++] = '"';
    return k;
}

static size_t add_time(bool json, char *out) {
    struct timespec ts;
    struct tm       tm;
    char            t[32];
    clock_gettime(CLOCK_REALTIME, &ts);
    int ms = (int)(ts.tv_nsec / 1000000);
    if (json) {
        gmtime_r(&ts.tv_sec, &tm);
        strftime(t, sizeof t, "%Y-%m-%dT%H:%M:%S", &tm);
        return (size_t)sprintf(out, "{\"time\":\"%s.%03dZ\"", t, ms);
    }
    localtime_r(&ts.tv_sec, &tm); /* the form spreadsheets take for a date */
    strftime(t, sizeof t, "%Y-%m-%d %H:%M:%S", &tm);
    return (size_t)sprintf(out, "%s.%03d", t, ms);
}

/* A row is written whole or not at all. */
static bool write_row(int fd, const char *b, size_t n) {
    struct stat st;
    bool        file = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    ssize_t     w;
    do
        w = write(fd, b, n);
    while (w < 0 && errno == EINTR);
    if (w == (ssize_t)n) return true;
    int e = w < 0 ? errno : ENOSPC;
    if (w > 0 && file && ftruncate(fd, st.st_size) != 0) e = errno;
    errno = e;
    return false;
}

static void add_row(zt_ctx *c, struct zt_extract *x, rule *r, const char *line,
                    const regmatch_t *m) {
    size_t k = add_time(r->json, x->row);
    for (int i = 0; i < r->cols; i++) {
        /* Without a group the whole match is the value. */
        const regmatch_t *g   = &m[r->re.re_nsub ? i + 1 : 0];
        bool              has = g->rm_so >= 0;
        const char       *s   = line + (has ? g->rm_so : 0);
        size_t            n   = has ? (size_t)(g->rm_eo - g->rm_so) : 0;
        x->row[k++]           = ',';
        if (!r->json) {
            k += csv_cell(s, n, x->row + k);
            continue;
        }
        x->row[k++] = '"';
        k +=
            zt_json_escape((const unsigned char *)r->names[i], strlen(r->names[i]), x->row + k);
        x->row[k++] = '"';
        x->row[k++] = ':';
        if (has)
            k += json_value(s, n, x->row + k);
        else {
            memcpy(x->row + k, "null", 4);
            k += 4;
        }
    }
    if (r->json) x->row[k++] = '}';
    x->row[k++] = '\n';
    if (write_row(r->fd, x->row, k))
        r->failed = false;
    else if (!r->failed) { /* say it once, and go on trying */
        r->failed = true;
        int e     = errno;
        set_flash(c, "extract: %s: %s", r->spec, strerror(e));
        log_notice(c, "extract: writing %s failed: %s. Rows are being lost.", r->spec,
                   strerror(e));
    }
}

/* The line without colour codes, which would sit between ^ and the text. */
static size_t plain(const unsigned char *in, size_t n, char *out) {
    size_t k = 0;
    for (size_t i = 0; i < n && k < LINE_CAP - 1; i++) {
        if (in[i] == 0x1B && i + 1 < n && in[i + 1] == '[') {
            for (i += 2; i < n && (in[i] < 0x40 || in[i] > 0x7E);)
                i++;
            continue;
        }
        if (in[i]) out[k++] = (char)in[i];
    }
    out[k] = '\0';
    return k;
}

void extract_on_line(zt_ctx *c, const unsigned char *line, size_t len) {
    struct zt_extract *x = c->ext.extract;
    if (!x || !line || !len) return;
    char buf[LINE_CAP];
    plain(line, len, buf);
    for (int i = 0; i < x->n; i++) {
        regmatch_t m[MAX_COLS + 1];
        if (x->r[i].fd >= 0 && regexec(&x->r[i].re, buf, MAX_COLS + 1, m, 0) == 0)
            add_row(c, x, &x->r[i], buf, m);
    }
}

/* ── setting up ───────────────────────────────────────────────────────── */

const char *extract_add(zt_ctx *c, const char *spec) {
    static char why[200];
    char       *re = NULL, *rest = NULL;
    if (!c->ext.extract && !(c->ext.extract = calloc(1, sizeof *c->ext.extract)))
        return "out of memory";
    struct zt_extract *x = c->ext.extract;
    if (x->n == MAX_RULES) return "too many (at most 8)";
    if (rule_split(spec, &re, &rest) != 0) return "expected '/REGEX/=FILE,name,...'";
    rule *r  = &x->r[x->n];
    int   rc = regcomp(&r->re, re, REG_EXTENDED | REG_NEWLINE);
    free(re);
    if (rc != 0) {
        char e[120];
        regerror(rc, &r->re, e, sizeof e);
        snprintf(why, sizeof why, "the regex: %s", e);
        free(rest);
        memset(r, 0, sizeof *r);
        return why;
    }
    r->fd   = -1;
    r->spec = rest;
    x->n++; /* from here on extract_free() cleans up */
    int groups = (int)r->re.re_nsub, want = groups ? groups : 1, names = 0;
    for (char *p = strchr(rest, ','); p; p = strchr(p, ',')) {
        *p++ = '\0';
        if (names < MAX_COLS) r->names[names] = p;
        names++;
    }
    if (!rest[0]) return "the file name is missing";
    if (want > MAX_COLS) return "at most 9 groups";
    if (names && names != want) {
        snprintf(why, sizeof why, "%d name%s for %d value%s", names, names == 1 ? "" : "s",
                 want, want == 1 ? "" : "s");
        return why;
    }
    static char *const plain_names[] = {"value1", "value2", "value3", "value4", "value5",
                                        "value6", "value7", "value8", "value9"};
    for (int i = 0; i < want; i++) {
        if (!names) r->names[i] = want == 1 ? "value" : plain_names[i];
        if (!r->names[i][0]) return "a column name is empty";
        if (strlen(r->names[i]) > 64) return "a column name is too long";
    }
    r->cols  = want;
    size_t n = strlen(rest);
    r->json  = n > 6 && !strcmp(rest + n - 6, ".jsonl");
    return NULL;
}

/* Open one file, ready for the next row. NULL, or what is wrong. */
static const char *open_rule(struct zt_extract *x, rule *r) {
    /* Not blocking: a pipe without a reader fails instead of stopping zyterm. */
    r->fd = open(r->spec, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC | O_NONBLOCK, 0644);
    struct stat st;
    if (r->fd < 0 || fstat(r->fd, &st) != 0) return strerror(errno);

    size_t k = 0;
    if (!r->json) {
        k = (size_t)sprintf(x->row, "time");
        for (int i = 0; i < r->cols; i++) {
            x->row[k++] = ',';
            k += csv_cell(r->names[i], strlen(r->names[i]), x->row + k);
        }
        x->row[k++] = '\n';
    }
    if (!S_ISREG(st.st_mode) || st.st_size == 0)
        return k && !write_row(r->fd, x->row, k) ? strerror(errno) : NULL;

    if (k) { /* other columns would end up under the wrong names */
        char   *old  = x->row + k;
        ssize_t got  = pread(r->fd, old, k, 0);
        bool    same = got == (ssize_t)k && !memcmp(old, x->row, k);
        if (!same && got == (ssize_t)k && old[k - 1] == '\r') /* a spreadsheet saved it */
            same = !memcmp(old, x->row, k - 1);
        if (!same) return "it has other columns; choose another file";
    }
    char last = '\n'; /* cut off in the middle of a row */
    if (pread(r->fd, &last, 1, st.st_size - 1) == 1 && last != '\n' &&
        !write_row(r->fd, "\n", 1))
        return strerror(errno);
    return NULL;
}

const char *extract_open(zt_ctx *c, const char **file) {
    struct zt_extract *x = c->ext.extract;
    for (int i = 0; x && i < x->n; i++) {
        *file = x->r[i].spec;
        for (int j = 0; j < i; j++)
            if (!strcmp(x->r[j].spec, x->r[i].spec) && !x->r[i].json)
                return "used twice; give each --extract its own file";
        const char *bad = open_rule(x, &x->r[i]);
        if (bad) return bad;
    }
    return NULL;
}

void extract_free(zt_ctx *c) {
    struct zt_extract *x = c->ext.extract;
    if (!x) return;
    for (int i = 0; i < x->n; i++) {
        if (x->r[i].fd >= 0) close(x->r[i].fd);
        regfree(&x->r[i].re);
        free(x->r[i].spec);
    }
    free(x);
    c->ext.extract = NULL;
}
