/**
 * @file test_itm.c
 * @brief --itm: the text of one port out of an SWO stream.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <stdio.h>
#include <string.h>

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

static zt_ctx c;

/* The bytes come whole, then one at a time: the result must be the same. */
static bool gives(const char *port, const char *in, size_t n, const char *want) {
    for (int piece = 0; piece < 2; piece++) {
        unsigned char buf[256], out[256];
        size_t        k = 0;
        if (itm_setup(&c, port)) return false;
        memcpy(buf, in, n);
        if (!piece)
            k = itm_rx(&c, buf, n, out);
        else
            for (size_t i = 0; i < n; i++)
                k += itm_rx(&c, buf + i, 1, out + k);
        if (k != strlen(want) || memcmp(out, want, k)) return false;
    }
    return true;
}
#define GIVES(port, in, want) gives(port, in, sizeof(in) - 1, want)

int main(void) {
    char st[48];
    ASSERT(GIVES(NULL, "\x01H\x01i\x01\n", "Hi\n"), "one character per packet");
    ASSERT(GIVES("0", "\x03zyte\x02rm", "zyterm"), "four and two characters");
    ASSERT(GIVES(NULL, "\x03ok\0\0\x01!", "ok!"), "padding");
    ASSERT(GIVES("1", "\x01x\x09y", "y"), "another port");
    ASSERT(GIVES("33", "\x09n\x18\x09y\x08\x09n", "y"), "ports above 31 come in pages");
    ASSERT(GIVES(NULL, "\x05\x01\x0e""ab\x17PPPP\x47wwww\x01t", "t"), "hardware trace");
    ASSERT(GIVES(NULL, "\xc0\x81\x82\x03\x01t\x30\x01u", "tu"), "local time stamps");
    ASSERT(GIVES(NULL, "\x94\x81\x82\x83\x04\xb4\x81\x01\x01t", "t"), "global time stamps");
    ASSERT(GIVES(NULL, "\x03zz\0\0\0\0\0\0\x80\x01t", "zzt"), "synchronisation");
    ASSERT(GIVES(NULL, "\x17\0\0\0\0\0\x80\x01t", "t"), "inside a cut packet too");
    ASSERT(GIVES(NULL, "\x17\x80\0\0\x80\x01t", "t"), "data that only looks like it");

    itm_setup(&c, NULL);
    itm_status(&c, st, sizeof st);
    ASSERT(!strcmp(st, "ITM 0"), "status");
    unsigned char out[8];
    itm_rx(&c, (const unsigned char *)"\x09x", 2, out);
    itm_status(&c, st, sizeof st);
    ASSERT(!strcmp(st, "ITM 0 other ports only"), "the wrong port is visible");
    itm_rx(&c, (const unsigned char *)"\x01y\x70\x70", 4, out);
    itm_status(&c, st, sizeof st);
    ASSERT(!strcmp(st, "ITM 0 2 lost"), "overflow is counted");

    ASSERT(itm_setup(&c, "256") && itm_setup(&c, "") && itm_setup(&c, "-1") &&
               itm_setup(&c, "99999999999") && !itm_setup(&c, "255"),
           "ports");
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
