/**
 * @file script.c
 * @brief Scripts that send, wait for answers and decide (ADR-0013).
 *
 * A script is parsed completely before it starts, into a flat list of steps:
 *
 *     expect { /login/ goto l     becomes     EXPECT  with one target per case
 *              timeout fail "x" }             each case's command, then a JUMP
 *
 * script_tick() runs steps until one has to wait, at most STEPS_PER_TICK of them,
 * and never blocks (INVARIANTS §3). Received bytes go to a fixed window through
 * script_rx(); `expect` searches it and consumes what it matched, so an answer
 * that arrives before its `expect` is not lost.
 *
 * Text from the device is data. It can end up in variables, and from there in
 * `send` or `log`, but `run` hands variables to the shell through the environment
 * and never puts them into the command.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/ext.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <regex.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define WINDOW         65536 /* received text that `expect` can still see */
#define OVERLAP        4096  /* longest text one pattern can match        */
#define STEPS_PER_TICK 1000
#define MAX_STEPS      20000
#define MAX_VARS       64
#define MAX_DEPTH      32 /* of call and of include */
#define MAX_ERRORS     20
#define VALUE_MAX      4096
#define LINE_MAX_      4096

/* ------------------------------ program ----------------------------------- */

/* A text with variables in it: literal pieces and names, in order. */
typedef struct {
    bool   var;
    char  *s;
    size_t n;
} piece;
typedef struct {
    piece *p;
    int    n;
} text;

typedef struct {
    regex_t re;
    bool    used;
    char   *src; /* for messages */
    int     target;
} pattern;

typedef enum {
    S_SEND,
    S_EXPECT,
    S_TIMEOUT,
    S_SLEEP,
    S_SET,
    S_IF, /* false: go to `target` */
    S_JUMP,
    S_CALL,
    S_RETURN,
    S_LINE, /* DTR or RTS */
    S_BREAK,
    S_BAUD,
    S_SENDFILE,
    S_LOG,
    S_PRINT,
    S_RUN,
    S_EXIT,
    S_FAIL,
} kind;

typedef struct {
    kind     k;
    int      file, line;
    text     a, b;
    char     name[32]; /* variable, label or operator */
    int      target;   /* step number; for EXPECT the one after timeout, or -1 */
    int      ms, arg;
    pattern *cases;
    int      ncases;
} step;

typedef struct {
    char name[32];
    int  at;
} label;

typedef struct {
    char  name[32];
    char *val;
} variable;

struct zt_script {
    step  *steps;
    int    n, cap;
    label *labels;
    int    nlabels;
    char  *files[MAX_DEPTH * 2];
    int    nfiles;
    int    errors;

    /* running */
    variable        vars[MAX_VARS];
    int             nvars;
    char           *group[10]; /* $0 … $9 of the last match */
    int             pc, stack[MAX_DEPTH], depth;
    int             timeout_ms;
    bool            waiting; /* the step at pc has started and is not done */
    struct timespec since;
    char            win[WINDOW];
    size_t          len, scanned;
    int             esc;    /* 1 after ESC, 2 inside CSI, 3 inside OSC */
    bool            bol;    /* the window starts at the beginning of a line */
    bool            inside; /* a step is running: no second script_tick() */
    pid_t           pid;
    int             out;
    bool            done;
    int             rc;
    char            why[512];
};
typedef struct zt_script script;

/* ------------------------------ parser ------------------------------------ */

__attribute__((format(printf, 4, 5))) static void bad(script *s, int file, int line,
                                                      const char *fmt, ...) {
    if (s->errors++ >= MAX_ERRORS) return;
    char    msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s:%d: %s\n", s->files[file], line, msg);
}

typedef struct {
    const char *p; /* rest of the line */
    int         file, line;
} cursor;

static void skip(cursor *c) {
    while (*c->p == ' ' || *c->p == '\t')
        c->p++;
    if (*c->p == '#') c->p += strlen(c->p);
}

static bool at_end(cursor *c) {
    skip(c);
    return *c->p == 0;
}

static bool name_char(char ch, bool first) {
    return (ch >= 'a' && ch <= 'z') || ch == '_' || (!first && ch >= '0' && ch <= '9');
}

/* A bare word of letters, digits and -._ */
static bool word(cursor *c, char *out, size_t cap) {
    skip(c);
    size_t n = 0;
    while (isalnum((unsigned char)*c->p) || (*c->p && strchr("-._", *c->p))) {
        if (n + 1 < cap) out[n++] = *c->p;
        c->p++;
    }
    out[n] = 0;
    return n > 0;
}

static void *grow(void *p, size_t n) {
    void *q = realloc(p, n);
    if (!q) zt_die("zyterm: out of memory (script)");
    return q;
}

static void add_piece(text *t, bool var, const char *p, size_t n) {
    if (!var && n == 0) return;
    t->p     = grow(t->p, (size_t)(t->n + 1) * sizeof *t->p);
    piece *x = &t->p[t->n++];
    x->var   = var;
    x->n     = n;
    x->s     = memcpy(grow(NULL, n + 1), p, n);
    x->s[n]  = 0;
}

static int hex(char ch) {
    return ch >= '0' && ch <= '9'                     ? ch - '0'
           : tolower(ch) >= 'a' && tolower(ch) <= 'f' ? tolower(ch) - 'a' + 10
                                                      : -1;
}

