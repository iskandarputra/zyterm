/**
 * @file lines.c
 * @brief Output lines (DTR, RTS) and RS-485 mode
 *
 * Both belong to the device, not to the fd, and a fresh open can reset them, so
 * they are applied again after every (re)open.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/serial.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>

#if defined(__linux__)
#include <linux/serial.h>
_Static_assert(sizeof(struct serial_rs485) == sizeof(((zt_ctx *)0)->serial.rs485_prev),
               "rs485_prev holds a struct serial_rs485");
#endif

int serial_set_line(int fd, int bit, bool on) {
    return ioctl(fd, on ? TIOCMBIS : TIOCMBIC, &bit);
}

const char *serial_rts_owner(const zt_ctx *c) {
    if (c->serial.rs485) return "RS-485 mode";
    if (c->serial.flow == 1) return "RTS/CTS flow control";
    return NULL;
}

#if defined(__linux__)
static const struct {
    const char *name;
    uint32_t    flag;
} kModes[] = {
    {"rts-on-send", SER_RS485_RTS_ON_SEND},
    {"rts-after-send", SER_RS485_RTS_AFTER_SEND},
    {"rx-during-tx", SER_RS485_RX_DURING_TX},
};
#define N_MODES (sizeof kModes / sizeof kModes[0])

static bool parse_ms(const char *s, uint32_t *out) {
    char *end = NULL;
    errno     = 0;
    long v    = strtol(s, &end, 10);
    if (errno || end == s || *end || v < 0 || v > 1000) return false;
    *out = (uint32_t)v;
    return true;
}
#endif

const char *rs485_parse(zt_ctx *c, const char *opts) {
#if defined(__linux__)
    static char word[40];
    uint32_t    flags = 0, before = 0, after = 0;
    while (opts && *opts) {
        size_t n = strcspn(opts, ",");
        snprintf(word, sizeof word, "%.*s", (int)(n < 39 ? n : 39), opts);
        bool ok = false;
        for (size_t i = 0; i < N_MODES; i++)
            if (!strcmp(word, kModes[i].name)) {
                flags |= kModes[i].flag;
                ok = true;
            }
        if (!strncmp(word, "delay-before=", 13)) ok = parse_ms(word + 13, &before);
        if (!strncmp(word, "delay-after=", 12)) ok = parse_ms(word + 12, &after);
        if (!ok) return word;
        opts += n;
        if (*opts == ',') opts++;
    }
    /* Most transceivers drive the bus while RTS is high. */
    if (!(flags & (SER_RS485_RTS_ON_SEND | SER_RS485_RTS_AFTER_SEND)))
        flags |= SER_RS485_RTS_ON_SEND;
    c->serial.rs485           = true;
    c->serial.rs485_flags     = flags | SER_RS485_ENABLED;
    c->serial.rs485_before_ms = before;
    c->serial.rs485_after_ms  = after;
    return NULL;
#else
    (void)c;
    (void)opts;
    return "(RS-485 needs Linux)";
#endif
}

/* The kernel silently clears what the driver can't do, so read it back. */
static int apply_rs485(zt_ctx *c, char *err, size_t cap) {
#if defined(__linux__)
    struct serial_rs485 rs = {0};
    if (ioctl(c->serial.fd, TIOCGRS485, &rs) != 0) {
        snprintf(err, cap, "this port has no RS-485 support (%s)", strerror(errno));
        return -1;
    }
    if (!c->serial.rs485_saved) {
        memcpy(c->serial.rs485_prev, &rs, sizeof rs);
        c->serial.rs485_saved = true;
    }
    rs                       = (struct serial_rs485){0};
    rs.flags                 = c->serial.rs485_flags;
    rs.delay_rts_before_send = c->serial.rs485_before_ms;
    rs.delay_rts_after_send  = c->serial.rs485_after_ms;
    if (ioctl(c->serial.fd, TIOCSRS485, &rs) != 0 ||
        ioctl(c->serial.fd, TIOCGRS485, &rs) != 0) {
        if (errno == ENOTTY || errno == EINVAL) /* some drivers only refuse here */
            snprintf(err, cap, "this port has no RS-485 support (%s)", strerror(errno));
        else
            snprintf(err, cap, "RS-485: %s", strerror(errno));
        return -1;
    }
    if (!(rs.flags & SER_RS485_ENABLED)) {
        snprintf(err, cap, "the driver did not turn RS-485 on");
        return -1;
    }
    char   lost[80] = "";
    size_t n        = 0;
#define LOST(name) n += (size_t)snprintf(lost + n, sizeof lost - n, "%s%s", n ? ", " : "", name)
    for (size_t i = 0; i < N_MODES; i++)
        if ((c->serial.rs485_flags & ~rs.flags) & kModes[i].flag) LOST(kModes[i].name);
    if (rs.delay_rts_before_send != c->serial.rs485_before_ms) LOST("delay-before");
    if (rs.delay_rts_after_send != c->serial.rs485_after_ms) LOST("delay-after");
#undef LOST
    if (n) snprintf(err, cap, "RS-485 is on, but the driver ignored: %s", lost);
    return 0;
#else
    (void)c;
    snprintf(err, cap, "RS-485 needs Linux");
    return -1;
#endif
}

int serial_apply_lines(zt_ctx *c, char *err, size_t cap) {
    err[0] = '\0';
    if (c->serial.fd < 0 || c->serial.is_socket) return 0;
    if (c->serial.rs485 && apply_rs485(c, err, cap) != 0) return -1;
    if (c->serial.dtr != ZT_LINE_KEEP &&
        serial_set_line(c->serial.fd, TIOCM_DTR, c->serial.dtr == ZT_LINE_ON) != 0) {
        snprintf(err, cap, "can't set DTR: %s", strerror(errno));
        return -1;
    }
    if (c->serial.rts != ZT_LINE_KEEP && !serial_rts_owner(c) &&
        serial_set_line(c->serial.fd, TIOCM_RTS, c->serial.rts == ZT_LINE_ON) != 0) {
        snprintf(err, cap, "can't set RTS: %s", strerror(errno));
        return -1;
    }
    return 0;
}

void serial_restore_rs485(zt_ctx *c) {
#if defined(__linux__)
    if (!c->serial.rs485_saved || c->serial.fd < 0) return;
    struct serial_rs485 rs;
    memcpy(&rs, c->serial.rs485_prev, sizeof rs);
    (void)ioctl(c->serial.fd, TIOCSRS485, &rs);
    c->serial.rs485_saved = false;
#else
    (void)c;
#endif
}
