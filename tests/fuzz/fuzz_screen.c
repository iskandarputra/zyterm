/**
 * @file fuzz_screen.c
 * @brief libFuzzer target for the full-screen filter (proto/screen_filter.c).
 *
 * Besides memory safety it checks the promise of ADR-0011 on whatever comes out:
 * no string sequence, no raw C1 byte, no window operation, and the same result
 * however the input was cut into reads.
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
    if (size > 8192) size = 8192;
    unsigned char *a = malloc(ZT_SCREEN_OUT_CAP(size)), *b = malloc(size * 128 + 128);
    if (!a || !b) abort();
    zt_screen_parser p = {0}, q = {0};
    size_t           n = screen_filter(&p, data, size, a), m = 0;
    for (size_t i = 0; i < size; i++) {
        unsigned char one[ZT_SCREEN_OUT_CAP(1)];
        size_t        k = screen_filter(&q, data + i, 1, one);
        if (k > sizeof one) abort();
        memcpy(b + m, one, k);
        m += k;
    }
    if (n > ZT_SCREEN_OUT_CAP(size) || n != m || memcmp(a, b, n) != 0) abort();
    for (size_t i = 0; i < n; i++) {
        if (a[i] == 0x05 || a[i] == 0x7F) abort();
        if (a[i] == 0xC2 && i + 1 < n && a[i + 1] < 0xA0) abort();
        if (a[i] != 0x1B) continue;
        if (i + 1 >= n || strchr("]PX^_kc%", a[i + 1])) abort();
        if (a[i + 1] != '[') continue;
        size_t e = i + 2;
        while (e < n && a[e] >= 0x20 && a[e] <= 0x3F)
            e++;
        if (e >= n || strchr("tixy", a[e])) abort();
        if (a[e] == 'u' && a[i + 2] >= '<' && a[i + 2] <= '?') abort(); /* keyboard mode */
        if (a[e] == 'm' && a[i + 2] == '>') abort();
    }
    free(a);
    free(b);
    return 0;
}