/* A text argument: "double quotes" with escapes and $variables, 'single quotes'
 * as they are, or one bare word with $variables. @p vars false keeps $ as it is
 * (the shell command of `run`). */
static bool parse_text(script *s, cursor *c, text *t, bool vars) {
    skip(c);
    char   lit[LINE_MAX_];
    size_t n = 0;
    char   q = *c->p == '"' || *c->p == '\'' ? *c->p : 0;
    if (!*c->p) {
        bad(s, c->file, c->line, "a text is missing here");
        return false;
    }
    if (q) c->p++;
    for (;; c->p++) {
        char ch = *c->p;
        if (!ch || (!q && (ch == ' ' || ch == '\t'))) {
            if (!q) break;
            bad(s, c->file, c->line, "the closing %c is missing", q);
            return false;
        }
        if (ch == q) {
            c->p++;
            break;
        }
        if (q != '\'' && ch == '\\' && c->p[1]) {
            static const char from[] = "rntae0\\\"$", to[] = "\r\n\t\a\033\0\\\"$";
            const char       *f = strchr(from, *++c->p);
            if (!vars && *c->p == '$') lit[n++] = '\\'; /* for the shell to see */
            if (f)
                lit[n++] = to[f - from];
            else if (*c->p == 'x' && hex(c->p[1]) >= 0 && hex(c->p[2]) >= 0) {
                lit[n++] = (char)(hex(c->p[1]) * 16 + hex(c->p[2]));
                c->p += 2;
            } else {
                bad(s, c->file, c->line, "unknown escape \\%c", *c->p);
                return false;
            }
        } else if (q != '\'' && vars && ch == '$') {
            const char *b  = c->p + 1;
            bool        br = *b == '{';
            if (br) b++;
            const char *e = b;
            if (*e >= '0' && *e <= '9')
                e++;
            else
                while (name_char(*e, e == b))
                    e++;
            if (e == b || e - b > 31 || (br && *e != '}')) {
                bad(s, c->file, c->line,
                    "no variable name after $ (write \\$ for a dollar sign)");
                return false;
            }
            add_piece(t, false, lit, n);
            n = 0;
            add_piece(t, true, b, (size_t)(e - b));
            c->p = e - (br ? 0 : 1);
        } else
            lit[n++] = ch;
        if (n >= sizeof lit - 2) {
            bad(s, c->file, c->line, "this text is too long");
            return false;
        }
    }
    add_piece(t, false, lit, n);
    return true;
}

/* 500ms, 2s, 1.5s, 3m; a plain number is seconds. -1 when it is none. */
static int parse_duration(cursor *c) {
    skip(c);
    char  *e;
    double v = isdigit((unsigned char)*c->p) ? strtod(c->p, &e) : -1;
    if (v < 0) return -1;
    c->p = e;
    if (!strncmp(c->p, "ms", 2))
        c->p += 2;
    else if (*c->p == 'm')
        v *= 60000, c->p++;
    else {
        v *= 1000;
        if (*c->p == 's') c->p++;
    }
    return v > 86400000 || (*c->p && !strchr(" \t#", *c->p)) ? -1 : (int)v;
}

/* /regular expression/ with an optional i, or a quoted text to find as it is. */
static bool parse_pattern(script *s, cursor *c, pattern *p) {
    char   src[LINE_MAX_];
    size_t n     = 0;
    int    flags = REG_EXTENDED | REG_NEWLINE;
    skip(c);
    if (*c->p == '/') {
        for (c->p++; *c->p && *c->p != '/'; c->p++) {
            if (*c->p == '\\' && c->p[1]) {
                /* POSIX knows none of these. */
                static const char        f[] = "rntedws/";
                static const char *const t[] = {"",      "\n",           "\t",    "\033",
                                                "[0-9]", "[A-Za-z0-9_]", "[ \t]", "/"};
                const char              *k   = strchr(f, *++c->p);
                if (k)
                    n += (size_t)snprintf(src + n, 16, "%s", t[k - f]);
                else
                    src[n++] = '\\', src[n++] = *c->p;
            } else
                src[n++] = *c->p;
            if (n > sizeof src - 32) break;
        }
        if (*c->p != '/') {
            bad(s, c->file, c->line, "the closing / is missing");
            return false;
        }
        c->p++;
        if (*c->p == 'i') flags |= REG_ICASE, c->p++;
    } else if (*c->p == '"' || *c->p == '\'') {
        text t = {0};
        if (!parse_text(s, c, &t, false)) return false;
        for (size_t i = 0; t.n && i < t.p[0].n && n < sizeof src - 4; i++) {
            char ch = t.p[0].s[i];
            if (ch == '\r') continue; /* not in the window either */
            if (strchr("\\^$.[]|()*+?{}", ch)) src[n++] = '\\';
            src[n++] = ch;
        }
        if (t.n) free(t.p[0].s);
        free(t.p);
    } else {
        bad(s, c->file, c->line, "expected /pattern/ or \"text\"");
        return false;
    }
    src[n] = 0;
    if (!n) {
        bad(s, c->file, c->line, "the pattern is empty");
        return false;
    }
    int e = regcomp(&p->re, src, flags);
    if (e) {
        char m[128];
        regerror(e, &p->re, m, sizeof m);
        bad(s, c->file, c->line, "bad pattern: %s", m);
        return false;
    }
    if (regexec(&p->re, "", 0, NULL, 0) == 0) {
        regfree(&p->re);
        bad(s, c->file, c->line, "this pattern matches nothing at all, so it would never wait");
        return false;
    }
    p->used = true;
    p->src  = strdup(src);
    return true;
}

