/**
 * @file test_can.c
 * @brief CAN through an slcan adapter: frames, the setup of both dialects, and
 *        what may be sent.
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
#define SECTION(name) fprintf(stderr, "\n=== %s ===\n", (name))

static zt_ctx c;
static char   g_tx[4096];

static void   take_tx(zt_ctx *x, const unsigned char *b, size_t n) {
    if (!can_tx(x, b, n)) strncat(g_tx, (const char *)b, n);
}
static void type(const char *s) {
    g_tx[0]        = 0;
    c.tui.flash[0] = 0;
    take_tx(&c, (const unsigned char *)s, strlen(s));
}
/* What the display gets for these bytes. */
static const char *rx(const char *s) {
    static char          out[ZT_CAN_TEXT_CAP + 1];
    const unsigned char *t;
    size_t               n = can_rx(&c, (const unsigned char *)s, strlen(s), &t);
    memcpy(out, t, n);
    out[n] = 0;
    return out;
}
static bool shows(const char *wire, const char *text) {
    return !strcmp(rx(wire), text);
}

static bool round_trip(const char *text, const char *wire) {
    zt_can_frame f, g;
    char         out[ZT_SLCAN_MAX];
    if (can_parse(text, strlen(text), &f)) return false;
    size_t n = slcan_encode(&f, out);
    return n == strlen(wire) && !memcmp(out, wire, n) && slcan_decode(out, n - 1, &g) &&
           !memcmp(&f, &g, sizeof f);
}

static void test_frames(void) {
    SECTION("frames");
    ASSERT(round_trip("123#DEADbeef", "t1234DEADBEEF\r"), "data");
    ASSERT(round_trip("7FF#", "t7FF0\r"), "no data");
    ASSERT(round_trip("1ABCDEF0#11.22", "T1ABCDEF021122\r"), "29-bit ID");
    ASSERT(round_trip("123#R4", "r1234\r"), "remote request");
    ASSERT(round_trip("123##0112233445566778899AABBCC", "d1239112233445566778899AABBCC\r"),
           "FD");
    ASSERT(round_trip("123##111", "b123111\r"), "FD, fast");
    zt_can_frame             f;
    static const char *const bad[] = {"",
                                      "123",
                                      "12#00",
                                      "800#",
                                      "123#1",
                                      "123#112233445566778899",
                                      "FFFFFFFF#",
                                      "123#GG",
                                      "123##",
                                      "123#R9",
                                      "123##0112233445566778899"};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
        ASSERT(can_parse(bad[i], strlen(bad[i]), &f) != NULL, bad[i]);
    static const char *const wire[] = {
        "t",     "t123",  "t1232AA",   "t1239112233445566778899", "t8000", "t1231AA1",
        "x1230", "t12G0", "TFFFFFFFF0"};
    for (size_t i = 0; i < sizeof wire / sizeof wire[0]; i++)
        ASSERT(!slcan_decode(wire[i], strlen(wire[i]), &f), wire[i]);
    ASSERT(slcan_decode("t1231AA1234", 11, &f) && f.len == 1, "a time stamp is skipped");

    char            line[ZT_CAN_TEXT_MAX];
    struct timespec t = {1436509052, 249713000};
    can_parse("123##1AABB", 10, &f);
    line[can_format_log(&f, &t, line)] = 0;
    ASSERT(!strcmp(line, "(1436509052.249713) can0 123##1AABB\n"), "candump log");
}

