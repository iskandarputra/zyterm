/**
 * @file can.c
 * @brief CAN and CAN FD through a serial adapter that speaks slcan (ADR-0015).
 *
 * Received frames become lines of text before anything else sees them, so the
 * history, search, log, hooks, scripts and the web view need no CAN code:
 *
 *     t1232DEAD<CR>    becomes    123   [2]  DE AD
 *
 * What is typed or sent by a script is one frame per line, written as `cansend`
 * does: 123#DEAD.
 *
 * Adapters differ. LAWICEL's protocol has a listen-only command and confirms each
 * command with CR or refuses it with BEL. The CANable firmware uses a mode command
 * for listen-only, adds FD, and confirms nothing: then zyterm can't know whether
 * the speed was taken, and says so.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/proto.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------ codec ------------------------------------- */

static const uint8_t k_dlc[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
static const char    k_hex[]   = "0123456789ABCDEF";

static int           nibble(char ch) {
    const char *p = ch ? strchr(k_hex, toupper((unsigned char)ch)) : NULL;
    return p ? (int)(p - k_hex) : -1;
}

/* @p digits hex digits, or false. */
static bool hex(const char *s, int digits, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < digits; i++) {
        int d = nibble(s[i]);
        if (d < 0) return false;
        v = v << 4 | (uint32_t)d;
    }
    *out = v;
    return true;
}