static step *add_step(script *s, kind k, const cursor *c) {
    if (s->n == s->cap) s->steps = grow(s->steps, (size_t)(s->cap += 64) * sizeof *s->steps);
    step *x = &s->steps[s->n++];
    memset(x, 0, sizeof *x);
    x->k      = k;
    x->file   = c->file;
    x->line   = c->line;
    x->target = -1;
    return x;
}

typedef struct {
    FILE *f;
    int   file, line;
    int   depth;
} source;

static bool next_line(script *s, source *in, char *buf, cursor *c) {
    if (!fgets(buf, LINE_MAX_, in->f)) return false;
    in->line++;
    size_t n = strlen(buf);
    if (n == LINE_MAX_ - 1 && buf[n - 1] != '\n') {
        bad(s, in->file, in->line, "this line is too long");
        for (int ch; (ch = fgetc(in->f)) != EOF && ch != '\n';) {}
    }
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
        buf[--n] = 0;
    *c = (cursor){.p = buf, .file = in->file, .line = in->line};
    return true;
}

static void parse_file(script *s, const char *path, int depth, const cursor *from);
static void parse_command(script *s, cursor *c, source *in, bool nested);

static void parse_expect(script *s, cursor *c, source *in, bool nested) {
    int at                       = s->n;
    add_step(s, S_EXPECT, c)->ms = -1;
    skip(c);
    if (*c->p != '{') {
        pattern p = {.target = at + 1};
        if (!parse_pattern(s, c, &p)) {
            free(p.src);
            return;
        }
        step *x   = &s->steps[at];
        x->cases  = memcpy(grow(NULL, sizeof p), &p, sizeof p);
        x->ncases = 1;
        char w[16];
        if (!at_end(c) && (!word(c, w, sizeof w) || strcmp(w, "timeout") ||
                           (s->steps[at].ms = parse_duration(c)) < 0))
            bad(s, c->file, c->line, "only `timeout 5s` can follow the pattern");
        return;
    }
    c->p++;
    if (nested || !at_end(c)) {
        bad(s, c->file, c->line,
            nested ? "a { block can't be used here; use goto or call"
                   : "put each case on its own line after {");
        return;
    }
    int  ends[64], nends = 0, open = c->line;
    char buf[LINE_MAX_];
    for (;;) {
        cursor l;
        if (!next_line(s, in, buf, &l)) {
            bad(s, c->file, open, "the closing } is missing");
            return;
        }
        if (at_end(&l)) continue;
        if (*l.p == '}') {
            l.p++;
            if (!at_end(&l)) bad(s, l.file, l.line, "nothing can follow }");
            break;
        }
        if (nends == 64) {
            bad(s, l.file, l.line, "too many cases");
            return;
        }
        if (isalpha((unsigned char)*l.p)) {
            char w[16];
            if (!word(&l, w, sizeof w) || strcmp(w, "timeout")) {
                bad(s, l.file, l.line, "a case starts with /pattern/, \"text\" or timeout");
                continue;
            }
            skip(&l);
            if (isdigit((unsigned char)*l.p) && (s->steps[at].ms = parse_duration(&l)) < 0)
                bad(s, l.file, l.line, "not a duration");
            s->steps[at].target = s->n;
        } else {
            pattern p = {.target = s->n};
            if (!parse_pattern(s, &l, &p)) {
                free(p.src);
                continue;
            }
            step *x               = &s->steps[at];
            x->cases              = grow(x->cases, (size_t)(x->ncases + 1) * sizeof p);
            x->cases[x->ncases++] = p;
        }
        if (!at_end(&l)) parse_command(s, &l, in, true);
        ends[nends++] = s->n;
        add_step(s, S_JUMP, &l);
    }
    for (int i = 0; i < nends; i++)
        s->steps[ends[i]].target = s->n;
    if (!s->steps[at].ncases) bad(s, c->file, open, "expect needs at least one pattern");
}

static void parse_line_cmd(script *s, cursor *c, int bit) {
    char w[16];
    word(c, w, sizeof w);
    if (!strcmp(w, "pulse")) { /* invert, wait, invert */
        int ms = at_end(c) ? 100 : parse_duration(c);
        if (ms < 0) bad(s, c->file, c->line, "not a duration");
        for (int i = 0; i < 3; i++) {
            step *x   = add_step(s, i == 1 ? S_SLEEP : S_LINE, c);
            x->ms     = ms;
            x->arg    = bit;
            x->target = 2;
        }
    } else if (!strcmp(w, "on") || !strcmp(w, "off")) {
        step *x   = add_step(s, S_LINE, c);
        x->arg    = bit;
        x->target = w[1] == 'n';
    } else
        bad(s, c->file, c->line, "expected on, off or pulse");
}

