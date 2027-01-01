/**
 * @file test_reconnect_tcp.c
 * @brief ZT-060: when a TCP peer closes, the real binary must reconnect and keep
 *        receiving, with and without --threaded. It used to spin on read()==0.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include "test_pty.h"
#include "zyterm/internal/compat.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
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

static long ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Read the UI until @p want shows up or @p ms pass. */
static int ui_wait(int ui, const char *want, int ms) {
    static char acc[1 << 18];
    size_t      n = 0;
    for (int t = 0; t < ms; t += 50) {
        struct pollfd p = {.fd = ui, .events = POLLIN};
        if (poll(&p, 1, 50) > 0) {
            ssize_t r = read(ui, acc + n, sizeof acc - 1 - n);
            if (r <= 0) return 0;
            n += (size_t)r;
            if (memmem(acc, n, want, strlen(want))) return 1;
        }
    }
    return 0;
}

/* accept() while keeping the UI pty drained so zyterm never blocks on output. */
static int accept_wait(int lfd, int ui, int ms) {
    for (int t = 0; t < ms; t += 50) {
        struct pollfd p[2] = {{.fd = lfd, .events = POLLIN}, {.fd = ui, .events = POLLIN}};
        if (poll(p, 2, 50) <= 0) continue;
        if (p[0].revents) return accept(lfd, NULL, NULL);
        char junk[4096];
        if (p[1].revents && read(ui, junk, sizeof junk) <= 0) return -1;
    }
    return -1;
}

static void run(const char *bin, const char *extra) {
    int                lfd = zt_socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in a   = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t          al  = sizeof a;
    ASSERT(bind(lfd, (struct sockaddr *)&a, sizeof a) == 0 && listen(lfd, 4) == 0 &&
               getsockname(lfd, (struct sockaddr *)&a, &al) == 0,
           "listener");
    char url[64];
    snprintf(url, sizeof url, "tcp://127.0.0.1:%u", ntohs(a.sin_port));
    int            ui;
    struct winsize ws  = {.ws_row = 24, .ws_col = 80};
    pid_t          pid = forkpty(&ui, NULL, NULL, &ws);
    if (pid == 0) {
        if (extra)
            execl(bin, bin, extra, "--on-connect", "send:HI\\r", url, (char *)NULL);
        else
            execl(bin, bin, "--on-connect", "send:HI\\r", url, (char *)NULL);
        _exit(127);
    }
    int s = accept_wait(lfd, ui, 5000);
    ASSERT(s >= 0, "first connection");
    ASSERT(write(s, "FIRST\r\n", 7) == 7 && ui_wait(ui, "FIRST", 5000), "data shown");
    close(s);
    s = accept_wait(lfd, ui, 8000);
    ASSERT(s >= 0, "reconnects after the peer closes");
    if (s >= 0) {
        ASSERT(write(s, "SECOND\r\n", 8) == 8 && ui_wait(ui, "SECOND", 5000),
               "data flows after reconnect");
        close(s);
    }
    /* A peer that hangs up at once: called about once a second, and the hook runs each
     * time (ZT-098). */
    int  greeted = 0;
    long began   = ms_now();
    for (int i = 0; i < 3; i++) {
        s = accept_wait(lfd, ui, 8000);
        for (int t = 0; s >= 0 && t < 3000; t += 50) { /* and keep the UI drained */
            struct pollfd p[2] = {{.fd = s, .events = POLLIN}, {.fd = ui, .events = POLLIN}};
            char          b[4096];
            if (poll(p, 2, 50) <= 0) continue;
            if (p[0].revents) {
                greeted += read(s, b, sizeof b) == 3;
                break;
            }
            if (p[1].revents && read(ui, b, sizeof b) <= 0) break;
        }
        if (s >= 0) close(s);
    }
    ASSERT(greeted == 3, "--on-connect runs on every connection");
    ASSERT(ms_now() - began > 1500, "and a peer that hangs up is not hammered");
    kill(pid, SIGTERM);
    int st = 0;
    for (int i = 0; i < 100 && waitpid(pid, &st, WNOHANG) == 0; i++) {
        char          junk[4096];
        struct pollfd p = {.fd = ui, .events = POLLIN};
        if (poll(&p, 1, 50) > 0 && read(ui, junk, sizeof junk) <= 0) usleep(50000);
        if (i == 99) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            ASSERT(0, "quits on SIGTERM");
        }
    }
    close(ui);
    close(lfd);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    const char *cand[] = {"../zyterm", "./zyterm", "../../zyterm", "../../../zyterm"};
    const char *bin    = NULL;
    for (size_t i = 0; i < 4 && !bin; i++) {
        /* X_OK alone also matches the project directory, itself named zyterm */
        int fd = open(cand[i], O_RDONLY | O_DIRECTORY);
        if (fd >= 0)
            close(fd);
        else if (access(cand[i], X_OK) == 0)
            bin = cand[i];
    }
    if (!bin) {
        fprintf(stderr, "SKIP: ./zyterm not built\n");
        return 0;
    }
    run(bin, NULL);
    run(bin, "--threaded");
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
