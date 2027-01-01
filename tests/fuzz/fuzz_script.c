/**
 * @file fuzz_script.c
 * @brief libFuzzer target for scripts (ext/script.c): first the script text, then,
 *        after a NUL, what the device answers.
 *
 * Programs that would start a command or read another file are only parsed.
 *
 * @author  Iskandar Putra
 * @license MIT
 */
#include "zt_ctx.h"
#include "zt_internal.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static void swallow(zt_ctx *c, const unsigned char *buf, size_t n) {
    (void)c;
    volatile unsigned char sum = 0;
    for (size_t i = 0; i < n; i++)
        sum ^= buf[i];
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static zt_ctx c;
    /* glibc's regcomp doubles its memory with every nested repetition. Patterns
     * come from the user's file, never from the device, so that is not ours. */
    const uint8_t *cut = memchr(data, 0, size);
    size_t         n   = cut ? (size_t)(cut - data) : size;
    for (size_t i = 0; i + 1 < n; i++)
        if (data[i] == '{' && data[i + 1] >= '0' && data[i + 1] <= '9') return 0;
    int repeats = 0;
    for (size_t i = 0; i < n; i++)
        if (strchr("+*?{", data[i]) && ++repeats > 6) return 0;
    /* The script is in /proc/self/fd, where `include 0` would wait for the terminal. */
    if (memmem(data, n, "include", 7))
        for (size_t i = 0; i < n; i++)
            if (data[i] >= '0' && data[i] <= '9') return 0;
    int  fd = memfd_create("script", MFD_CLOEXEC);
    char path[64];
    if (fd < 0 || write(fd, data, n) != (ssize_t)n) abort();
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    if (memmem(data, n, "run", 3) || memmem(data, n, "include", 7) ||
        memmem(data, n, "sendfile", 8)) {
        script_check(path);
        close(fd);
        return 0;
    }
    memset(&c, 0, sizeof c);
    c.core.tx_direct = swallow;
    c.serial.fd      = open("/dev/null", O_RDWR | O_CLOEXEC);
    c.log.fd         = -1;
    if (script_start(&c, path) == 0) {
        for (size_t i = n + 1; i < size && c.ext.script; i += 7) {
            script_tick(&c);
            script_rx(&c, data + i, size - i < 7 ? size - i : 7);
        }
        script_tick(&c);
        script_stop(&c, "end");
    }
    close(c.serial.fd);
    close(fd);
    return 0;
}
