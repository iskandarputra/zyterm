/**
 * @file test_lines.c
 * @brief DTR, RTS and RS-485: a pseudo-terminal has none of them, so ioctl() is
 *        replaced by a small model of a serial driver.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#if !defined(__linux__)
/* RS-485 and the ioctl() replacement below exist on Linux only. */
int main(void) {
    return 0;
}
#else
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <errno.h>
#include <linux/serial.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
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

/* ---- the driver model ---- */
#define PORT          777 /* never a real fd */
static int                 g_modem, g_sets;
static char                g_trace[64]; /* +D -D +R -R in order */
static struct serial_rs485 g_rs;
static uint32_t            g_rs_can    = ~0u; /* flags the driver supports */
static bool                g_has_rs485 = true, g_has_modem = true;

int                        ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (fd != PORT) return (int)syscall(SYS_ioctl, fd, req, arg);
    switch (req) {
    case TIOCMGET:
    case TIOCMBIS:
    case TIOCMBIC:
        if (!g_has_modem) break;
        if (req == TIOCMGET) {
            *(int *)arg = g_modem;
            return 0;
        }
        g_sets++;
        strcat(g_trace, req == TIOCMBIS ? "+" : "-");
        strcat(g_trace, *(int *)arg == TIOCM_DTR ? "D" : "R");
        g_modem = req == TIOCMBIS ? g_modem | *(int *)arg : g_modem & ~*(int *)arg;
        return 0;
    case TIOCGRS485:
    case TIOCSRS485:
        if (!g_has_rs485) break;
        if (req == TIOCGRS485)
            memcpy(arg, &g_rs, sizeof g_rs);
        else {
            memcpy(&g_rs, arg, sizeof g_rs);
            g_rs.flags &= g_rs_can;
        }
        return 0;
    }
    errno = ENOTTY;
    return -1;
}

static void ctx(zt_ctx *c) {
    memset(c, 0, sizeof *c);
    c->serial.fd                = PORT;
    c->serial.device            = "/dev/ttyUSB0";
    c->serial.spsc_wake_pipe[0] = c->serial.spsc_wake_pipe[1] = -1;
    c->tui.rows                                               = 24;
    c->tui.cols                                               = 80;
    c->log.fd                                                 = -1;
    loop_wire_sinks(c);
    g_modem = g_sets = 0;
    g_trace[0]       = 0;
    g_has_rs485 = g_has_modem = true;
    g_rs_can                  = ~0u;
    memset(&g_rs, 0, sizeof g_rs);
}
static void keys(zt_ctx *c, const char *s) {
    handle_stdin_chunk(c, (const unsigned char *)s, strlen(s));
}

static void test_startup(void) {
    SECTION("--dtr and --rts are applied at open");
    zt_ctx c;
    char   why[160];
    ctx(&c);
    ASSERT(serial_apply_lines(&c, why, sizeof why) == 0 && g_sets == 0, "untouched by default");
    c.serial.dtr = ZT_LINE_OFF;
    c.serial.rts = ZT_LINE_ON;
    g_modem      = TIOCM_DTR;
    ASSERT(serial_apply_lines(&c, why, sizeof why) == 0 && !why[0], "applied");
    ASSERT(g_modem == TIOCM_RTS, "DTR low, RTS high");
    c.serial.flow = 1;
    g_modem = g_sets = 0;
    ASSERT(serial_apply_lines(&c, why, sizeof why) == 0 && g_sets == 1, "RTS left to RTS/CTS");
    g_has_modem = false;
    ASSERT(serial_apply_lines(&c, why, sizeof why) == -1 && strstr(why, "DTR"),
           "error is told");
    c.serial.is_socket = true;
    ASSERT(serial_apply_lines(&c, why, sizeof why) == 0, "nothing to do on a socket");
}

static void test_dialog(void) {
    SECTION("Ctrl+A w");
    zt_ctx c;
    ctx(&c);
    keys(&c, "\001w");
    ASSERT(c.tui.lines_mode && c.tui.popup_active, "dialog opens");
    keys(&c, "d");
    ASSERT(g_modem == TIOCM_DTR && c.serial.dtr == ZT_LINE_ON, "d raises DTR and remembers it");
    keys(&c, "r");
    ASSERT(g_modem == (TIOCM_DTR | TIOCM_RTS) && c.serial.rts == ZT_LINE_ON, "r raises RTS");
    g_trace[0] = 0;
    keys(&c, "D");
    ASSERT(!strcmp(g_trace, "-D+D") && c.serial.dtr == ZT_LINE_ON, "pulse goes there and back");
    keys(&c, "x");
    ASSERT(c.tui.lines_mode && !zt_g_quit, "other keys do nothing");
    c.serial.flow = 1;
    g_sets        = 0;
    keys(&c, "rR");
    ASSERT(g_sets == 0, "RTS refused with RTS/CTS flow control");
    keys(&c, "\033");
    ASSERT(!c.tui.lines_mode && !c.tui.popup_active, "esc closes");

    g_has_modem = false;
    keys(&c, "\001w");
    ASSERT(!c.tui.lines_mode && strstr(c.tui.flash, "no control lines"), "port without lines");
    c.serial.is_socket = true;
    keys(&c, "\001w");
    ASSERT(!c.tui.lines_mode && strstr(c.tui.flash, "local serial port"), "network port");
}

static void test_rs485(void) {
    SECTION("--rs485");
    zt_ctx c;
    char   why[160];
    ctx(&c);
    ASSERT(!rs485_parse(&c, NULL) &&
               c.serial.rs485_flags == (SER_RS485_ENABLED | SER_RS485_RTS_ON_SEND),
           "RTS on send by default");
    ASSERT(!rs485_parse(&c, "rts-after-send,rx-during-tx,delay-before=2,delay-after=15"),
           "all options");
    ASSERT(c.serial.rs485_flags ==
               (SER_RS485_ENABLED | SER_RS485_RTS_AFTER_SEND | SER_RS485_RX_DURING_TX),
           "flags");
    g_rs.flags = SER_RS485_TERMINATE_BUS; /* what the port had before us */
    ASSERT(serial_apply_lines(&c, why, sizeof why) == 0 && !why[0], "applied");
    ASSERT(g_rs.flags == c.serial.rs485_flags && g_rs.delay_rts_before_send == 2 &&
               g_rs.delay_rts_after_send == 15,
           "driver got the values");
    ASSERT(serial_apply_lines(&c, why, sizeof why) == 0, "applied again after a reconnect");
    serial_restore_rs485(&c);
    ASSERT(g_rs.flags == SER_RS485_TERMINATE_BUS, "old settings are put back");

    g_rs_can = ~(uint32_t)SER_RS485_RX_DURING_TX;
    ASSERT(serial_apply_lines(&c, why, sizeof why) == 0 && strstr(why, "rx-during-tx") &&
               !strstr(why, "rts-after"),
           "a dropped option is named");
    g_rs_can = 0;
    ASSERT(serial_apply_lines(&c, why, sizeof why) == -1, "mode refused by the driver");
    g_has_rs485 = false;
    ASSERT(serial_apply_lines(&c, why, sizeof why) == -1 && strstr(why, "no RS-485 support"),
           "driver without RS-485");

    static const char *const bad[] = {"x",
                                      "delay-before=",
                                      "delay-after=-1",
                                      "delay-after=9999",
                                      "rts-on-send,y",
                                      "delay-before=1x"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        ASSERT(rs485_parse(&c, bad[i]) != NULL, bad[i]);
}

int main(void) {
    if (!freopen("/dev/null", "w", stdout)) return 1;
    test_startup();
    test_dialog();
    test_rs485();
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
#endif