/* One command. @p nested: after `if` or a pattern, where no block fits. */
static void parse_command(script *s, cursor *c, source *in, bool nested) {
    char w[32];
    int  errors = s->errors;
    if (!word(c, w, sizeof w)) {
        bad(s, c->file, c->line, "expected a command");
        return;
    }
    if (!strcmp(w, "send"))
        parse_text(s, c, &add_step(s, S_SEND, c)->a, true);
    else if (!strcmp(w, "expect"))
        parse_expect(s, c, in, nested);
    else if (!strcmp(w, "timeout") || !strcmp(w, "sleep")) {
        step *x = add_step(s, *w == 't' ? S_TIMEOUT : S_SLEEP, c);
        if ((x->ms = parse_duration(c)) < 0)
            bad(s, c->file, c->line, "expected a duration such as 500ms, 10s or 2m");
    } else if (!strcmp(w, "set")) {
        step *x = add_step(s, S_SET, c);
        if (!word(c, x->name, sizeof x->name) || !name_char(x->name[0], true) ||
            strspn(x->name, "abcdefghijklmnopqrstuvwxyz0123456789_") != strlen(x->name))
            bad(s, c->file, c->line, "a variable name has only a-z, 0-9 and _");
        else
            parse_text(s, c, &x->a, true);
    } else if (!strcmp(w, "if")) {
        int   at = s->n;
        step *x  = add_step(s, S_IF, c);
        if (!parse_text(s, c, &x->a, true)) return;
        skip(c);
        static const char *const ops[] = {"==", "!=", "<=", ">=", "<", ">", "~"};
        int                      o     = 0;
        while (o < 7 && strncmp(c->p, ops[o], strlen(ops[o])))
            o++;
        if (o == 7) {
            bad(s, c->file, c->line, "expected ==, !=, <, >, <=, >= or ~");
            return;
        }
        c->p += strlen(ops[o]);
        snprintf(x->name, sizeof x->name, "%s", ops[o]);
        if (*ops[o] == '~') {
            pattern p  = {0};
            bool    ok = parse_pattern(s, c, &p);
            x->cases   = memcpy(grow(NULL, sizeof p), &p, sizeof p);
            x->ncases  = 1;
            if (!ok) return;
        } else if (!parse_text(s, c, &x->b, true))
            return;
        if (at_end(c))
            bad(s, c->file, c->line, "a command is missing after the condition");
        else
            parse_command(s, c, in, true);
        s->steps[at].target = s->n;
    } else if (!strcmp(w, "goto") || !strcmp(w, "call")) {
        step *x = add_step(s, *w == 'g' ? S_JUMP : S_CALL, c);
        if (!word(c, x->name, sizeof x->name)) bad(s, c->file, c->line, "which label?");
    } else if (!strcmp(w, "label")) {
        label l = {.at = s->n};
        if (nested || !word(c, l.name, sizeof l.name)) {
            bad(s, c->file, c->line,
                nested ? "a label needs its own line" : "the label needs a name");
            return;
        }
        for (int i = 0; i < s->nlabels; i++)
            if (!strcmp(s->labels[i].name, l.name))
                bad(s, c->file, c->line, "label %s exists already", l.name);
        s->labels               = grow(s->labels, (size_t)(s->nlabels + 1) * sizeof l);
        s->labels[s->nlabels++] = l;
    } else if (!strcmp(w, "return"))
        add_step(s, S_RETURN, c);
    else if (!strcmp(w, "dtr") || !strcmp(w, "rts"))
        parse_line_cmd(s, c, *w == 'd' ? TIOCM_DTR : TIOCM_RTS);
    else if (!strcmp(w, "break"))
        add_step(s, S_BREAK, c);
    else if (!strcmp(w, "baud")) {
        step *x = add_step(s, S_BAUD, c);
        char  v[16];
        word(c, v, sizeof v);
        x->arg = atoi(v);
        if (x->arg <= 0) bad(s, c->file, c->line, "expected a baud rate");
    } else if (!strcmp(w, "sendfile")) {
        step *x = add_step(s, S_SENDFILE, c);
        if (!parse_text(s, c, &x->a, true)) return;
        static const char *const protos[] = {"ymodem", "xmodem", "zmodem", "text"};
        char                     v[16]    = "ymodem";
        if (!at_end(c)) word(c, v, sizeof v);
        while (x->arg < 4 && strcmp(v, protos[x->arg]))
            x->arg++;
        if (x->arg == 4) bad(s, c->file, c->line, "expected ymodem, xmodem, zmodem or text");
    } else if (!strcmp(w, "log"))
        parse_text(s, c, &add_step(s, S_LOG, c)->a, true);
    else if (!strcmp(w, "print"))
        parse_text(s, c, &add_step(s, S_PRINT, c)->a, true);
    else if (!strcmp(w, "run"))
        parse_text(s, c, &add_step(s, S_RUN, c)->a, false);
    else if (!strcmp(w, "exit")) {
        step *x = add_step(s, S_EXIT, c);
        char  v[8];
        if (!at_end(c)) {
            word(c, v, sizeof v);
            x->arg = atoi(v);
            if (strspn(v, "0123456789") != strlen(v) || x->arg > 255)
                bad(s, c->file, c->line, "the exit status is a number up to 255");
        }
    } else if (!strcmp(w, "fail"))
        parse_text(s, c, &add_step(s, S_FAIL, c)->a, true);
    else if (!strcmp(w, "include")) {
        text t = {0};
        if (nested)
            bad(s, c->file, c->line, "include needs its own line");
        else if (parse_text(s, c, &t, false)) {
            char        full[PATH_MAX];
            const char *me = s->files[c->file], *slash = strrchr(me, '/');
            const char *p = t.n ? t.p[0].s : "";
            if (*p == '/' || !slash)
                snprintf(full, sizeof full, "%s", p);
            else
                snprintf(full, sizeof full, "%.*s/%s", (int)(slash - me), me, p);
            parse_file(s, full, in->depth + 1, c);
        }
        if (t.n) free(t.p[0].s);
        free(t.p);
    } else
        bad(s, c->file, c->line, "unknown command: %s", w);
    if (s->errors == errors && !at_end(c)) bad(s, c->file, c->line, "unexpected: %s", c->p);
}

