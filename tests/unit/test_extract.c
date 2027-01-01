/**
 * @file test_extract.c
 * @brief --extract (values into CSV and JSON lines) and the groups hooks get.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_pass, g_fail;
#define ASSERT(cond, msg)                                                                      \
    do {                                                                                       \
        if (cond) {                                                                            \
            g_pass++;                                                                          \
        } else {                                                                               \
            g_fail++;                                                                          \
            fprintf(stderr, "  FAIL  %s (%s:%d)\n", (msg), __FILE__, __LINE__);                \
        }                                                                                      \
    } while (0)

static char    g_dir[] = "/tmp/zt_ext_XXXXXX";

static zt_ctx *new_ctx(void) {
    zt_ctx *c       = calloc(1, sizeof *c);
    c->log.sb_lines = calloc(ZT_SCROLLBACK_CAP, sizeof(char *));
    c->log.fd = c->net.http_fd = c->net.metrics_fd = c->net.session_fd = c->serial.fd = -1;
    c->ext.filter_stdin_fd = c->ext.filter_stdout_fd = -1;
    c->proto.sgr_passthrough                         = true;
    c->tui.rows                                      = 24;
    c->tui.cols                                      = 80;
    loop_wire_sinks(c);
    return c;
}
static void drop_ctx(zt_ctx *c) {
    extract_free(c);
    hooks_free(c);
    scrollback_free(c);
    free(c->log.sb_lines);
    free(c);
}
static const char *add(zt_ctx *c, const char *re, const char *rest) {
    char spec[400];
    snprintf(spec, sizeof spec, "/%s/=%s/%s", re, g_dir, rest);
    return extract_add(c, spec);
}
static const char *start(zt_ctx *c) {
    const char *f;
    return extract_open(c, &f);
}
static void rx(zt_ctx *c, const char *s) {
    rx_deliver(c, (const unsigned char *)s, strlen(s));
}
static char *slurp(const char *name) {
    static char b[1 << 16];
    char        path[256];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    FILE  *f = fopen(path, "r");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    b[n]     = '\0';
    if (f) fclose(f);
    return b;
}
/* Row @p n (0 = header) without its time. */
static const char *row(const char *file, int n) {
    static char b[1 << 16];
    snprintf(b, sizeof b, "%s", slurp(file));
    char *p = b;
    while (n-- > 0 && p)
        p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL;
    if (!p) return "(none)";
    p[strcspn(p, "\n")] = '\0';
    p                   = strchr(p, ',');
    return p ? p + 1 : "(none)";
}

static void test_csv(void) {
    zt_ctx *c = new_ctx();
    ASSERT(!add(c, "^temp=([-0-9.]+) hum=([0-9.]+)", "a.csv,temp,hum"), "a rule");
    ASSERT(!add(c, "say (.*)", "b.csv,text") && !add(c, "boot|reset", "c.csv"), "more rules");
    ASSERT(!start(c), "files open");
    rx(c, "temp=-3.5 hum=40\r\nnoise\r\n\033[32mtemp=21 hum=41.5\033[0m\r\ntemp=1 hum=");
    ASSERT(!strcmp(row("a.csv", 0), "temp,hum"), "header");
    ASSERT(!strcmp(row("a.csv", 1), "-3.5,40"), "a negative number stays a number");
    ASSERT(!strcmp(row("a.csv", 2), "21,41.5"), "colour codes are not in the way of ^");
    ASSERT(!strcmp(row("a.csv", 3), "(none)"), "an unfinished line is no row");
    rx(c, "99\r\nsystem boot now\r\n");
    ASSERT(!strcmp(row("c.csv", 0), "value") && !strcmp(row("c.csv", 1), "boot"),
           "without a group: the match, under 'value'");

    static const char *const hard[][2] = {
        {"a,b", "\"a,b\""},
        {"he said \"hi\"", "\"he said \"\"hi\"\"\""},
        {"=1+1", "\"'=1+1\""},
        {"@SUM(A1)", "\"'@SUM(A1)\""},
        {"+cmd|' /C calc'!A0", "\"'+cmd|' /C calc'!A0\""},
        {"-2+3", "\"'-2+3\""},
        {"-", "\"'-\""},
        {"-1e-3", "-1e-3"},
        {"+49", "+49"},
        {"007", "007"},
        {"", ""},
        {" x", "\" x\""},
    };
    int k = (int)(sizeof hard / sizeof hard[0]);
    for (int i = 0; i < k; i++) {
        char b[64];
        snprintf(b, sizeof b, "say %s\r\n", hard[i][0]);
        rx(c, b);
        ASSERT(!strcmp(row("b.csv", i + 1), hard[i][1]), hard[i][0]);
    }
    drop_ctx(c);

    /* Again: no second header. Cut off in a row: a new line first. */
    int fd = open(strcat(strcpy((char[64]){0}, g_dir), "/a.csv"), O_WRONLY | O_APPEND);
    ASSERT(write(fd, "2027-01-01 00:0", 15) == 15, "as after a power cut");
    close(fd);
    c = new_ctx();
    ASSERT(!add(c, "^temp=([-0-9.]+) hum=([0-9.]+)", "a.csv,temp,hum") && !start(c), "again");
    rx(c, "temp=5 hum=6\r\n");
    ASSERT(!strstr(slurp("a.csv") + 10, "time") && strstr(slurp("a.csv"), "00:0\n2"),
           "goes on");
    ASSERT(!strcmp(row("a.csv", 5), "5,6"), "the next row");
    drop_ctx(c);

    c = new_ctx();
    ASSERT(!add(c, "x=(.)", "a.csv,other") && start(c), "other columns are refused");
    drop_ctx(c);
    ASSERT(!strcmp(row("a.csv", 5), "5,6"), "and the file is as it was");
}

