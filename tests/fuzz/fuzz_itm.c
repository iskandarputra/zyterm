/**
 * @file fuzz_itm.c
 * @brief libFuzzer target for --itm: any bytes, in any pieces, give the same text.
 *
 * @author  Iskandar Putra
 * @license MIT
 */
#include "zt_ctx.h"
#include "zt_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static zt_ctx c;
    if (size < 2 || size > 4096) return 0;
    unsigned char *a = malloc(size), *b = malloc(size);
    if (!a || !b) abort();
    char port[8], status[48];
    snprintf(port, sizeof port, "%u", data[0]);
    if (itm_setup(&c, port)) abort();
    size_t n = itm_rx(&c, data, size, a), k = 0;
    itm_status(&c, status, sizeof status);
    if (itm_setup(&c, port)) abort();
    for (size_t at = 0, step = 1 + data[1] % 9; at < size; at += step)
        k += itm_rx(&c, data + at, size - at < step ? size - at : step, b + k);
    if (k != n || memcmp(a, b, n)) abort();
    free(a);
    free(b);
    return 0;
}