static void parse_file(script *s, const char *path, int depth, const cursor *from) {
    FILE *f = depth < MAX_DEPTH && s->nfiles < MAX_DEPTH * 2 ? fopen(path, "re") : NULL;
    if (!f) {
        const char *why = depth >= MAX_DEPTH || s->nfiles >= MAX_DEPTH * 2 ? "too many includes"
                                                                           : strerror(errno);
        if (from)
            bad(s, from->file, from->line, "%s: %s", path, why);
        else {
            fprintf(stderr, "zyterm: %s: %s\n", path, why);
            s->errors++;
        }
        return;
    }
    source in             = {.f = f, .file = s->nfiles, .depth = depth};
    s->files[s->nfiles++] = strdup(path);
    char   buf[LINE_MAX_];
    cursor c;
    while (next_line(s, &in, buf, &c)) {
        if (!at_end(&c)) parse_command(s, &c, &in, false);
        if (s->n > MAX_STEPS) {
            bad(s, c.file, c.line, "the script is too long");
            break;
        }
    }
    fclose(f);
}

static void resolve(script *s) {
    for (int i = 0; i < s->n; i++) {
        step *x = &s->steps[i];
        if ((x->k != S_JUMP && x->k != S_CALL) || !x->name[0]) continue;
        for (int k = 0; k < s->nlabels; k++)
            if (!strcmp(s->labels[k].name, x->name)) x->target = s->labels[k].at;
        if (x->target < 0) bad(s, x->file, x->line, "there is no label %s", x->name);
    }
}

static void free_text(text *t) {
    for (int i = 0; i < t->n; i++)
        free(t->p[i].s);
    free(t->p);
}

static void child_stop(script *s);

static void script_free(script *s) {
    if (!s) return;
    child_stop(s);
    for (int i = 0; i < s->n; i++) {
        step *x = &s->steps[i];
        free_text(&x->a);
        free_text(&x->b);
        for (int k = 0; k < x->ncases; k++) {
            if (x->cases[k].used) regfree(&x->cases[k].re);
            free(x->cases[k].src);
        }
        free(x->cases);
    }
    free(s->steps);
    free(s->labels);
    for (int i = 0; i < s->nfiles; i++)
        free(s->files[i]);
    for (int i = 0; i < s->nvars; i++)
        free(s->vars[i].val);
    for (int i = 0; i < 10; i++)
        free(s->group[i]);
    free(s);
}

static script *script_parse(const char *path) {
    script *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->out        = -1;
    s->bol        = true;
    s->timeout_ms = 10000;
    parse_file(s, path, 0, NULL);
    if (!s->errors) resolve(s);
    if (!s->errors && !s->n) {
        fprintf(stderr, "zyterm: %s: the script has no commands\n", path);
        s->errors++;
    }
    if (s->errors) {
        script_free(s);
        return NULL;
    }
    return s;
}

int script_check(const char *path) {
    script *s = script_parse(path);
    if (!s) return 1;
    printf("%s: OK\n", path);
    script_free(s);
    return 0;
}

/* ------------------------------ running ----------------------------------- */

static void finish(script *s, int rc, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void finish(script *s, int rc, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->why, sizeof s->why, fmt, ap);
    va_end(ap);
    s->done = true;
    s->rc   = rc;
}

static const char *where(const script *s, char buf[PATH_MAX]) {
    const step *x    = &s->steps[s->pc];
    const char *base = strrchr(s->files[x->file], '/');
    snprintf(buf, PATH_MAX, "%s:%d", base ? base + 1 : s->files[x->file], x->line);
    return buf;
}