static void test_json(void) {
    zt_ctx *c = new_ctx();
    ASSERT(!add(c, "v=([^ ]*)( n=(.*))?", "a.jsonl,v,rest,n") && !start(c), "json");
    rx(c, "v=1.50\r\nv=007 n=a\"b\\\r\nv=-2e5 n=\001\r\n");
    ASSERT(!strcmp(row("a.jsonl", 0), "\"v\":1.50,\"rest\":null,\"n\":null}"),
           "no match: null");
    ASSERT(!strcmp(row("a.jsonl", 1),
                   "\"v\":\"007\",\"rest\":\" n=a\\\"b\\\\\",\"n\":\"a\\\"b\\\\\"}"),
           row("a.jsonl", 1));
    ASSERT(!strncmp(row("a.jsonl", 2), "\"v\":-2e5,", 9), "a number");
    ASSERT(!strncmp(slurp("a.jsonl"), "{\"time\":\"20", 11), "time");
    drop_ctx(c);
}

static void test_errors(void) {
    zt_ctx *c = new_ctx();
    ASSERT(extract_add(c, "temp") && extract_add(c, "/a/b") && extract_add(c, "/(/=x.csv") &&
               extract_add(c, "/a/=") && extract_add(c, "/(a)(b)/=x,one") &&
               extract_add(c, "/(a)/=x,one,two") && extract_add(c, "/(a)/=x,"),
           "says what is wrong");
    drop_ctx(c);
    c = new_ctx();
    ASSERT(!extract_add(c, "/a/=/nowhere/x.csv") && start(c), "a folder that isn't there");
    drop_ctx(c);

#if defined(__linux__)
    c = new_ctx();
    ASSERT(!extract_add(c, "/a/=/dev/full") && start(c), "a full disk at the start");
    drop_ctx(c);
    c = new_ctx(); /* JSON has no header, so the first row finds out */
    char link[64];
    snprintf(link, sizeof link, "%s/full.jsonl", g_dir);
    ASSERT(symlink("/dev/full", link) == 0, "link");
    ASSERT(!extract_add(c, strcat(strcpy((char[96]){0}, "/a/="), link)) && !start(c), "opens");
    rx(c, "a\r\n");
    ASSERT(strstr(c->tui.flash, "No space") != NULL, c->tui.flash);
    c->tui.flash[0] = '\0';
    rx(c, "a\r\na\r\n");
    ASSERT(!c->tui.flash[0], "says it once");
    drop_ctx(c);
#endif
}

static void test_hook_groups(void) {
    zt_ctx *c = new_ctx();
    char    spec[300];
    snprintf(
        spec, sizeof spec,
        "/t=([0-9]+)(x)? u=(.*)/=echo \"$ZYTERM_MATCH|$ZYTERM_1|${ZYTERM_2-unset}|$ZYTERM_3\" "
        "> %s/h1",
        g_dir);
    ASSERT(hooks_register(c, ZT_HOOK_EVENT_MATCH, spec) == 0, "hook");
    snprintf(spec, sizeof spec, "/u=./=echo \"$ZYTERM_MATCH|${ZYTERM_1-unset}\" > %s/h2",
             g_dir);
    ASSERT(hooks_register(c, ZT_HOOK_EVENT_MATCH, spec) == 0, "hook");
    rx(c, "now t=42 u=$(touch nope); `id`\r\n");
    for (int i = 0; i < 200 && (!*slurp("h1") || !*slurp("h2")); i++)
        usleep(10000);
    ASSERT(!strcmp(slurp("h1"), "42|42|unset|$(touch nope); `id`\n"), slurp("h1"));
    ASSERT(!strcmp(slurp("h2"), "u=$|unset\n"), slurp("h2"));
    drop_ctx(c);
}

int main(void) {
    int null = open("/dev/null", O_RDWR);
    dup2(null, STDOUT_FILENO);
    ASSERT(mkdtemp(g_dir) != NULL, "temp dir");
    test_csv();
    test_json();
    test_errors();
    test_hook_groups();
    char cmd[64];
    snprintf(cmd, sizeof cmd, "rm -rf %s", g_dir);
    ASSERT(system(cmd) == 0, "clean up");
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
