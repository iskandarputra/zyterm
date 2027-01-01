/**
 * @file test_pcapng.c
 * @brief --pcapng: block layout, both directions, continuing a file, and a full disk.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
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

static zt_ctx        c;
static char          g_path[] = "/tmp/zt_pcapng_XXXXXX";
static unsigned char g_file[400000];

static uint32_t      u32(const unsigned char *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

/* Walk every block. Returns how many packets there are, or -1 if the file is broken. */
static int walk(const unsigned char **last) {
    int    fd = open(g_path, O_RDONLY), packets = 0;
    size_t n = 0;
    for (ssize_t r; (r = read(fd, g_file + n, sizeof g_file - n)) > 0;)
        n += (size_t)r;
    close(fd);
    for (size_t at = 0; at < n;) {
        if (n - at < 12) return -1;
        uint32_t len = u32(g_file + at + 4);
        if (len % 4 || len < 12 || len > n - at || u32(g_file + at + len - 4) != len) return -1;
        if (u32(g_file + at) == 6) {
            packets++;
            *last = g_file + at;
        }
        at += len;
    }
    return packets;
}

static void test_packets(void) {
    SECTION("packets");
    const unsigned char  *p = NULL;
    const struct timespec t = {0x12345678, 999999999};
    static unsigned char  big[80000];
    c.serial.device = "/dev/ttyUSB0";
    ASSERT(pcapng_open(&c, g_path) == 0 && walk(&p) == 0, "an empty recording is valid");

    c.serial.modem_lines = TIOCM_CTS | TIOCM_DTR;
    for (size_t n = 1; n <= 5; n++) {
        pcapng_packet(&c, true, &t, (const unsigned char *)"hello", n);
        ASSERT(walk(&p) == (int)n && u32(p + 20) == n + 12 && !memcmp(p + 40, "hello", n),
               "any length");
    }
    static const unsigned char head[] = {0x12, 0x34, 0x56, 0x78, 0, 0x0F,
                                         0x42, 0x3F, 1,    0x11, 0, 0};
    ASSERT(!memcmp(p + 28, head, 12), "time, direction and lines");
    uint64_t ns = (uint64_t)u32(p + 12) << 32 | u32(p + 16);
    ASSERT(ns == 0x12345678ull * 1000000000u + 999999999u, "time in nanoseconds");
    pcapng_now(&c, false, big, sizeof big);
    ASSERT(walk(&p) == 5 + (int)((sizeof big + 65535) / 65536) && p[36] == 2, "a large read");
    pcapng_packet(&c, true, &t, big, 0);
    ASSERT(walk(&p) == 5 + (int)((sizeof big + 65535) / 65536),
           "nothing sent, nothing written");
    pcapng_close(&c);
    pcapng_now(&c, false, big, 1);

    int before = walk(&p);
    ASSERT(pcapng_open(&c, g_path) == 0, "open again");
    pcapng_now(&c, false, big, 1);
    ASSERT(walk(&p) == before + 1, "a file is continued");
}

static void test_full_disk(void) {
    SECTION("full disk");
    const unsigned char *p = NULL;
    static unsigned char data[1000];
    struct stat          st;
    struct rlimit        old, lim;
    signal(SIGXFSZ, SIG_IGN);
    stat(g_path, &st);
    getrlimit(RLIMIT_FSIZE, &old);
    lim          = old;
    lim.rlim_cur = (rlim_t)st.st_size + 500;
    setrlimit(RLIMIT_FSIZE, &lim);
    int before = walk(&p);
    pcapng_now(&c, false, data, sizeof data);
    setrlimit(RLIMIT_FSIZE, &old);
    ASSERT(!c.log.pcap_on, "recording stops");
    ASSERT(walk(&p) == before, "and no half packet is left");
}

static void test_other_files(void) {
    SECTION("other files");
    int fd = open(g_path, O_WRONLY | O_TRUNC);
    ASSERT(write(fd, "my notes", 8) == 8, "setup");
    close(fd);
    ASSERT(pcapng_open(&c, g_path) == -1 && errno == EEXIST, "a text file is refused");
    struct stat st;
    ASSERT(stat(g_path, &st) == 0 && st.st_size == 8, "and untouched");
    ASSERT(pcapng_open(&c, "/dev/null") == -1 && !c.log.pcap_on, "a device is refused");
    ASSERT(pcapng_open(&c, "/nonexistent/x") == -1 && errno == ENOENT, "no such directory");
}

int main(void) {
    alarm(30);
    if (!freopen("/dev/null", "w", stdout)) return 1;
    int fd = mkstemp(g_path);
    if (fd < 0) return 1;
    close(fd);
    c.log.fd = -1;
    test_packets();
    test_full_disk();
    test_other_files();
    unlink(g_path);
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