/* Stop the script with an error at the current step. */
__attribute__((format(printf, 2, 3))) static void die(script *s, const char *fmt, ...) {
    char    msg[400], at[PATH_MAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    finish(s, 1, "%.90s: %s", where(s, at), msg);
}

static const char *lookup(const script *s, const char *name) {
    if (name[0] >= '0' && name[0] <= '9') return s->group[name[0] - '0'];
    for (int i = 0; i < s->nvars; i++)
        if (!strcmp(s->vars[i].name, name)) return s->vars[i].val;
    return NULL;
}

static bool assign(script *s, const char *name, const char *val) {
    variable *v = NULL;
    for (int i = 0; i < s->nvars && !v; i++)
        if (!strcmp(s->vars[i].name, name)) v = &s->vars[i];
    if (!v) {
        if (s->nvars == MAX_VARS) {
            die(s, "more than %d variables", MAX_VARS);
            return false;
        }
        v = &s->vars[s->nvars++];
        snprintf(v->name, sizeof v->name, "%s", name);
        v->val = NULL;
    }
    char *copy = strdup(val); /* val may be the old value */
    free(v->val);
    v->val = copy;
    return copy != NULL;
}

/* Put the pieces together. Returns the length, or -1 after an error. */
static ssize_t build(script *s, const text *t, char out[VALUE_MAX]) {
    size_t n = 0;
    for (int i = 0; i < t->n; i++) {
        const piece *p = &t->p[i];
        const char  *v = p->var ? lookup(s, p->s) : p->s;
        if (!v) {
            die(s, "$%s has no value", p->s);
            return -1;
        }
        size_t k = p->var ? strlen(v) : p->n;
        if (n + k >= VALUE_MAX) {
            die(s, "the text is longer than %d bytes", VALUE_MAX - 1);
            return -1;
        }
        memcpy(out + n, v, k);
        n += k;
    }
    out[n] = 0;
    return (ssize_t)n;
}

void script_rx(zt_ctx *c, const unsigned char *buf, size_t n) {
    script *s = c->ext.script;
    if (!s) return;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = buf[i];
        /* Colours would hide a prompt from a pattern, CR its end of line. */
        if (s->esc == 1) {
            s->esc = b == '[' ? 2 : b == ']' ? 3 : 0;
            continue;
        }
        if (s->esc && (b == '\n' || b == 0x1B)) s->esc = 0;
        if (s->esc == 2) {
            if (b >= 0x40 && b <= 0x7E) s->esc = 0;
            continue;
        }
        if (s->esc == 3) {
            if (b == 0x07) s->esc = 0;
            continue;
        }
        if (b == 0x1B) {
            s->esc = 1;
            continue;
        }
        if (b == '\r' || b == 0) continue;
        if (s->len == WINDOW) { /* forget the older half */
            size_t cut = WINDOW / 2;
            s->bol     = s->win[cut - 1] == '\n';
            memmove(s->win, s->win + cut, WINDOW - cut);
            s->len -= cut;
            s->scanned = s->scanned > cut ? s->scanned - cut : 0;
        }
        s->win[s->len++] = (char)b;
    }
}

/* Look for the case that matches first. On a hit, sets $0 … $9 and consumes. */
static int search(script *s, const step *x) {
    regmatch_t best[10];
    int        hit  = -1;
    size_t     from = s->scanned > OVERLAP ? s->scanned - OVERLAP : 0;
    for (int i = 0; i < x->ncases; i++) {
        regmatch_t m[10];
        m[0].rm_so = 0;
        m[0].rm_eo = (regoff_t)(s->len - from);
        bool bol   = from ? s->win[from - 1] == '\n' : s->bol;
        /* The end of the window is not the end of a line: more may follow. */
        int flags = REG_STARTEND | REG_NOTEOL | (bol ? 0 : REG_NOTBOL);
        if (regexec(&x->cases[i].re, s->win + from, 10, m, flags) != 0) continue;
        if (hit >= 0 && m[0].rm_so >= best[0].rm_so) continue;
        hit = i;
        memcpy(best, m, sizeof best);
    }
    s->scanned = s->len;
    if (hit < 0) return -1;
    for (int i = 0; i < 10; i++) {
        free(s->group[i]);
        regoff_t a = best[i].rm_so, e = best[i].rm_eo;
        if (a >= 0 && e - a >= VALUE_MAX) e = a + VALUE_MAX - 1;
        s->group[i] = a < 0 ? strdup("") : strndup(s->win + from + a, (size_t)(e - a));
    }
    size_t end = from + (size_t)best[0].rm_eo;
    s->bol     = end ? s->win[end - 1] == '\n' : s->bol;
    memmove(s->win, s->win + end, s->len - end);
    s->len -= end;
    s->scanned = 0;
    return hit;
}

static int elapsed_ms(const script *s) {
    struct timespec t;
    now(&t);
    return (int)(ts_diff_sec(&t, &s->since) * 1000.0);
}

/* ---- run ---- */

extern char **environ;

static bool   child_start(script *s, const char *cmd) {
    int p[2];
    if (zt_pipe2(p, O_CLOEXEC) != 0) return false;
    /* Built before fork(): see ZT-059. Variables become environment variables of
     * the same name, and $1 … $9 the shell's own. */
    size_t ne = 0, k = 0;
    while (environ[ne])
        ne++;
    char **env = calloc(ne + (size_t)s->nvars + 1, sizeof *env);
    char  *argv[14];
    int    na  = 0;
    argv[na++] = (char *)"sh";
    argv[na++] = (char *)"-c";
    argv[na++] = (char *)cmd;
    argv[na++] = (char *)"zyterm";
    for (int i = 1; i < 10; i++)
        argv[na++] = s->group[i] ? s->group[i] : (char *)"";
    argv[na] = NULL;
    if (!env) {
        close(p[0]);
        close(p[1]);
        return false;
    }
    for (int i = 0; i < s->nvars; i++)
        if (asprintf(&env[k], "%s=%s", s->vars[i].name, s->vars[i].val) > 0) k++;
    size_t own = k;
    for (size_t i = 0; i < ne; i++)
        if (!(environ[i][0] >= 'a' && environ[i][0] <= 'z')) env[k++] = environ[i];
    env[k]    = NULL;
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
        dup2(nul, STDIN_FILENO);
        dup2(p[1], STDOUT_FILENO);
        if (zt_g_ui_active) dup2(nul, STDERR_FILENO); /* it would land on the screen */
        zt_child_reset_signals();
        execve("/bin/sh", argv, env);
        _exit(127);
    }
    for (size_t i = 0; i < own; i++)
        free(env[i]);
    free(env);
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        return false;
    }
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    s->pid = pid;
    s->out = p[0];
    assign(s, "output", "");
    return true;
}

