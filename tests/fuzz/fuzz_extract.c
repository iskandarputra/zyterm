/**
 * @file fuzz_extract.c
 * @brief libFuzzer target for --extract (ext/extract.c): any line of the device must
 *        become exactly one CSV row that no spreadsheet runs, and one JSON object.
 *
 * @author  Iskandar Putra
 * @license MIT
 */
#include "zt_ctx.h"
#include "zt_internal.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static zt_ctx c;
static int    g_csv, g_json;

/* The rows written since the last call. */
static size_t take(int fd, char *b, size_t cap) {
    ssize_t n = pread(fd, b, cap - 1, 0);
    if (n < 0 || ftruncate(fd, 0) != 0) abort();
    b[n] = '\0';
    return (size_t)n;
}

static void setup(void) {
    char spec[128];
    memset(&c, 0, sizeof c);
    c.log.fd = -1;
    g_csv    = memfd_create("csv", 0);
    g_json   = memfd_create("json", 0);
    /* The .jsonl name decides the format, so give the file one. */
    char link[64];
    snprintf(link, sizeof link, "/tmp/zt_fuzz_%d.jsonl", (int)getpid());
    snprintf(spec, sizeof spec, "/proc/self/fd/%d", g_json);
    unlink(link);
    if (symlink(spec, link) != 0) abort();
    snprintf(spec, sizeof spec, "/^([^;]*);?(x)?(.*)$/=/proc/self/fd/%d,a,b,c", g_csv);
    if (extract_add(&c, spec)) abort();
    snprintf(spec, sizeof spec, "/^([^;]*);?(x)?(.*)$/=%s,a,b,c", link);
    if (extract_add(&c, spec)) abort();
    const char *file;
    if (extract_open(&c, &file)) abort();
    unlink(link);
}

static void check_csv(const char *s, size_t n) {
    int    cells = 0;
    size_t i     = 0;
    while (i < n) {
        static char cell[1 << 17];
        size_t      k = 0;
        if (s[i] == '"') {
            for (i++;; i++) {
                if (i >= n) abort(); /* quotes that don't close */
                if (s[i] == '"' && s[i + 1] != '"') break;
                if (s[i] == '"') i++;
                cell[k++] = s[i];
            }
            i++;
        } else
            while (i < n && s[i] != ',' && s[i] != '\n')
                cell[k++] = s[i++];
        cell[k] = '\0';
        cells++;
        if (k && strchr("=@\t\r", cell[0])) abort();
        if (k && strchr("+-", cell[0]) && strspn(cell + 1, "0123456789.eE+-") != k - 1) abort();
        if (s[i] == '\n') {
            if (i + 1 != n) abort(); /* one row, not two */
            break;
        }
        if (s[i++] != ',') abort();
    }
    if (cells != 4) abort();
}

static void check_json(const char *s, size_t n) {
    bool in = false;
    int  depth = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (in) {
            if (ch == '\\')
                i++;
            else if (ch == '"')
                in = false;
            else if (ch < 0x20)
                abort();
        } else if (ch == '"')
            in = true;
        else if (ch == '{')
            depth++;
        else if (ch == '}')
            depth--;
        else if (ch == '\n' && i + 1 != n)
            abort();
    }
    if (in || depth) abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static char b[1 << 18];
    if (!c.ext.extract) {
        setup();
        (void)take(g_csv, b, sizeof b); /* the header */
    }
    extract_on_line(&c, data, size);
    size_t n = take(g_csv, b, sizeof b);
    if (n) check_csv(b, n);
    n = take(g_json, b, sizeof b);
    if (n) check_json(b, n);
    return 0;
}
