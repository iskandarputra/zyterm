/**
 * @file test_history.c
 * @brief History on disk, snippets and the finder.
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

static char   g_dir[] = "/tmp/zt_hist_XXXXXX";

static char   g_cap[1 << 18];
static size_t g_len;
static void   tap(const unsigned char *p, size_t n) {
    if (g_len + n < sizeof g_cap) memcpy(g_cap + g_len, p, n), g_len += n;
}

static zt_ctx *new_ctx(const char *port) {
    zt_ctx *c       = calloc(1, sizeof *c);
    c->log.sb_lines = calloc(ZT_SCROLLBACK_CAP, sizeof(char *));
    c->log.fd = c->net.http_fd = c->net.metrics_fd = c->net.session_fd = c->serial.fd = -1;
    c->ext.filter_stdin_fd = c->ext.filter_stdout_fd = -1;
    c->serial.device                                 = port;
    c->tui.rows                                      = 24;
    c->tui.cols                                      = 80;
    c->ext.history_on                                = true;
    loop_wire_sinks(c);
    history_open(c);
    return c;
}
static void drop_ctx(zt_ctx *c) {
    history_free(c);
    snippets_free(c);
    scrollback_free(c);
    free(c->log.sb_lines);
    free(c);
}
static void send_line(zt_ctx *c, const char *s) {
    handle_stdin_chunk(c, (const unsigned char *)s, strlen(s));
    handle_stdin_chunk(c, (const unsigned char *)"\r", 1);
}
static const char *slurp(const char *name) {
    static char b[1 << 20];
    char        path[512];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    FILE  *f = fopen(path, "r");
    size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0;
    b[n]     = '\0';
    if (f) fclose(f);
    return b;
}
static int lines_in(const char *s) {
    int n = 0;
    for (; *s; s++)
        n += *s == '\n';
    return n;
}

static void test_file(void) {
    zt_ctx *c = new_ctx("/dev/null");
    send_line(c, "help");
    send_line(c, "help");
    send_line(c, " setenv token abc");
    send_line(c, "");
    send_line(c, "printenv");
    ASSERT(!strcmp(slurp("state/zyterm/null.history"), "help\nprintenv\n"), "what is saved");
    ASSERT(c->tui.hist_count == 3, "a line with a space first stays for Up");
    struct stat st;
    char        path[512];
    snprintf(path, sizeof path, "%s/state/zyterm/null.history", g_dir);
    ASSERT(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "only for its owner");

    /* A password is kept nowhere. */
    const char *const prompts[] = {"Password: ", "\033[1mroot@board's password:\033[0m ",
                                   "Enter passphrase for key: ", "SIM PIN: ", "Kennwort: "};
    for (int i = 0; i < 5; i++) {
        rx_deliver(c, (const unsigned char *)prompts[i], strlen(prompts[i]));
        send_line(c, "hunter2");
        rx_deliver(c, (const unsigned char *)"\r\n# ", 4);
    }
    ASSERT(c->tui.hist_count == 3 && !strstr(slurp("state/zyterm/null.history"), "hunter"),
           "a password is not remembered");
    send_line(c, "ls");
    ASSERT(strstr(slurp("state/zyterm/null.history"), "ls\n") != NULL, "after the login again");

    /* A second zyterm on the same kind of port, at the same time. */
    zt_ctx *d = new_ctx("/dev/null");
    ASSERT(d->tui.hist_count == 3 && !strcmp(history_at(d, 1), "ls"), "loaded");
    send_line(d, "from d");
    send_line(c, "from c");
    ASSERT(strstr(slurp("state/zyterm/null.history"), "from d\nfrom c\n") != NULL, "both");
    drop_ctx(d);
    drop_ctx(c);

    /* Another port has its own; a pseudo-terminal can't be told apart. */
    c = new_ctx("/dev/zero");
    ASSERT(c->tui.hist_count == 0, "another port");
    drop_ctx(c);
    c = new_ctx("/dev/ttyUSB99");
    ASSERT(!c->ext.history_file[0], "waits for an adapter that isn't there");
    send_line(c, "early");
    ASSERT(c->tui.hist_count == 1, "and works without a file");
    drop_ctx(c);

    c                 = new_ctx("/dev/zero");
    c->ext.history_on = false;
    send_line(c, "quiet");
    ASSERT(!*slurp("state/zyterm/zero.history"), "off means off");
    drop_ctx(c);

    /* It doesn't grow for ever, and the newest lines stay. */
    c = new_ctx("/dev/zero");
    char b[32];
    for (int i = 0; i < 2500; i++) {
        snprintf(b, sizeof b, "cmd %d", i);
        send_line(c, b);
    }
    const char *s = slurp("state/zyterm/zero.history");
    ASSERT(lines_in(s) <= 1000 && lines_in(s) >= 900, "at most 1000 lines");
    ASSERT(strstr(s, "cmd 2499\n") && !strstr(s, "cmd 1\n"), "the newest ones");
    drop_ctx(c);

    /* What somebody put in the file can't reach the screen as a command. */
    snprintf(path, sizeof path, "%s/state/zyterm/random.history", g_dir);
    FILE *f = fopen(path, "w");
    fputs("a\033[2Jb\n\n\x01\nlast", f);
    fclose(f);
    chmod(path, 0644);
    c = new_ctx("/dev/random");
    ASSERT(c->tui.hist_count == 2 && !strcmp(history_at(c, 2), "a[2Jb") &&
               !strcmp(history_at(c, 1), "last"),
           "cleaned");
    ASSERT(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "made private");
    drop_ctx(c);
}