static void child_read(script *s) {
    char        buf[VALUE_MAX];
    const char *old = lookup(s, "output");
    size_t      n   = old ? strlen(old) : 0;
    memcpy(buf, old ? old : "", n);
    for (int i = 0; i < 64; i++) {
        char    junk[512];
        bool    room = n < sizeof buf - 1;
        ssize_t r =
            read(s->out, room ? buf + n : junk, room ? sizeof buf - 1 - n : sizeof junk);
        if (r <= 0) break;
        if (room) n += (size_t)r;
    }
    buf[n] = 0;
    assign(s, "output", buf);
}

/* Returns true when the command has ended. */
static bool child_poll(script *s) {
    int st = 0;
    child_read(s);
    pid_t r = waitpid(s->pid, &st, WNOHANG);
    if (r == 0) return false;
    child_read(s);
    close(s->out);
    s->out = -1;
    s->pid = 0;
    char v[16], out[VALUE_MAX];
    snprintf(v, sizeof v, "%d",
             r < 0           ? 127
             : WIFEXITED(st) ? WEXITSTATUS(st)
                             : 128 + WTERMSIG(st));
    assign(s, "status", v);
    snprintf(out, sizeof out, "%s", lookup(s, "output"));
    size_t n = strlen(out);
    while (n && out[n - 1] == '\n')
        out[--n] = 0;
    assign(s, "output", out);
    return true;
}

static void child_stop(script *s) {
    if (s->pid > 0) {
        kill(-s->pid, SIGTERM);
        for (int i = 0; i < 20 && waitpid(s->pid, NULL, WNOHANG) == 0; i++) {
            if (i == 18) kill(-s->pid, SIGKILL);
            usleep(10000);
        }
        s->pid = 0;
    }
    if (s->out >= 0) close(s->out);
    s->out = -1;
}

/* ---- steps ---- */

static bool condition(script *s, const step *x) {
    char a[VALUE_MAX], b[VALUE_MAX];
    if (build(s, &x->a, a) < 0) return false;
    if (*x->name == '~') return regexec(&x->cases[0].re, a, 0, NULL, 0) == 0;
    if (build(s, &x->b, b) < 0) return false;
    char  *ea, *eb;
    double na = strtod(a, &ea), nb = strtod(b, &eb);
    bool   num = *a && *b && !*ea && !*eb; /* 9 < 10, but "9" > "10" as text */
    int    d   = num ? (na > nb) - (na < nb) : strcmp(a, b);
    switch (x->name[0]) {
    case '=': return d == 0;
    case '!': return d != 0;
    case '<': return x->name[1] ? d <= 0 : d < 0;
    default: return x->name[1] ? d >= 0 : d > 0;
    }
}

static void set_line(zt_ctx *c, script *s, const step *x) {
    const char *name  = x->arg == TIOCM_DTR ? "DTR" : "RTS";
    const char *owner = x->arg == TIOCM_RTS ? serial_rts_owner(c) : NULL;
    int         m     = 0;
    if (c->serial.is_socket)
        die(s, "%s needs a local serial port", name);
    else if (owner)
        die(s, "%s controls RTS", owner);
    else if (x->target == 2 && ioctl(c->serial.fd, TIOCMGET, &m) != 0)
        die(s, "%s: %s", name, strerror(errno));
    else {
        bool on = x->target == 2 ? !(m & x->arg) : x->target;
        if (serial_set_line(c->serial.fd, x->arg, on) != 0)
            die(s, "%s: %s", name, strerror(errno));
        else if (x->target != 2)
            *(x->arg == TIOCM_DTR ? &c->serial.dtr : &c->serial.rts) =
                on ? ZT_LINE_ON : ZT_LINE_OFF; /* kept over a reconnect */
    }
}

static void note(zt_ctx *c, const char *msg, bool to_log) {
    log_notice(c, "%s", msg);
    if (!to_log || c->log.fd < 0) return;
    if (c->log.format == ZT_LOG_JSON)
        log_json_event(c, "script", "%s", msg);
    else if (c->log.format == ZT_LOG_TEXT) {
        char line[VALUE_MAX + 16];
        int  n = snprintf(line, sizeof line, "[script] %s\n", msg);
        log_write(c, (const unsigned char *)line, (size_t)n);
    }
}

