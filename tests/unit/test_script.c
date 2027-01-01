/**
 * @file test_script.c
 * @brief Scripts: what the parser refuses, each command, and how they wait.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
#define SECTION(name) fprintf(stderr, "\n=== %s ===\n", (name))

static zt_ctx c;
static char   g_dir[] = "/tmp/zyterm_script_XXXXXX", g_path[64], g_tx[65536], g_err[65536];
static size_t g_ntx;

static void   take_tx(zt_ctx *x, const unsigned char *b, size_t n) {
    (void)x;
    memcpy(g_tx + g_ntx, b, n);
    g_ntx += n;
    g_tx[g_ntx] = 0;
}

static void put(const char *name, const char *text) {
    char p[96];
    snprintf(p, sizeof p, "%s/%s", g_dir, name);
    FILE *f = fopen(p, "w");
    fputs(text, f);
    fclose(f);
}

/* Run with stderr caught in g_err. */
static int quiet(int (*fn)(zt_ctx *, const char *), const char *path) {
    char p[96];
    snprintf(p, sizeof p, "%s/err", g_dir);
    fflush(stderr);
    int keep = dup(2), fd = open(p, O_RDWR | O_CREAT | O_TRUNC, 0600);
    dup2(fd, 2);
    int rc = fn(&c, path);
    fflush(stderr);
    dup2(keep, 2);
    close(keep);
    ssize_t n            = pread(fd, g_err, sizeof g_err - 1, 0);
    g_err[n > 0 ? n : 0] = 0;
    close(fd);
    return rc;
}

static int begin(const char *text) {
    put("s.zs", text);
    g_ntx          = 0;
    g_tx[0]        = 0;
    c.tui.flash[0] = 0;
    return quiet(script_start, g_path);
}
static void rx(const char *s) {
    script_rx(&c, (const unsigned char *)s, strlen(s));
}

/* Let it run until it ends; -1 if it still waits after @p ms. */
static int end(int ms) {
    for (; ms >= 0; ms -= 5) {
        script_tick(&c);
        if (!c.ext.script) return c.ext.script_rc;
        usleep(5000);
    }
    return -1;
}
/* Status of a script that gets @p answer before it starts to wait. */
static int run(const char *text, const char *answer) {
    if (begin(text) != 0) {
        fprintf(stderr, "%s", g_err);
        return -2;
    }
    rx(answer);
    return end(2000);
}
static void refused(const char *text, const char *why) {
    ASSERT(begin(text) != 0 && strstr(g_err, why), why);
    script_stop(&c, NULL);
}

static void test_parser(void) {
    SECTION("mistakes are found before it starts");
    refused("", "no commands");
    refused("bogus", "s.zs:1: unknown command: bogus");
    refused("\n\nsend", "s.zs:3: a text is missing");
    refused("send \"a", "closing \" is missing");
    refused("send \"\\q\"", "unknown escape");
    refused("send \"a $ b\"", "no variable name");
    refused("send \"a\" b", "unexpected: b");
    refused("expect /a", "closing / is missing");
    refused("expect /(/", "bad pattern");
    refused("expect /x*/", "matches nothing");
    refused("expect \"\"", "empty");
    refused("expect \"a\" 5s", "only `timeout");
    refused("expect {\n \"a\"\n", "closing } is missing");
    refused("expect {\n timeout 1s\n}", "at least one pattern");
    refused("expect {\n \"a\" expect {\n}", "can't be used here");
    refused("goto x", "no label x");
    refused("label a\nlabel a\nexit", "exists already");
    refused("sleep 5x", "expected a duration");
    refused("set A 1", "a-z");
    refused("if 1 = 1 exit", "expected ==");
    refused("if 1 == 1", "command is missing");
    refused("exit 256", "up to 255");
    refused("baud fast", "baud rate");
    refused("sendfile a kermit", "ymodem, xmodem");
    refused("include \"none.zs\"", "No such file");
    refused("include \"s.zs\"", "too many includes");
}

static void test_commands(void) {
    SECTION("commands");
    ASSERT(run("send \"a\\r\\x41\\$\"\nsend 'b\\r'\nsend c", "") == 0, "send");
    ASSERT(!strcmp(g_tx, "a\rA$b\\rc"), "escapes, and none in single quotes");
    ASSERT(run("exit 7", "") == 7, "exit");
    ASSERT(run("fail \"no $0\"", "") == 1, "fail");
    ASSERT(run("set a 1\nset b \"${a}2$a\"\nif $b == 121 exit 3", "") == 3, "set and if");
    ASSERT(run("if 9 < 10 exit 3", "") == 3, "numbers compare as numbers");
    ASSERT(run("if abc ~ /^a.c$/ exit 3", "") == 3, "if with a pattern");
    ASSERT(run("if 1 != 1 exit 3\nexit 4", "") == 4, "a false condition");
    ASSERT(run("call f\nexit 5\nlabel f\nreturn", "") == 5, "call and return");
    ASSERT(run("label f\ncall f", "") == 1, "endless calls end");
    put("inc.zs", "set x 6\n");
    ASSERT(run("include \"inc.zs\"\nif $x == 6 exit 6", "") == 6, "include");
    ASSERT(run("dtr on", "") == 1 && run("baud 9600", "") == 1, "errors of the port");
}

