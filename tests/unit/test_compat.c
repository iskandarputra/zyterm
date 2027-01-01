/**
 * @file test_compat.c
 * @brief core/compat.c: the same behaviour on every system.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "test_pty.h"
#include "zt_ctx.h"
#include "zyterm/internal/serial.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/un.h>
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

static bool flags(int fd, bool nonblock) {
    return (fcntl(fd, F_GETFD) & FD_CLOEXEC) && !(fcntl(fd, F_GETFL) & O_NONBLOCK) == !nonblock;
}

static void test_descriptors(void) {
    SECTION("descriptors");
    int p[2];
    ASSERT(zt_pipe2(p, O_CLOEXEC) == 0 && flags(p[0], false) && flags(p[1], false), "pipe");
    close(p[0]);
    close(p[1]);
    ASSERT(zt_pipe2(p, O_CLOEXEC | O_NONBLOCK) == 0 && flags(p[0], true) && flags(p[1], true),
           "non-blocking pipe");
    close(p[0]);
    close(p[1]);
    ASSERT(zt_socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, p) == 0 && flags(p[0], false),
           "socketpair");
    ASSERT(zt_peer_is_self(p[0]), "the peer is us");
    close(p[0]);
    close(p[1]);

    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "/tmp/zyterm_compat_%ld", (long)getpid());
    int l = zt_socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int c = zt_socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    ASSERT(flags(l, false) && flags(c, true), "socket");
    ASSERT(bind(l, (void *)&a, sizeof a) == 0 && listen(l, 1) == 0 &&
               connect(c, (void *)&a, sizeof a) == 0,
           "connect");
    int s = zt_accept(l);
    ASSERT(s >= 0 && flags(s, true), "accept");
    ASSERT(zt_peer_is_self(s) && zt_peer_is_self(c), "both ends see the same user");
    close(s);
    close(c);
    close(l);
    unlink(a.sun_path);
}

static void test_rename(void) {
    SECTION("rename never replaces");
    char d[] = "/tmp/zyterm_compat_XXXXXX", a[64], b[64];
    if (!mkdtemp(d)) exit(99);
    snprintf(a, sizeof a, "%s/a", d);
    snprintf(b, sizeof b, "%s/b", d);
    close(open(a, O_CREAT | O_WRONLY, 0600));
    ASSERT(zt_rename_noreplace(a, b) == 0 && access(a, F_OK) != 0, "a free name");
    close(open(a, O_CREAT | O_WRONLY, 0600));
    ASSERT(zt_rename_noreplace(a, b) != 0 && errno == EEXIST && access(a, F_OK) == 0,
           "a used one");
    unlink(a);
    unlink(b);
    rmdir(d);
}

typedef int poll_fn(struct pollfd *, nfds_t, int);

static void poll_cases(poll_fn *fn) {
    int m, s, p[2];
    if (openpty(&m, &s, NULL, NULL, NULL) != 0 || zt_pipe2(p, O_CLOEXEC) != 0) exit(99);
    struct termios t;
    tcgetattr(s, &t);
    cfmakeraw(&t);
    tcsetattr(s, TCSANOW, &t);
    struct pollfd f[3] = {
        {.fd = s, .events = POLLIN}, {.fd = -1}, {.fd = p[0], .events = POLLIN}};
    ASSERT(fn(f, 3, 0) == 0 && !f[0].revents && !f[2].revents, "nothing to do");
    ASSERT(fn(f, 3, 30) == 0, "it waits");
    ASSERT(write(m, "x", 1) == 1 && fn(f, 3, 2000) == 1 && f[0].revents == POLLIN, "a device");
    char c;
    ASSERT(read(s, &c, 1) == 1 && write(p[1], "x", 1) == 1 && fn(f, 3, 2000) == 1 &&
               f[2].revents == POLLIN && !f[0].revents,
           "a pipe");
    f[0].events = POLLIN | POLLOUT;
    ASSERT(fn(f, 3, 2000) == 2 && f[0].revents == POLLOUT, "room to write");
    f[0].events = POLLIN;
    close(m);
    ASSERT(fn(f, 1, 2000) == 1 && (f[0].revents & POLLHUP), "the device is gone");
    close(s);
    close(p[0]);
    close(p[1]);
}

static void test_speed(void) {
    SECTION("speeds");
    int m, s;
    if (openpty(&m, &s, NULL, NULL, NULL) != 0) exit(99);
    ASSERT(set_custom_baud(s, 9600) == 0, "a standard speed");
    struct termios t;
    tcgetattr(s, &t);
    speed_t before = cfgetospeed(&t); /* old glibc has no number for it */
    ASSERT(apply_flow(s, 2) == 0 && apply_char_format(s, 8, 'n', 2) == 0, "other settings");
    ASSERT(tcgetattr(s, &t) == 0 && cfgetospeed(&t) == before, "leave it alone");
    close(m);
    close(s);
}

int main(void) {
    alarm(30);
    test_descriptors();
    test_rename();
    SECTION("poll");
    poll_cases(zt_poll);
    SECTION("poll with select");
    poll_cases(zt_poll_select);
    test_speed();
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
