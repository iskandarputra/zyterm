/**
 * @file test_ymodem.c
 * @brief End-to-end test for the YMODEM sender (src/proto/xmodem.c: ymodem_send).
 *
 * ymodem_send is a single-file YMODEM-lite: a block-0 header carrying
 * "name\0size" then an XMODEM-CRC body in 1K (STX) blocks, ending with EOT and
 * a null block-0 — compatible with lrzsz `rb`. All device I/O funnels through
 * c->serial.fd, so we drive it against a socketpair whose far end a forked child
 * plays as a scripted YMODEM receiver: it validates the block-0 name/size, every
 * 1K block's number/complement/CRC, the EOT + null-block end-of-batch, and the
 * reassembled payload. The receiver is driven by a scripted sender the same way:
 * batches, hostile file names, damaged blocks, short files and cancelling.
 *
 * @author  Iskandar Putra
 * @license MIT
 */
#define _GNU_SOURCE 1
#include <fcntl.h>
#include <libgen.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../src/zt_ctx.h"
#include "../../src/zt_internal.h"

static int g_pass, g_fail;
#define ASSERT(cond, msg)                                                                      \
    do {                                                                                       \
        if (cond) {                                                                            \
            g_pass++;                                                                          \
            fprintf(stderr, "  ok    %s\n", (msg));                                            \
        } else {                                                                               \
            g_fail++;                                                                          \
            fprintf(stderr, "  FAIL  %s (%s:%d)\n", (msg), __FILE__, __LINE__);                \
        }                                                                                      \
    } while (0)
#define SECTION(name) fprintf(stderr, "\n=== %s ===\n", (name))

#define SOH           0x01
#define STX           0x02
#define EOT           0x04
#define ACK           0x06
#define NAK           0x15

static int rb(int fd, int ms) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    if (poll(&p, 1, ms) <= 0) return -1;
    unsigned char b;
    return read(fd, &b, 1) == 1 ? (int)b : -1;
}

/* Read the 132 bytes after a block header's SOH/STX (blk, ~blk, N data, 2 CRC)
 * for a 128-byte block; validate the CRC over the N data bytes. Returns 0 ok. */
static int read_and_check(int fd, unsigned char *blk_inv_data_crc, size_t datalen) {
    size_t total = 2 + datalen + 2;
    for (size_t i = 0; i < total; i++) {
        int x = rb(fd, 3000);
        if (x < 0) return -1;
        blk_inv_data_crc[i] = (unsigned char)x;
    }
    uint32_t crc = crc16_xmodem(blk_inv_data_crc + 2, datalen);
    uint32_t want =
        ((uint32_t)blk_inv_data_crc[2 + datalen] << 8) | blk_inv_data_crc[2 + datalen + 1];
    return crc == want ? 0 : -2;
}

/* Scripted YMODEM receiver. Returns 0 on a fully-valid transfer whose reassembled
 * payload matches `expected`, else a nonzero stage code. */
static int peer_ymodem_receiver(int fd, const char *name, const unsigned char *expected,
                                size_t len) {
    unsigned char c = 'C';
    if (write(fd, &c, 1) != 1) return 10;

    /* block 0: SOH, 0, 0xFF, 128-byte "name\0size", CRC16 */
    if (rb(fd, 3000) != SOH) return 11;
    unsigned char h[2 + 128 + 2];
    if (read_and_check(fd, h, 128) != 0) return 12;
    if (h[0] != 0x00 || h[1] != 0xFF) return 13;
    const char *hname = (const char *)(h + 2);
    if (strcmp(hname, name) != 0) return 14;
    long long hsize = atoll(hname + strlen(hname) + 1);
    if (hsize != (long long)len) return 15;
    unsigned char a = ACK;
    if (write(fd, &a, 1) != 1) return 16;
    c = 'C';
    if (write(fd, &c, 1) != 1) return 17; /* second 'C' requesting the body */

    /* body: 1K STX blocks, numbered from 1 */
    unsigned char got[1 << 16];
    size_t        glen = 0;
    int           blk  = 1;
    for (;;) {
        int first = rb(fd, 3000);
        if (first == EOT) {
            a = ACK;
            if (write(fd, &a, 1) != 1) return 20;
            if (write(fd, &c, 1) != 1) return 20; /* 'C': the next file, please */
            break;
        }
        if (first != STX) return 21;
        unsigned char b[2 + 1024 + 2];
        if (read_and_check(fd, b, 1024) != 0) return 22;
        if (b[0] != (blk & 0xFF)) return 23;
        if (b[1] != ((~blk) & 0xFF)) return 24;
        if (glen + 1024 <= sizeof got) {
            memcpy(got + glen, b + 2, 1024);
            glen += 1024;
        }
        a = ACK;
        if (write(fd, &a, 1) != 1) return 25;
        blk++;
    }

    /* end-of-batch: a null block-0 (SOH, 0, 0xFF, 128 zero bytes, CRC) */
    if (rb(fd, 3000) != SOH) return 30;
    unsigned char n[2 + 128 + 2];
    if (read_and_check(fd, n, 128) != 0) return 31;
    if (n[0] != 0x00 || n[1] != 0xFF) return 32;
    a = ACK;
    if (write(fd, &a, 1) != 1) return 33;

    if (glen < len) return 40;
    return memcmp(got, expected, len) == 0 ? 0 : 41;
}