static bool bytes(const char *s, int n, uint8_t *out) {
    for (int i = 0; i < n; i++) {
        uint32_t v;
        if (!hex(s + 2 * i, 2, &v)) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

static int dlc_of(int len) {
    for (int i = 0; i < 16; i++)
        if (k_dlc[i] == len) return i;
    return -1;
}

bool slcan_decode(const char *s, size_t n, zt_can_frame *f) {
    memset(f, 0, sizeof *f);
    if (!n || !memchr("tTrRdDbB", s[0], 8)) return false;
    char kind  = (char)tolower((unsigned char)s[0]);
    f->ext     = s[0] != kind;
    f->rtr     = kind == 'r';
    f->fd      = kind == 'd' || kind == 'b';
    f->brs     = kind == 'b';
    size_t idn = f->ext ? 8 : 3;
    int    dlc;
    if (n < idn + 2 || !hex(s + 1, (int)idn, &f->id) || (dlc = nibble(s[1 + idn])) < 0)
        return false;
    if (f->id > (f->ext ? 0x1FFFFFFFu : 0x7FFu) || (!f->fd && dlc > 8)) return false;
    f->len      = k_dlc[dlc];
    size_t need = idn + 2 + (f->rtr ? 0 : 2u * f->len);
    /* A time stamp may follow: 4 digits, or 8 from some firmware. */
    size_t   extra = n - need;
    uint32_t ts;
    if (n < need || (extra != 0 && extra != 4 && extra != 8) ||
        (extra && !hex(s + need, (int)extra, &ts)))
        return false;
    return f->rtr || bytes(s + idn + 2, f->len, f->data);
}

size_t slcan_encode(const zt_can_frame *f, char out[ZT_SLCAN_MAX]) {
    char   kind = f->rtr ? 'r' : f->brs ? 'b' : f->fd ? 'd' : 't';
    size_t n    = (size_t)snprintf(out, ZT_SLCAN_MAX, f->ext ? "%c%08X%X" : "%c%03X%X",
                                f->ext ? toupper(kind) : kind, (unsigned)f->id,
                                   (unsigned)dlc_of(f->len));
    for (int i = 0; i < f->len && !f->rtr; i++) {
        out[n++] = k_hex[f->data[i] >> 4];
        out[n++] = k_hex[f->data[i] & 15];
    }
    out[n++] = '\r';
    return n;
}

/* 123#DEADBEEF, 12345678#, 123#R4, and 123##1DEAD for FD, where the digit after
 * ## has the flags: 1 is the faster data phase. Dots may separate the bytes. */
const char *can_parse(const char *s, size_t n, zt_can_frame *f) {
    char buf[160];
    memset(f, 0, sizeof *f);
    while (n && isspace((unsigned char)s[n - 1]))
        n--;
    while (n && isspace((unsigned char)*s))
        s++, n--;
    if (n >= sizeof buf) return "too long";
    memcpy(buf, s, n);
    buf[n]     = 0;
    char *hash = strchr(buf, '#');
    if (!hash) return "write a frame as 123#DEADBEEF";
    size_t idn = (size_t)(hash - buf);
    if ((idn != 3 && idn != 8) || !hex(buf, (int)idn, &f->id))
        return "the ID needs 3 hex digits, or 8 for an extended one";
    f->ext = idn == 8;
    if (f->id > (f->ext ? 0x1FFFFFFFu : 0x7FFu)) return "this ID is too large";
    char *d = hash + 1;
    if (*d == '#') {
        int flags = nibble(d[1]);
        if (flags < 0) return "after ## comes a digit with the FD flags, 0 or 1";
        f->fd  = true;
        f->brs = flags & 1;
        d += 2;
    } else if (*d == 'R' || *d == 'r') {
        int len = d[1] ? nibble(d[1]) : 0;
        if (len < 0 || len > 8 || (d[1] && d[2])) return "after R comes a length from 0 to 8";
        f->rtr = true;
        f->len = (uint8_t)len;
        return NULL;
    }
    int len = 0;
    while (*d) {
        uint32_t v;
        if (*d == '.' && len) d++;
        if (!d[0] || !hex(d, 2, &v)) return "the data needs two hex digits per byte";
        if (len == (f->fd ? 64 : 8)) return f->fd ? "at most 64 bytes" : "at most 8 bytes";
        f->data[len++] = (uint8_t)v;
        d += 2;
    }
    f->len = (uint8_t)len;
    if (dlc_of(len) < 0) return "FD frames have 0-8, 12, 16, 20, 24, 32, 48 or 64 bytes";
    return NULL;
}

/* As `candump` shows it. */
size_t can_format(const zt_can_frame *f, char out[ZT_CAN_TEXT_MAX]) {
    size_t n =
        (size_t)snprintf(out, ZT_CAN_TEXT_MAX, f->ext ? "%08X" : "%03X     ", (unsigned)f->id);
    n += (size_t)snprintf(out + n, ZT_CAN_TEXT_MAX - n, f->fd ? " [%02d]" : "  [%d]", f->len);
    if (f->rtr)
        n += (size_t)snprintf(out + n, ZT_CAN_TEXT_MAX - n, "  remote request");
    else
        for (int i = 0; i < f->len; i++)
            n += (size_t)snprintf(out + n, ZT_CAN_TEXT_MAX - n, i ? " %02X" : "  %02X",
                                  f->data[i]);
    return n;
}

/* One line of a `candump -l` file, which canplayer, cantools and SavvyCAN read. */
size_t can_format_log(const zt_can_frame *f, const struct timespec *t,
                      char out[ZT_CAN_TEXT_MAX]) {
    size_t n = (size_t)snprintf(out, ZT_CAN_TEXT_MAX,
                                f->ext ? "(%lld.%06ld) can0 %08X#" : "(%lld.%06ld) can0 %03X#",
                                (long long)t->tv_sec, t->tv_nsec / 1000, (unsigned)f->id);
    if (f->fd) n += (size_t)snprintf(out + n, ZT_CAN_TEXT_MAX - n, "#%d", f->brs ? 1 : 0);
    if (f->rtr) n += (size_t)snprintf(out + n, ZT_CAN_TEXT_MAX - n, "R%d", f->len);
    for (int i = 0; i < f->len && !f->rtr; i++)
        n += (size_t)snprintf(out + n, ZT_CAN_TEXT_MAX - n, "%02X", f->data[i]);
    out[n++] = '\n';
    return n;
}

/* ------------------------------ adapter ----------------------------------- */

#define ACK_MS   300 /* how long an adapter may take to confirm a command */
#define CMDS_MAX 8

typedef struct {
    zt_can_frame    last;
    unsigned long   count;
    struct timespec at;
    double          gap_ms; /* smoothed time between two frames */
} seen;

struct zt_can {
    int  rate, data_rate; /* index for S, and for Y (0: no FD) */
    bool tx, canable;

    /* setup: the commands still to be confirmed */
    char            cmd[CMDS_MAX][8];
    int             ncmd, at, answers;
    bool            waiting, refused, ready;
    struct timespec sent;

    char            line[ZT_SLCAN_MAX + 16]; /* from the adapter */
    size_t          len;
    bool            skip;
    int             oddities;
    char            typed[256]; /* to send */
    size_t          ntyped;
    bool            raw; /* what is sent now is for the adapter itself */

    seen            ids[ZT_CAN_IDS];
    int             nids;
    size_t          ntext;
    char            text[ZT_CAN_TEXT_CAP];
};

static const struct {
    const char *name;
    char        code;
} k_rates[] = {{"10k", '0'},  {"20k", '1'},  {"50k", '2'},  {"100k", '3'}, {"125k", '4'},
               {"250k", '5'}, {"500k", '6'}, {"800k", '7'}, {"1M", '8'}};

const char *can_setup(zt_ctx *c, const char *spec) {
    static char word[24];
    zt_can     *s    = calloc(1, sizeof *s);
    bool        rate = false;
    if (!s) return "out of memory";
    while (*spec) {
        size_t n = strcspn(spec, ",");
        snprintf(word, sizeof word, "%.*s", (int)(n < 23 ? n : 23), spec);
        bool ok = false;
        for (size_t i = 0; i < sizeof k_rates / sizeof k_rates[0] && !rate; i++)
            if (!strcmp(word, k_rates[i].name)) {
                s->rate = (int)i;
                rate = ok = true;
            }
        if (!strcmp(word, "tx")) s->tx = ok = true;
        if (!strcmp(word, "canable")) s->canable = ok = true;
        if (!strcmp(word, "fd=2M") || !strcmp(word, "fd=5M")) {
            s->data_rate = word[3] - '0';
            s->canable = ok = true; /* LAWICEL has no FD */
        }
        if (!ok) {
            free(s);
            return word;
        }
        spec += n;
        if (*spec == ',') spec++;
    }
    /* This firmware takes S7 as 750k, others as 800k: don't guess on a bus. */
    if (!rate || (s->canable && k_rates[s->rate].code == '7')) {
        free(s);
        return rate ? "800k (this firmware has no such speed)" : "no bit rate";
    }
    free(c->proto.can);
    c->proto.can = s;
    return NULL;
}

static void transmit(zt_ctx *c, const char *buf, size_t n) {
    c->proto.can->raw = true;
    c->core.tx_direct(c, (const unsigned char *)buf, n);
    c->proto.can->raw = false;
}

static void command(zt_can *s, const char *fmt, int arg) {
    snprintf(s->cmd[s->ncmd++], sizeof s->cmd[0], fmt, arg);
}

void can_open(zt_ctx *c) {
    zt_can *s = c->proto.can;
    if (!s || c->serial.fd < 0) return;
    s->ncmd = s->at = s->answers = 0;
    s->waiting = s->refused = s->ready = false;
    s->len = s->ntyped = 0;
    /* The adapter may be open from before, or hold half a command. */
    command(s, "\r", 0);
    command(s, "C\r", 0);
    command(s, "S%c\r", k_rates[s->rate].code);
    if (s->data_rate) command(s, "Y%d\r", s->data_rate);
    if (s->canable) command(s, "M%d\r", !s->tx);
    command(s, s->tx || s->canable ? "O\r" : "L\r", 0);
    can_tick(c);
}

void can_close(zt_ctx *c) {
    if (c->proto.can && c->serial.fd >= 0) transmit(c, "C\r", 2);
}

void can_free(zt_ctx *c) {
    free(c->proto.can);
    c->proto.can = NULL;
}

static void setup_done(zt_ctx *c) {
    zt_can *s = c->proto.can;
    s->ready  = true;
    if (s->refused) return;
    if (s->answers)
        log_notice(c, "CAN bus open at %s, %s", k_rates[s->rate].name,
                   s->tx ? "sending allowed" : "listening only");
    else
        log_notice(c, "%s not confirmed by the adapter%s", k_rates[s->rate].name,
                   s->canable ? "" : "; CANable firmware needs ,canable");
    c->tui.ui_dirty = true;
}

static int waited_ms(const zt_can *s) {
    struct timespec t;
    now(&t);
    return (int)(ts_diff_sec(&t, &s->sent) * 1000.0);
}

void can_tick(zt_ctx *c) {
    zt_can *s = c->proto.can;
    if (!s || s->ready || c->serial.fd < 0 || !s->ncmd) return;
    if (s->waiting) {
        if (waited_ms(s) < ACK_MS) return;
        s->waiting = false;
        s->at++;
    }
    if (s->at == s->ncmd) {
        setup_done(c);
        return;
    }
    transmit(c, s->cmd[s->at], strlen(s->cmd[s->at]));
    now(&s->sent);
    s->waiting = true;
}

int can_due_ms(const zt_ctx *c) {
    const zt_can *s = c->proto.can;
    if (!s || s->ready || !s->waiting) return -1;
    int left = ACK_MS - waited_ms(s);
    return left > 0 ? left + 1 : 0;
}

/* CR confirms the command that waits, BEL refuses it. */
static void answer(zt_ctx *c, bool ok) {
    zt_can *s = c->proto.can;
    if (!s->waiting) {
        if (!ok && s->ready) set_flash(c, "the CAN adapter reports an error");
        return;
    }
    s->waiting = false;
    /* Closing a closed bus is an error to some, and no news. */
    if (s->at >= 2) {
        if (ok) s->answers++;
        if (!ok) {
            s->refused = true;
            set_flash(c, "the CAN adapter refuses %.2s%s", s->cmd[s->at],
                      s->canable ? "" : "; for CANable firmware add ,canable");
            log_notice(c, "%s", c->tui.flash);
        }
    }
    s->at++;
    can_tick(c);
}

static void remember(zt_can *s, const zt_can_frame *f) {
    int i = 0;
    while (i < s->nids && (s->ids[i].last.id < f->id ||
                           (s->ids[i].last.id == f->id && s->ids[i].last.ext < f->ext)))
        i++;
    if (i == s->nids || s->ids[i].last.id != f->id || s->ids[i].last.ext != f->ext) {
        if (s->nids == ZT_CAN_IDS) return;
        memmove(&s->ids[i + 1], &s->ids[i], (size_t)(s->nids - i) * sizeof s->ids[0]);
        s->ids[i] = (seen){0};
        s->nids++;
    }
    seen           *e = &s->ids[i];
    struct timespec t;
    now(&t);
    if (e->count) {
        double gap = ts_diff_sec(&t, &e->at) * 1000.0;
        e->gap_ms  = e->count == 1 ? gap : e->gap_ms * 0.8 + gap * 0.2;
    }
    e->last = *f;
    e->at   = t;
    e->count++;
}

static void save(zt_ctx *c, const zt_can_frame *f) {
    if (c->log.fd < 0 || c->log.format != ZT_LOG_CANDUMP) return;
    struct timespec t;
    char            line[ZT_CAN_TEXT_MAX];
    clock_gettime(CLOCK_REALTIME, &t);
    size_t n = can_format_log(f, &t, line);
    log_rotate_if_needed(c);
    log_write_raw(c, (const unsigned char *)line, n);
}

static void take_line(zt_ctx *c, bool cr) {
    zt_can      *s = c->proto.can;
    zt_can_frame f;
    size_t       n         = s->len;
    bool         long_line = s->skip;
    s->len                 = 0;
    s->skip                = false;
    if (!long_line && slcan_decode(s->line, n, &f)) {
        if (s->ntext + ZT_CAN_TEXT_MAX > sizeof s->text)
            return; /* can't be: see ZT_CAN_TEXT_CAP */
        remember(s, &f);
        save(c, &f);
        s->ntext += can_format(&f, s->text + s->ntext);
        s->text[s->ntext++] = '\n';
        return;
    }
    /* z and Z say that a frame was sent. */
    if (!n || (n == 1 && (*s->line == 'z' || *s->line == 'Z'))) {
        answer(c, cr);
        return;
    }
    if (s->oddities++ < 5) {
        for (size_t i = 0; i < n; i++)
            if (!isprint((unsigned char)s->line[i])) s->line[i] = '.';
        log_notice(c, "not a CAN frame: %.*s", (int)(n < 60 ? n : 60), s->line);
    }
}

size_t can_rx(zt_ctx *c, const unsigned char *buf, size_t n, const unsigned char **text) {
    zt_can *s = c->proto.can;
    s->ntext  = 0;
    for (size_t i = 0; i < n; i++) {
        char ch = (char)buf[i];
        if (ch == '\r' || ch == '\a')
            take_line(c, ch == '\r');
        else if (ch == '\n')
            continue;
        else if (s->len < sizeof s->line)
            s->line[s->len++] = ch;
        else
            s->skip = true;
    }
    *text = (const unsigned char *)s->text;
    return s->ntext;
}

/* ------------------------------ sending ----------------------------------- */

static void send_typed(zt_ctx *c) {
    zt_can      *s = c->proto.can;
    zt_can_frame f;
    char         wire[ZT_SLCAN_MAX], text[ZT_CAN_TEXT_MAX];
    size_t       n = s->ntyped;
    s->ntyped      = 0;
    if (!n) return;
    const char *bad = n == sizeof s->typed ? "too long" : can_parse(s->typed, n, &f);
    if (!bad && f.fd && !s->data_rate) bad = "FD frames need fd=2M or fd=5M in --can";
    if (!s->tx) bad = "listening only; start with --can <rate>,tx to send";
    if (bad) {
        set_flash(c, "not sent: %s", bad);
        log_notice(c, "%s", c->tui.flash);
        return;
    }
    transmit(c, wire, slcan_encode(&f, wire));
    save(c, &f);
    size_t k = can_format(&f, text);
    log_notice(c, "sent %.*s", (int)k, text);
}

bool can_tx(zt_ctx *c, const unsigned char *buf, size_t n) {
    zt_can *s = c->proto.can;
    if (!s || s->raw) return false;
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '\r' || buf[i] == '\n')
            send_typed(c);
        else if ((buf[i] == 0x7F || buf[i] == '\b') && s->ntyped)
            s->ntyped--;
        else if (buf[i] >= ' ' && s->ntyped < sizeof s->typed)
            s->typed[s->ntyped++] = (char)buf[i];
    }
    return true;
}