/* Run the step at pc. Returns false when it has to wait. */
static bool run_step(zt_ctx *c, script *s) {
    step *x = &s->steps[s->pc];
    char  t[VALUE_MAX];
    /* Everything that talks to the device waits for it to come back. */
    bool needs = x->k == S_SEND || x->k == S_LINE || x->k == S_BREAK || x->k == S_BAUD ||
                 x->k == S_SENDFILE;
    if (!s->waiting) now(&s->since);
    if (needs && c->serial.fd < 0) {
        if (s->waiting && elapsed_ms(s) >= s->timeout_ms) die(s, "the device is not there");
        s->waiting = true;
        return s->done;
    }
    int next = s->pc + 1;
    switch (x->k) {
    case S_SEND: {
        ssize_t n = build(s, &x->a, t);
        if (n > 0) c->core.tx_direct(c, (const unsigned char *)t, (size_t)n);
        break;
    }
    case S_EXPECT: {
        int limit = x->ms >= 0 ? x->ms : s->timeout_ms;
        if (!s->waiting) s->scanned = 0; /* other patterns than last time */
        int hit = s->scanned < s->len || !s->waiting ? search(s, x) : -1;
        if (hit >= 0)
            next = x->cases[hit].target;
        else if (elapsed_ms(s) < limit) {
            s->waiting = true;
            return false;
        } else if (x->target >= 0)
            next = x->target;
        else
            die(s, "no answer matched /%.100s/ in %.1f s", x->cases[0].src, limit / 1000.0);
        break;
    }
    case S_TIMEOUT: s->timeout_ms = x->ms; break;
    case S_SLEEP:
        if (elapsed_ms(s) < x->ms) {
            s->waiting = true;
            return false;
        }
        break;
    case S_SET:
        if (build(s, &x->a, t) >= 0) assign(s, x->name, t);
        break;
    case S_IF:
        if (!condition(s, x)) next = x->target;
        break;
    case S_JUMP: next = x->target; break;
    case S_CALL:
        if (s->depth == MAX_DEPTH)
            die(s, "calls are nested too deeply");
        else {
            s->stack[s->depth++] = next;
            next                 = x->target;
        }
        break;
    case S_RETURN:
        if (!s->depth)
            die(s, "return without call");
        else
            next = s->stack[--s->depth];
        break;
    case S_LINE: set_line(c, s, x); break;
    case S_BREAK:
        if (c->serial.is_socket || tcsendbreak(c->serial.fd, 0) != 0)
            die(s, "can't send a break here");
        break;
    case S_BAUD:
        if (c->serial.is_socket)
            die(s, "baud needs a local serial port");
        else if (set_custom_baud(c->serial.fd, (unsigned)x->arg) != 0)
            die(s, "the port does not accept %d baud", x->arg);
        else
            c->serial.baud = (unsigned)x->arg;
        break;
    case S_SENDFILE:
        if (build(s, &x->a, t) < 0) break;
        if (!c->core.send_file || c->core.send_file(c, x->arg, t) != 0)
            die(s, "sending %s failed: %s", t, c->xfer.err);
        break;
    case S_LOG:
    case S_PRINT:
        if (build(s, &x->a, t) >= 0) note(c, t, x->k == S_LOG);
        break;
    case S_RUN:
        if (!s->waiting) {
            if (build(s, &x->a, t) < 0) break;
            if (!child_start(s, t)) {
                die(s, "run: %s", strerror(errno));
                break;
            }
            s->waiting = true;
        }
        if (!child_poll(s)) return false;
        break;
    case S_EXIT: finish(s, x->arg, "ended with status %d", x->arg); break;
    case S_FAIL:
        if (build(s, &x->a, t) >= 0) die(s, "%s", t);
        break;
    }
    if (s->done) return false;
    s->waiting = false;
    s->pc      = next;
    if (next >= s->n) finish(s, 0, "finished");
    return true;
}

int script_start(zt_ctx *c, const char *path) {
    script_stop(c, NULL);
    script *s = script_parse(path);
    if (!s) return -1;
    c->ext.script    = s;
    c->ext.script_rc = 0;
    return 0;
}

void script_stop(zt_ctx *c, const char *why) {
    script *s = c->ext.script;
    if (!s || s->inside) { /* from within a file transfer it started */
        if (s && why) finish(s, 1, "%s", why);
        return;
    }
    char at[PATH_MAX];
    if (!s->done && why) finish(s, 1, "%.90s: %s", where(s, at), why);
    c->ext.script_rc = s->rc;
    if (s->why[0]) {
        char msg[600];
        snprintf(msg, sizeof msg, "script %s%s", s->rc ? "failed: " : "", s->why);
        if (s->rc && s->steps[s->pc < s->n ? s->pc : s->n - 1].k == S_EXIT)
            snprintf(msg, sizeof msg, "script %s", s->why);
        note(c, msg, true);
        set_flash(c, "%s", msg);
    }
    c->ext.script = NULL;
    script_free(s);
    c->tui.ui_dirty = true;
}

void script_tick(zt_ctx *c) {
    script *s = c->ext.script;
    if (!s || s->inside) return;
    s->inside = true;
    for (int i = 0; i < STEPS_PER_TICK && !s->done; i++)
        if (!run_step(c, s)) break;
    s->inside = false;
    if (s->done) script_stop(c, NULL);
}

int script_due_ms(const zt_ctx *c) {
    const script *s = c->ext.script;
    if (!s || s->inside) return -1;
    if (!s->waiting) return 0;
    const step *x     = &s->steps[s->pc];
    int         limit = s->timeout_ms;
    if (x->k == S_RUN) return 20;
    if (x->k == S_SLEEP || (x->k == S_EXPECT && x->ms >= 0)) limit = x->ms;
    int left = limit - elapsed_ms(s);
    return left > 0 ? left + 1 : 0;
}

bool script_where(const zt_ctx *c, char *out, size_t cap) {
    char at[PATH_MAX];
    if (!c->ext.script) return false;
    snprintf(out, cap, "%s", where(c->ext.script, at));
    return true;
}