/* ---- scripted YMODEM sender, for ymodem_receive ---- */

static void put_block(int fd, int num, const void *data, size_t n, size_t size, int damage) {
    unsigned char b[3 + 1024 + 2] = {0};
    b[0]                          = size == 1024 ? STX : SOH;
    b[1]                          = (unsigned char)num;
    b[2]                          = (unsigned char)~num;
    memcpy(b + 3, data, n);
    unsigned v  = crc16_xmodem(b + 3, size);
    b[3 + size] = (unsigned char)(v >> 8);
    b[4 + size] = (unsigned char)v;
    if (damage) b[40] ^= 0x10;
    (void)!write(fd, b, 5 + size);
}

static int until(int fd, int want) {
    for (int i = 0, b; i < 200 && (b = rb(fd, 3000)) >= 0; i++)
        if (b == want) return 0;
    return -1;
}

/* Send @p body under the raw block-0 content @p head. */
static int peer_file(int fd, const char *head, size_t hn, const unsigned char *body, size_t n,
                     int damage) {
    unsigned char eot = EOT;
    if (until(fd, 'C')) return 1;
    put_block(fd, 0, head, hn, 128, 0);
    if (until(fd, ACK) || until(fd, 'C')) return 2;
    int num = 1;
    for (size_t off = 0; off < n; off += 1024, num++) {
        size_t k = n - off < 1024 ? n - off : 1024;
        if (damage && num == 2) {
            put_block(fd, num, body + off, k, 1024, 1);
            if (until(fd, NAK)) return 3;
        }
        put_block(fd, num, body + off, k, 1024, 0);
        if (until(fd, ACK)) return 4;
        if (damage && num == 1) { /* as if the ACK got lost */
            put_block(fd, num, body + off, k, 1024, 0);
            if (until(fd, ACK)) return 5;
        }
    }
    (void)!write(fd, &eot, 1);
    return until(fd, ACK) ? 6 : 0;
}

static int same_file(const char *dir, const char *name, const unsigned char *want, size_t n) {
    char          path[256];
    unsigned char got[4096];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t r = read(fd, got, sizeof got);
    close(fd);
    unlink(path);
    return r == (ssize_t)n && memcmp(got, want, n) == 0;
}

static int cancel_wait(zt_ctx *c, struct pollfd *p, size_t n, int ms) {
    (void)c, (void)p, (void)n, (void)ms;
    return -1;
}