static void test_setup(void) {
    SECTION("the adapter");
    ASSERT(can_setup(&c, "9600") && can_setup(&c, "tx") && can_setup(&c, "500k,rx") &&
               can_setup(&c, "800k,canable") && !c.proto.can,
           "bad options");

    ASSERT(!can_setup(&c, "500k"), "500k");
    can_open(&c);
    ASSERT(!strcmp(g_tx, "\r"), "one command at a time");
    rx("\a");
    rx("\a");
    rx("\r");
    ASSERT(!strcmp(g_tx, "\rC\rS6\rL\r"), "LAWICEL listens with L");
    char st[48];
    can_status(&c, st, sizeof st);
    ASSERT(!strcmp(st, "CAN 500k ..."), "not ready yet");
    rx("\r");
    can_status(&c, st, sizeof st);
    ASSERT(!strcmp(st, "CAN 500k listen") && can_due_ms(&c) == -1, "ready");

    g_tx[0] = 0;
    can_open(&c);
    rx("\r\r\a");
    can_status(&c, st, sizeof st);
    ASSERT(strstr(c.tui.flash, "refuses S6") != NULL, "a refused speed is named");
    rx("\r");
    can_status(&c, st, sizeof st);
    ASSERT(!strcmp(st, "CAN 500k refused"), "and stays visible");

    ASSERT(!can_setup(&c, "1M,fd=5M"), "FD");
    g_tx[0] = 0;
    can_open(&c);
    for (int i = 0; i < 400 && can_due_ms(&c) >= 0; i++) {
        can_tick(&c);
        usleep(10000);
    }
    ASSERT(!strcmp(g_tx, "\rC\rS8\rY5\rM1\rO\r"), "CANable listens with M1");
    can_status(&c, st, sizeof st);
    ASSERT(!strcmp(st, "CAN 1M? listen"), "silence is not a confirmation");
}

static void test_receive(void) {
    SECTION("receiving");
    can_setup(&c, "500k");
    ASSERT(shows("t1232DEAD\r", "123       [2]  DE AD\n"), "a frame");
    ASSERT(shows("T1234567", "") &&
               shows("80\rr1002\r", "12345678  [0]\n100       [2]  remote request\n"),
           "cut anywhere");
    ASSERT(shows("garbage\rt1230\r", "123       [0]\n"), "after garbage");
    char noise[1000];
    memset(noise, 'x', sizeof noise - 1);
    noise[999] = 0;
    rx(noise);
    ASSERT(shows("\rt1230\r", "123       [0]\n"), "after an endless line");
    char id[12], row[96];
    ASSERT(can_id_count(&c) == 3, "three IDs");
    can_id_row(&c, 1, id, row);
    ASSERT(!strcmp(id, "123") && strstr(row, " 3"), "counted");
    can_id_row(&c, 2, id, row);
    ASSERT(!strcmp(id, "12345678"), "sorted");

    char many[4097];
    for (int i = 0; i + 6 <= 4096; i += 6)
        memcpy(many + i, "t0000\r", 7);
    int lines = 0;
    for (const char *p = rx(many); (p = strchr(p, '\n')); p++)
        lines++;
    ASSERT(lines == 682, "the shortest frames fit");
}

static void test_send(void) {
    SECTION("sending");
    can_setup(&c, "500k");
    type("123#11\r");
    ASSERT(!g_tx[0] && strstr(c.tui.flash, "listening only"), "not unless allowed");
    can_setup(&c, "500k,tx");
    type("123#1");
    ASSERT(!g_tx[0], "a line at a time");
    type("1\n");
    ASSERT(!strcmp(g_tx, "t123111\r"), "sent");
    type("nonsense\r");
    ASSERT(!g_tx[0] && strstr(c.tui.flash, "not sent"), "a typing mistake");
    type("123##111\r");
    ASSERT(!g_tx[0] && strstr(c.tui.flash, "fd="), "FD without FD");
    type("C\rS0\rO\r");
    ASSERT(!g_tx[0], "no way to send commands to the adapter");
    c.serial.fd = open("/dev/null", O_RDWR);
    ASSERT(xfer_run(&c, ZT_XFER_XMODEM, true, "/etc/passwd") == -1 &&
               !strcmp(c.xfer.err, "not with --can"),
           "no file transfer past the check");
    can_close(&c);
    ASSERT(!strcmp(g_tx, "C\r"), "closed at the end");
    close(c.serial.fd);
    c.serial.fd = -1;
}

int main(void) {
    alarm(30);
    if (!freopen("/dev/null", "w", stdout)) return 1;
    c.core.tx_direct = take_tx;
    c.log.fd         = -1;
    test_frames();
    test_setup();
    test_receive();
    test_send();
    can_free(&c);
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