/* ------------------------------ views ------------------------------------- */

void can_status(const zt_ctx *c, char *out, size_t cap) {
    const zt_can *s = c->proto.can;
    snprintf(out, cap, "CAN %s%s%s", k_rates[s->rate].name,
             !s->ready     ? " ..."
             : s->refused  ? " refused"
             : !s->answers ? "?"
                           : "",
             s->ready && !s->refused && !s->tx ? " listen" : "");
}

int can_id_count(const zt_ctx *c) {
    return c->proto.can ? c->proto.can->nids : 0;
}

void can_id_row(const zt_ctx *c, int i, char id[12], char data[96]) {
    const seen     *e = &c->proto.can->ids[i];
    struct timespec t;
    char            gap[16] = "", count[24], hexs[32] = "";
    now(&t);
    double quiet = ts_diff_sec(&t, &e->at) * 1000.0;
    snprintf(id, 12, e->last.ext ? "%08X" : "%03X", (unsigned)e->last.id);
    for (int k = 0; k < e->last.len && k < 8 && !e->last.rtr; k++)
        snprintf(hexs + 3 * k, 4, "%02X ", e->last.data[k]);
    if (e->count > 1 && e->gap_ms < 99999) snprintf(gap, sizeof gap, "%.0f ms", e->gap_ms);
    if (quiet > 3000 && quiet > 5 * e->gap_ms) snprintf(gap, sizeof gap, "silent");
    if (e->count < 1000000)
        snprintf(count, sizeof count, "%lu", e->count);
    else
        snprintf(count, sizeof count, "%luk", e->count / 1000);
    snprintf(data, 96, "%-24s%s %8s %8s", e->last.rtr ? "remote request" : hexs,
             e->last.len > 8 ? "+" : " ", gap, count);
}
