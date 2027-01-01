/**
 * @file history.c
 * @brief Command history on disk (`--history`), and snippets.
 *
 * Off unless asked for: what is typed into a console can be a secret. Each adapter has
 * its own file, `$XDG_STATE_HOME/zyterm/<id>.history` (`~/.local/state`), readable by
 * its owner only. See ADR-0016.
 *
 * The file is opened for each line, so several zyterms can add to one.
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define KEEP 900 /* lines left when the file reaches ZT_HISTORY_CAP */

static bool history_path(zt_ctx *c, char *out, size_t cap) {
    const char *xdg = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    char        id[192];
    bool        by_socket;
    if (!settings_id(c->serial.device, id, sizeof id, &by_socket)) {
        /* Not plugged in yet: whose history it is will show when it is. */
        if (!c->serial.device || access(c->serial.device, F_OK) != 0) return false;
        snprintf(id, sizeof id, "other");
    }
    int n = xdg && *xdg ? snprintf(out, cap, "%s/zyterm/%s.history", xdg, id)
                        : snprintf(out, cap, "%s/.local/state/zyterm/%s.history",
                                   home && *home ? home : ".", id);
    return n > 0 && (size_t)n < cap;
}

/* Keep only what the input line could hold. */
static size_t clean(char *s) {
    size_t n = 0;
    for (const char *p = s; *p; p++)
        if (*p == '\t' || ((unsigned char)*p >= 0x20 && *p != 0x7F)) s[n++] = *p;
    s[n] = '\0';
    return n;
}

/* Drop the oldest lines. From the file, not from memory: another zyterm may have
 * added to it. */
static int trim_file(zt_ctx *c) {
    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", c->ext.history_file);
    FILE *in = fopen(c->ext.history_file, "r");
    if (!in) return -1;
    int   fd  = mkstemp(tmp); /* mode 0600 */
    FILE *out = fd < 0 ? NULL : fdopen(fd, "w");
    if (!out) {
        if (fd >= 0) close(fd);
        fclose(in);
        return -1;
    }
    char  *line = NULL;
    size_t cap  = 0;
    int    n = 0, left = 0;
    while (getline(&line, &cap, in) > 0)
        n++;
    rewind(in);
    for (int i = 0; getline(&line, &cap, in) > 0; i++)
        if (i >= n - KEEP) {
            fputs(line, out);
            left++;
        }
    free(line);
    fclose(in);
    bool bad = ferror(out) != 0;
    if (fclose(out) != 0 || bad || rename(tmp, c->ext.history_file) != 0) {
        unlink(tmp);
        return -1;
    }
    c->ext.history_lines = left;
    return 0;
}

/* Into the ring, newest last. */
static void load(zt_ctx *c) {
    FILE *f = fopen(c->ext.history_file, "r");
    if (!f) return;
    (void)fchmod(fileno(f), 0600); /* copied here by hand, perhaps */
    char  *line = NULL;
    size_t cap  = 0;
    while (getline(&line, &cap, f) > 0) {
        size_t n = clean(line);
        if (n) history_push(c, (const unsigned char *)line, n);
        c->ext.history_lines++;
    }
    free(line);
    fclose(f);
}

void history_open(zt_ctx *c) {
    char path[sizeof c->ext.history_file];
    if (!c->ext.history_on || c->ext.history_file[0] || !history_path(c, path, sizeof path))
        return;
    zt_make_parent(path);
    snprintf(c->ext.history_file, sizeof c->ext.history_file, "%s", path);
    c->ext.history_lines = 0;
    load(c);
    if (c->ext.history_lines > ZT_HISTORY_CAP) (void)trim_file(c);
}

/* Is the device asking for a secret? Its text so far on the unfinished line decides.
 * An unusual prompt is missed, which the documentation says. */
static bool at_password_prompt(const zt_ctx *c) {
    static const char *const words[] = {"passw",  "passphrase",   "passcode", "pin:",
                                        "secret", "mot de passe", "kennwort", "contrase"};
    char                     s[256];
    size_t n = c->log.line_len < sizeof s - 1 ? c->log.line_len : sizeof s - 1;
    for (size_t i = 0; i < n; i++) /* the end of the line: that is the prompt */
        s[i] = (char)tolower(c->log.line[c->log.line_len - n + i]);
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        if (memmem(s, n, words[i], strlen(words[i]))) return true;
    return false;
}

void history_add(zt_ctx *c, const unsigned char *line, size_t n) {
    if (!n || at_password_prompt(c)) return; /* not in memory either */
    const char *last = history_at(c, 1);
    bool        same = last && strlen(last) == n && !memcmp(last, line, n);
    history_push(c, line, n);
    if (!c->ext.history_on || same || line[0] == ' ') return;
    history_open(c);
    if (!c->ext.history_file[0]) return;
    if (c->ext.history_lines >= ZT_HISTORY_CAP) (void)trim_file(c);

    char   b[ZT_INPUT_CAP + 1];
    size_t k = n < ZT_INPUT_CAP ? n : ZT_INPUT_CAP - 1;
    memcpy(b, line, k);
    b[k] = '\0';
    k    = clean(b);
    if (!k) return;
    b[k++]  = '\n';
    int  fd = open(c->ext.history_file, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    bool ok = fd >= 0 && write(fd, b, k) == (ssize_t)k;
    if (fd >= 0) close(fd);
    if (ok)
        c->ext.history_lines++;
    else if (!c->ext.history_failed) { /* once is enough */
        c->ext.history_failed = true;
        set_flash(c, "history not saved: %s", strerror(errno));
    }
}

/* ── snippets ─────────────────────────────────────────────────────────── */

void snippets_free(zt_ctx *c) {
    for (int i = 0; i < c->tui.snip_count; i++)
        free(c->tui.snip[i].name); /* the text is in the same block */
    c->tui.snip_count = 0;
}

static void trim_end(char *s) {
    for (size_t n = strlen(s); n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'); n--)
        s[n - 1] = '\0';
}

/* Read each time the finder opens, so an edit counts at once. */
void snippets_load(zt_ctx *c) {
    char path[PATH_MAX];
    zt_config_path("snippets", path, sizeof path);
    snippets_free(c);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char  *line = NULL;
    size_t cap  = 0;
    while (c->tui.snip_count < ZT_SNIPPET_MAX && getline(&line, &cap, f) > 0) {
        clean(line);
        char *eq = strchr(line, '=');
        if (!eq || line[strspn(line, " \t")] == '#') continue;
        *eq        = '\0';
        char *name = line + strspn(line, " \t"), *text = eq + 1 + strspn(eq + 1, " \t");
        trim_end(name);
        trim_end(text);
        if (!*name || !*text) continue;
        size_t nl = strlen(name) + 1, tl = strlen(text) + 1;
        char  *b = malloc(nl + tl);
        if (!b) break;
        memcpy(b, name, nl);
        memcpy(b + nl, text, tl);
        c->tui.snip[c->tui.snip_count].name   = b;
        c->tui.snip[c->tui.snip_count++].text = b + nl;
    }
    free(line);
    fclose(f);
}
