/**
 * @file fuzz_can.c
 * @brief libFuzzer target for CAN (proto/can.c): the same bytes come from the
 *        adapter and from the keyboard. Whatever is accepted must survive a round trip.
 *
 * @author  Iskandar Putra
 * @license MIT
 */
#include "zt_ctx.h"
#include "zt_internal.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void sent(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (can_tx(c, buf, n)) abort(); /* only the adapter's own commands come here */
    if (!n || n > ZT_SLCAN_MAX || buf[n - 1] != '\r') abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static zt_ctx c;
    static int    once;
    if (!once++) {
        int nul = open("/dev/null", O_WRONLY | O_CLOEXEC);
        dup2(nul, STDERR_FILENO);
        dup2(nul, STDOUT_FILENO);
        close(nul);
        c.core.tx_direct = sent;
        c.log.fd         = -1;
    }
    zt_can_frame f, g;
    char         wire[ZT_SLCAN_MAX], text[ZT_CAN_TEXT_MAX];
    if (slcan_decode((const char *)data, size, &f)) {
        size_t n = slcan_encode(&f, wire);
        if (n > sizeof wire || !slcan_decode(wire, n - 1, &g) || memcmp(&f, &g, sizeof f))
            abort();
        struct timespec t = {INT32_MAX, 999999999};
        if (can_format(&f, text) >= sizeof text || can_format_log(&f, &t, text) >= sizeof text)
            abort();
    }
    if (!can_parse((const char *)data, size, &f)) {
        size_t n = slcan_encode(&f, wire);
        if (n > sizeof wire || !slcan_decode(wire, n - 1, &g) || memcmp(&f, &g, sizeof f))
            abort();
    }
    if (can_setup(&c, size & 1 ? "500k,tx,fd=5M" : "125k,tx")) abort();
    can_open(&c);
    for (size_t at = 0; at < size;) {
        size_t               k = size - at > 4096 ? 4096 : size - at;
        const unsigned char *out;
        size_t               n = can_rx(&c, data + at, k, &out);
        if (n > ZT_CAN_TEXT_CAP || (n && out[n - 1] != '\n')) abort();
        at += k;
    }
    can_tx(&c, data, size);
    for (int i = 0; i < can_id_count(&c); i++) {
        char id[12], row[96];
        can_id_row(&c, i, id, row);
    }
    can_free(&c);
    return 0;
}