static void test_receive(const unsigned char *data, size_t len) {
    static const struct {
        const char *head, *saved;
    } names[] = {
        {"plain.bin", "plain.bin"},     {"../../up.bin", "up.bin"},
        {"/etc/passwd", "passwd"},      {"..", "received.bin"},
        {".profile", "profile"},        {"C:\\dir\\win.bin", "win.bin"},
        {"x\033]0;t\007y", "x_]0;t_y"}, {"plain.bin", "plain.bin.1"},
    };
    enum { N = sizeof names / sizeof names[0] };
    char dir[] = "/tmp/zyterm_ymr_XXXXXX";
    int  sp[2], st = 0;
    ASSERT(mkdtemp(dir) != NULL, "scratch directory");

    SECTION("ymodem_receive: a batch with hostile names, damage and a lost ACK");
    socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
    pid_t pid = fork();
    if (pid == 0) {
        close(sp[0]);
        for (int i = 0; i < N; i++) {
            char h[128];
            int  n = snprintf(h, sizeof h, "%s%c%zu", names[i].head, 0, len);
            int  r = peer_file(sp[1], h, (size_t)n, data, len, i == 0);
            if (r) _exit(r + i * 10);
        }
        if (until(sp[1], 'C')) _exit(200);
        put_block(sp[1], 0, "", 0, 128, 0);
        _exit(until(sp[1], ACK) ? 201 : 0);
    }
    close(sp[1]);
    zt_ctx c;
    memset(&c, 0, sizeof c);
    c.serial.fd        = sp[0];
    c.serial.is_socket = true;
    c.log.fd           = -1;
    alarm(20);
    int rc = ymodem_receive(&c, dir);
    alarm(0);
    close(sp[0]);
    waitpid(pid, &st, 0);
    ASSERT(rc == 0 && c.xfer.files == N, "the whole batch arrives");
    ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0, "the sender got every answer it needed");
    for (int i = 0; i < N; i++)
        ASSERT(same_file(dir, names[i].saved, data, len), names[i].saved);
    ASSERT(rmdir(dir) == 0, "nothing else was created");

    SECTION("ymodem_receive: a short file is an error");
    mkdir(dir, 0700);
    socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
    pid = fork();
    if (pid == 0) {
        close(sp[0]);
        _exit(peer_file(sp[1], "f\00099999", 7, data, len, 0));
    }
    close(sp[1]);
    c.serial.fd = sp[0];
    alarm(20);
    rc = ymodem_receive(&c, dir);
    alarm(0);
    close(sp[0]);
    waitpid(pid, &st, 0);
    ASSERT(rc == -1 && strstr(c.xfer.err, "incomplete"), "it says the file is incomplete");
    ASSERT(!same_file(dir, "f", data, len), "and no file has the final name");
    char part[64];
    snprintf(part, sizeof part, "%s/f.part", dir);
    ASSERT(unlink(part) == 0, "what arrived stays in f.part");

    SECTION("cancelling tells the device");
    socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
    c.serial.fd    = sp[0];
    c.core.io_wait = cancel_wait;
    rc             = ymodem_receive(&c, dir);
    ASSERT(rc == -1 && !strcmp(c.xfer.err, "cancelled"), "the reason is kept");
    ASSERT(until(sp[1], 0x18) == 0 && rb(sp[1], 100) == 0x18, "two CANs are sent");
    close(sp[0]);
    close(sp[1]);
    rmdir(dir);
}

static void on_alarm(int sig) {
    (void)sig;
    static const char m[] = "  FAIL  a transfer HUNG\n";
    ssize_t           w   = write(2, m, sizeof m - 1);
    (void)w;
    _exit(1);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGALRM, on_alarm);

    const size_t  LEN = 1500; /* spans two 1K blocks (1024 + 476, padded) */
    unsigned char payload[1500];
    for (size_t i = 0; i < LEN; i++)
        payload[i] = (unsigned char)((i * 73 + 5) & 0xFF);

    SECTION("ymodem_send — block-0 header + 1K blocks validated by a scripted receiver");
    {
        char tmpl[] = "/tmp/zyterm_ym_src_XXXXXX";
        int  sfd    = mkstemp(tmpl);
        ASSERT(sfd >= 0 && write(sfd, payload, LEN) == (ssize_t)LEN, "source file written");
        close(sfd);

        /* basename the sender will put in block 0 */
        char tmpcopy[64];
        snprintf(tmpcopy, sizeof tmpcopy, "%s", tmpl);
        char *name = basename(tmpcopy);

        int   sp[2];
        ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0, "socketpair");
        pid_t pid = fork();
        if (pid == 0) {
            close(sp[0]);
            _exit(peer_ymodem_receiver(sp[1], name, payload, LEN));
        }
        close(sp[1]);

        zt_ctx c;
        memset(&c, 0, sizeof c);
        c.serial.fd = sp[0];
        c.log.fd    = -1;
        alarm(10);
        int rc = ymodem_send(&c, tmpl);
        alarm(0);
        int st = 0;
        waitpid(pid, &st, 0);

        ASSERT(rc == 0, "ymodem_send returns 0");
        ASSERT(WIFEXITED(st) && WEXITSTATUS(st) == 0,
               "receiver validated block-0 name/size, 1K block framing/CRC, EOT + null block, "
               "payload");
        close(sp[0]);
        unlink(tmpl);
    }

    test_receive(payload, LEN);

    fprintf(stderr, "\n========================================\n");
    fprintf(stderr, "%d passed, %d failed\n", g_pass, g_fail);
    fprintf(stderr, "========================================\n");
    return g_fail == 0 ? 0 : 1;
}