static const char *screen(zt_ctx *c) {
    ob_flush();
    g_len = 0;
    fuzzy_draw(c);
    ob_flush();
    g_cap[g_len] = '\0';
    return g_cap;
}
static void keys(zt_ctx *c, const char *s) {
    handle_stdin_chunk(c, (const unsigned char *)s, strlen(s));
}
static bool line_is(const zt_ctx *c, const char *s) {
    return c->tui.input_len == strlen(s) && !memcmp(c->tui.input_buf, s, strlen(s));
}

static void test_finder(void) {
    char path[512];
    snprintf(path, sizeof path, "%s/cfg/zyterm", g_dir);
    zt_make_parent(strcat(path, "/snippets"));
    FILE *f = fopen(path, "w");
    fputs("# mine\n\nnet = setenv ipaddr 10.0.0.2; ping 10.0.0.1\n  flash all=run update a=b \n"
          "broken line\n= no name\nempty =\n",
          f);
    fclose(f);

    zt_ctx *c         = new_ctx("/dev/null");
    c->ext.history_on = false;
    history_free(c);
    c->tui.hist_count = c->tui.hist_head = 0;
    for (int i = 0; i < 12; i++) {
        char b[32];
        snprintf(b, sizeof b, "line %d", i);
        send_line(c, b);
    }
    send_line(c, "line 3");
    keys(c, "\x01.");
    ASSERT(c->tui.fuzzy_mode && c->tui.snip_count == 2, "two snippets");
    ASSERT(!strcmp(fuzzy_current(c), "setenv ipaddr 10.0.0.2; ping 10.0.0.1"), "come first");
    const char *s = screen(c);
    ASSERT(strstr(s, "1 of 14") && strstr(s, "line 3") && strstr(s, "line 5") &&
               !strstr(s, "line 4"),
           "ten of them, a repeated line once");
    keys(c, "\033[B");
    ASSERT(!strcmp(fuzzy_current(c), "run update a=b"), "Down; only the first = counts");
    for (int i = 0; i < 30; i++)
        keys(c, "\033[B");
    ASSERT(!strcmp(fuzzy_current(c), "line 0") && strstr(screen(c), "14 of 14"), "scrolls");
    keys(c, "\033OA\x10\x0e");
    ASSERT(!strcmp(fuzzy_current(c), "line 1"), "Up, Ctrl+P, Ctrl+N");
    keys(c, "flash");
    ASSERT(!strcmp(fuzzy_current(c), "run update a=b"), "by the name of a snippet");
    keys(c, "\r");
    ASSERT(!c->tui.fuzzy_mode && line_is(c, "run update a=b"), "into the input line, not sent");
    keys(c, "\x15\x01.ln7");
    ASSERT(!strcmp(fuzzy_current(c), "line 7"), "letters in order are enough");
    keys(c, "zzz\r");
    ASSERT(line_is(c, ""), "nothing found, nothing used");
    drop_ctx(c);
}

int main(void) {
    int null = open("/dev/null", O_RDWR);
    dup2(null, STDOUT_FILENO);
    ASSERT(mkdtemp(g_dir) != NULL, "temp dir");
    char p[64];
    snprintf(p, sizeof p, "%s/state", g_dir);
    setenv("XDG_STATE_HOME", p, 1);
    snprintf(p, sizeof p, "%s/cfg", g_dir);
    setenv("XDG_CONFIG_HOME", p, 1);
    ob_set_record_callback(tap);
    test_file();
    test_finder();
    snprintf(p, sizeof p, "rm -rf %s", g_dir);
    ASSERT(system(p) == 0, "clean up");
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
