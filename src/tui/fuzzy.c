/**
 * @file fuzzy.c
 * @brief The finder (Ctrl+A .): snippets and history, narrowed down while typing.
 *
 * Letters match in order, not necessarily side by side; a run of them scores higher,
 * and the query as a whole word higher still. Enter puts the chosen text in the input
 * line, where it can be changed before it is sent.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/tui.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define SHOW 10

/* What matches, best first. Snippet i is -1 - i, history is "lines back". */
typedef struct {
    int id, score, order;
} match;
static match s_hit[ZT_HISTORY_CAP + ZT_SNIPPET_MAX];
static int   s_hits;

/* Score of @p needle in @p hay, -1 if it is not in there. */
static int score(const char *needle, const char *hay) {
    int         s = 0, streak = 0;
    const char *h = hay;
    if (*needle) {
        const char *at = strcasestr(hay, needle);
        if (at) s += at == hay || at[-1] == ' ' ? 2000 : 1000;
    }
    for (const char *n = needle; *n; n++) {
        int tn = tolower((unsigned char)*n);
        while (*h && tolower((unsigned char)*h) != tn) {
            h++;
            streak = 0;
        }
        if (!*h) return -1;
        streak++;
        s += 1 + streak;
        h++;
    }
    return s;
}

static int best_first(const void *pa, const void *pb) {
    const match *a = pa, *b = pb;
    return a->score != b->score ? b->score - a->score : a->order - b->order;
}

static const char *text_of(zt_ctx *c, int id) {
    return id < 0 ? c->tui.snip[-1 - id].text : history_at(c, id);
}

static void search(zt_ctx *c) {
    s_hits = 0;
    for (int i = 0; i < c->tui.snip_count; i++) {
        int a = score(c->tui.fuzzy_buf, c->tui.snip[i].name);
        int b = score(c->tui.fuzzy_buf, c->tui.snip[i].text);
        if (a < 0 && b < 0) continue;
        s_hit[s_hits] = (match){-1 - i, a > b ? a : b, s_hits};
        s_hits++;
    }
    int old = s_hits;
    for (int back = 1; back <= c->tui.hist_count; back++) {
        const char *h = history_at(c, back);
        int         s = h ? score(c->tui.fuzzy_buf, h) : -1;
        if (s < 0) continue;
        s_hit[s_hits] = (match){back, s, s_hits};
        s_hits++;
    }
    /* A line that was sent often is listed once, where it was used last. Comparing
     * with all others is fine: at most ZT_HISTORY_CAP short strings per key. */
    for (int i = old; i < s_hits; i++)
        for (int j = i + 1; j < s_hits; j++)
            if (s_hit[i].id && s_hit[j].id && s_hit[i].score == s_hit[j].score &&
                !strcmp(text_of(c, s_hit[i].id), text_of(c, s_hit[j].id)))
                s_hit[j].id = 0;
    int n = old;
    for (int i = old; i < s_hits; i++)
        if (s_hit[i].id) s_hit[n++] = s_hit[i];
    s_hits = n;
    qsort(s_hit, (size_t)s_hits, sizeof s_hit[0], best_first);
    c->tui.fuzzy_selected = 0;
}

void fuzzy_enter(zt_ctx *c) {
    if (!c) return;
    c->tui.fuzzy_mode   = true;
    c->tui.fuzzy_len    = 0;
    c->tui.fuzzy_buf[0] = 0;
    search(c);
}

void fuzzy_exit(zt_ctx *c) {
    if (!c) return;
    c->tui.fuzzy_mode = false;
}

const char *fuzzy_current(zt_ctx *c) {
    return c->tui.fuzzy_selected < s_hits ? text_of(c, s_hit[c->tui.fuzzy_selected].id) : NULL;
}

void fuzzy_move(zt_ctx *c, int step) {
    int to = c->tui.fuzzy_selected + step;
    if (to >= 0 && to < s_hits) c->tui.fuzzy_selected = to;
}

bool fuzzy_handle(zt_ctx *c, unsigned char k) {
    if (!c || !c->tui.fuzzy_mode) return false;
    if (k == 27) {
        fuzzy_exit(c);
        return true;
    }
    if (k == '\r' || k == '\n') {
        const char *sel = fuzzy_current(c);
        if (sel && *sel) {
            size_t n = strlen(sel);
            /* ZT-023: >= leaves a free byte for a 4096-byte entry. */
            if (n >= sizeof c->tui.input_buf) n = sizeof c->tui.input_buf - 1;
            memcpy(c->tui.input_buf, sel, n);
            c->tui.input_len = n;
            c->tui.cursor    = n;
            /* Nothing of it was sent. Without this the edit keys' input_len -
             * (sent_len + cursor) underflows (ZT-031). */
            c->tui.sent_len = 0;
        }
        fuzzy_exit(c);
        return true;
    }
    if (k == 0x10 || k == 0x0E) { /* Ctrl+P, Ctrl+N */
        fuzzy_move(c, k == 0x10 ? -1 : 1);
        return true;
    }
    if (k == 0x7F || k == 0x08) {
        if (c->tui.fuzzy_len > 0) c->tui.fuzzy_buf[--c->tui.fuzzy_len] = 0;
    } else if (k >= 32 && k < 127 && c->tui.fuzzy_len < sizeof c->tui.fuzzy_buf - 1) {
        c->tui.fuzzy_buf[c->tui.fuzzy_len++] = (char)k;
        c->tui.fuzzy_buf[c->tui.fuzzy_len]   = 0;
    }
    search(c);
    return true;
}

void fuzzy_draw(zt_ctx *c) {
    if (!c || !c->tui.fuzzy_mode) return;
    char   query[ZT_SEARCH_CAP + 4], line[SHOW][256], count[48];
    zt_row rows[SHOW + 2];
    int    n = 0, sel = c->tui.fuzzy_selected;
    snprintf(query, sizeof query, "%s\xe2\x96\x8f", c->tui.fuzzy_buf); /* ▏ */
    rows[n++] = (zt_row){.key = "find", .label = query};
    rows[n++] = (zt_row){.key = " ", .label = s_hits ? "" : "nothing found"};
    int show  = c->tui.rows - 8;
    show      = show > SHOW ? SHOW : show < 1 ? 1 : show;
    int from  = sel >= show ? sel - show + 1 : 0;
    for (int i = from; i < s_hits && i < from + show; i++) {
        char *l  = line[i - from];
        int   id = s_hit[i].id;
        if (id < 0)
            snprintf(l, sizeof line[0], "%.60s \xe2\x86\x92 %.180s", c->tui.snip[-1 - id].name,
                     text_of(c, id));
        else
            snprintf(l, sizeof line[0], "%.250s", text_of(c, id));
        for (char *p = l; *p; p++)
            if (*p == '\t') *p = ' ';
        rows[n++] = (zt_row){.key = i == sel ? "   \xe2\x80\xba" : " ", .label = l};
    }
    if (s_hits)
        snprintf(count, sizeof count, "find   %d of %d", sel + 1, s_hits);
    else
        snprintf(count, sizeof count, "find");
    c->tui.dialog_page = 0;
    draw_dialog(c, count, rows, n, 1, 58,
                "enter use   \xe2\x86\x91\xe2\x86\x93 choose   esc cancel");
}