static void test_expect(void) {
    SECTION("expect");
    ASSERT(run("expect \"lo.in\"\nexit 3", "xx lo.in") == 3, "a text");
    ASSERT(run("expect \"lo.in\" timeout 20ms", "xx login") == 1, "is not a pattern");
    ASSERT(run("expect /LOGIN/i\nexit 3", "login") == 3, "ignoring case");
    ASSERT(run("expect /v(\\d+)\\.(\\w+)/\nsend \"$0 $1 $2\"", "v12.ab;") == 0 &&
               !strcmp(g_tx, "v12.ab 12 ab"),
           "groups");
    ASSERT(run("expect \"a\"\nexpect \"a\" timeout 20ms", "a") == 1, "a match is used up");
    ASSERT(run("expect \"b\"\nexpect \"a\" timeout 20ms", "ab") == 1, "with all before it");
    ASSERT(run("expect {\n \"b\" exit 3\n \"a\" exit 4\n}", "ab") == 4,
           "the first in the text wins");
    ASSERT(run("expect {\n \"b\"\n timeout 20ms exit 4\n}", "") == 4, "timeout case");
    ASSERT(run("timeout 20ms\nexpect \"b\"", "") == 1, "timeout for all");
    ASSERT(run("expect \"log in\"\nexit 3", "\033[1;32mlog\033[0m \033]0;t\007in") == 3,
           "colours");
    ASSERT(run("expect /^b$/ timeout 20ms", "a\r\nb") == 1, "an unfinished line has no end");
    ASSERT(run("expect /^b$/\nexit 3", "a\r\nb\r\nc") == 3, "a finished one has");
    ASSERT(run("expect \"c\"\nexpect /^d/ timeout 20ms", "cd") == 1, "^ is not after a match");

    begin("expect \"login: \"\nsend \"x\"");
    script_tick(&c);
    rx("log");
    script_tick(&c);
    ASSERT(c.ext.script && g_ntx == 0, "half of it is not enough");
    rx("in: ");
    ASSERT(end(0) == 0 && g_ntx == 1, "the rest is");

    begin("expect \"needle\"\nexit 3");
    for (int i = 0; i < 3000; i++) {
        rx("a lot of other output from the device, line after line\n");
        if (i % 64 == 0) script_tick(&c);
    }
    rx("needle");
    ASSERT(end(0) == 3, "after more than the window holds");
}

static void test_waiting(void) {
    SECTION("it never blocks");
    begin("label a\ngoto a");
    script_tick(&c);
    ASSERT(c.ext.script && script_due_ms(&c) == 0, "an endless loop gives way");
    script_stop(&c, "stopped");
    ASSERT(!c.ext.script && c.ext.script_rc == 1, "and can be stopped");
    ASSERT(script_due_ms(&c) == -1, "nothing is due then");

    begin("sleep 60s");
    script_tick(&c);
    int due = script_due_ms(&c);
    ASSERT(due > 59000 && due <= 60001, "sleep says when to come back");
    script_stop(&c, NULL);

    begin("run \"sleep 60\"");
    script_tick(&c);
    ASSERT(c.ext.script != NULL, "a command runs beside it");
    script_stop(&c, NULL); /* the sanitizer run and alarm() notice a leftover */

    int fd = c.serial.fd;
    begin("timeout 30ms\nsend x");
    c.serial.fd = -1;
    script_tick(&c);
    ASSERT(c.ext.script != NULL, "send waits for a lost device");
    c.serial.fd = fd;
    ASSERT(end(0) == 0 && g_ntx == 1, "and goes on when it is back");
    begin("timeout 30ms\nsend x");
    c.serial.fd = -1;
    ASSERT(end(500) == 1, "but not for ever");
    c.serial.fd = fd;
}

static void test_untrusted(void) {
    SECTION("device text is never a command");
    char mark[96], text[512];
    snprintf(mark, sizeof mark, "%s/pwned", g_dir);
    char evil[512];
    snprintf(evil, sizeof evil, "v=$(touch %s);touch %s;`touch %s`\n", mark, mark, mark);
    snprintf(text, sizeof text,
             "expect /v=(.*)\\n/\nset v \"$1\"\nrun \"echo \\\"$v\\\" \\\"$1\\\" >%s/out\"\n"
             "if $status != 0 fail x",
             g_dir);
    struct stat st;
    ASSERT(run(text, evil) == 0, "run");
    ASSERT(stat(mark, &st) != 0, "was not executed");
    char out[96];
    snprintf(out, sizeof out, "%s/out", g_dir);
    ASSERT(stat(out, &st) == 0 && st.st_size > 100, "but passed on");
    ASSERT(run("run \"echo hi; exit 4\"\nif $status == 4 if $output == hi exit 9", "") == 9,
           "status and output");
}

static int check(zt_ctx *x, const char *path) {
    (void)x;
    return script_check(path);
}

static void test_examples(void) {
    SECTION("the examples have no mistakes");
    static const char *const at[] = {"../../../contrib/scripts/*.zs",
                                     "../../contrib/scripts/*.zs", "../contrib/scripts/*.zs",
                                     "contrib/scripts/*.zs"};
    glob_t                   g    = {0};
    for (int i = 0; i < 4 && !g.gl_pathc; i++)
        if (glob(at[i], 0, NULL, &g) != 0) globfree(&g);
    ASSERT(g.gl_pathc >= 4, "found");
    for (size_t i = 0; i < g.gl_pathc; i++)
        ASSERT(quiet(check, g.gl_pathv[i]) == 0, g.gl_pathv[i]);
    globfree(&g);
}

int main(void) {
    alarm(50);
    if (!mkdtemp(g_dir)) return 1;
    snprintf(g_path, sizeof g_path, "%s/s.zs", g_dir);
    c.core.tx_direct = take_tx;
    c.log.fd         = -1;
    c.serial.fd      = open("/dev/null", O_RDWR | O_CLOEXEC);
    test_parser();
    test_commands();
    test_expect();
    test_waiting();
    test_untrusted();
    test_examples();
    close(c.serial.fd);
    char cmd[64];
    snprintf(cmd, sizeof cmd, "rm -r %s", g_dir);
    if (system(cmd) != 0) g_fail++;
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
