/**
 * @file test_open.c
 * @brief Opening a port: the lock against other programs, connecting without
 *        blocking (ZT-079), and profiles that survive a round trip.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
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

/* A name server that takes its time: this replaces the libc function for the
 * whole test program. Only numeric 127.0.0.1 and "nowhere" are asked for. */
static atomic_int g_lookup_ms;

int               getaddrinfo(const char *host, const char *port, const struct addrinfo *hints,
                              struct addrinfo **res) {
    (void)hints;
    usleep((useconds_t)atomic_load(&g_lookup_ms) * 1000);
    if (strcmp(host, "127.0.0.1") != 0) return EAI_NONAME;
    struct {
        struct addrinfo    ai;
        struct sockaddr_in sin;
    } *r                   = calloc(1, sizeof *r);
    r->sin.sin_family      = AF_INET;
    r->sin.sin_port        = htons((uint16_t)atoi(port));
    r->sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    r->ai.ai_family        = AF_INET;
    r->ai.ai_socktype      = SOCK_STREAM;
    r->ai.ai_addr          = (struct sockaddr *)&r->sin;
    r->ai.ai_addrlen       = sizeof r->sin;
    *res                   = &r->ai;
    return 0;
}
void freeaddrinfo(struct addrinfo *res) {
    free(res);
}

static double ms_since(const struct timespec *t0) {
    struct timespec t;
    now(&t);
    return ts_diff_sec(&t, t0) * 1000.0;
}

static void test_lock(void) {
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    grantpt(m);
    unlockpt(m);
    char path[128];
    snprintf(path, sizeof path, "%s", ptsname(m));

    int a = try_reopen_serial(path, 115200, 8, 'n', 1, 0);
    ASSERT(a >= 0, "first open");
    int probe = open(path, O_RDWR | O_NOCTTY);
    if (flock(probe, LOCK_EX | LOCK_NB) == 0) {
        fprintf(stderr, "  (this system does not lock terminals)\n");
        close(probe);
        close(a);
        close(m);
        return;
    }
    errno = 0;
    ASSERT(try_reopen_serial(path, 115200, 8, 'n', 1, 0) == -1 && errno == EBUSY,
           "a second open is refused");
    ASSERT(!serial_open_err_transient(EBUSY), "and zyterm says so instead of waiting");

    serial_use_lock(false);
    int b = try_reopen_serial(path, 115200, 8, 'n', 1, 0);
    ASSERT(b >= 0, "--no-lock opens it anyway");
    close(b);
    serial_use_lock(true);

    zt_ctx *c           = calloc(1, sizeof *c);
    c->serial.device    = path;
    c->serial.fd        = a;
    c->serial.baud      = 115200;
    c->serial.data_bits = 8;
    c->serial.parity    = 'n';
    c->serial.stop_bits = 1;
    pid_t board         = fork();
    if (board == 0) { /* keeps talking: every open throws away what is waiting */
        while (write(m, "hello\n", 6) == 6)
            usleep(20000);
        _exit(0);
    }
    ASSERT(autobaud_probe(c) == 0, "our own lock does not stop autobaud");
    kill(board, SIGKILL);
    waitpid(board, NULL, 0);
    ASSERT(flock(probe, LOCK_EX | LOCK_NB) != 0, "the port is locked again after it");
    close(c->serial.fd);
    ASSERT(flock(probe, LOCK_EX | LOCK_NB) == 0, "closing gives it back");
    close(probe);
    close(m);
    free(c);
}

static void test_lock_files(void) {
    char dir[] = "/tmp/zt_lock_XXXXXX", file[128], pid[32];
    ASSERT(mkdtemp(dir) != NULL, "temp dir");
    snprintf(file, sizeof file, "%s/LCK..pts_8", dir);
    ASSERT(!serial_lock_file_held(dir, "/dev/pts/8"), "no file");
    const struct {
        const char *text;
        bool        held;
    } t[] = {
        {pid, true}, {"2147483646\n", false}, {"junk\n", false}, {"", false}, {"-1\n", false}};
    snprintf(pid, sizeof pid, "%10d\n", (int)getpid());
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        FILE *fp = fopen(file, "w");
        fputs(t[i].text, fp);
        fclose(fp);
        ASSERT(serial_lock_file_held(dir, "/dev/pts/8") == t[i].held, t[i].text);
    }
    unlink(file);
    rmdir(dir);
}

/* Call as the reconnect loop does, until there is a result. */
static int collect(const char *url, double *longest) {
    *longest = 0;
    for (int i = 0; i < 400; i++) {
        struct timespec t0;
        now(&t0);
        int    fd = transport_open_async(url);
        double ms = ms_since(&t0);
        if (ms > *longest) *longest = ms;
        if (fd >= 0 || errno != EINPROGRESS) return fd;
        struct pollfd p = {.fd = transport_async_fd(), .events = POLLIN};
        poll(&p, 1, 20);
    }
    return -2;
}

static void test_connect(void) {
    int                l  = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a  = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t          al = sizeof a;
    ASSERT(bind(l, (struct sockaddr *)&a, sizeof a) == 0 && listen(l, 4) == 0 &&
               getsockname(l, (struct sockaddr *)&a, &al) == 0,
           "listener");
    char url[64];
    snprintf(url, sizeof url, "tcp://127.0.0.1:%u", ntohs(a.sin_port));

    double longest;
    atomic_store(&g_lookup_ms, 300);
    int fd = collect(url, &longest);
    ASSERT(fd >= 0, "connects after a slow lookup");
    ASSERT(longest < 100, "no call waits for it");
    ASSERT(transport_async_fd() == -1, "nothing left running");
    if (fd >= 0) close(fd);
    close(accept(l, NULL, NULL));

    fd = collect("tcp://nowhere:1", &longest);
    ASSERT(fd == -1 && errno == EINVAL, "an unknown name fails");
    ASSERT(strstr(transport_last_error(), "tcp://nowhere:1") != NULL, "and the error names it");

    /* Walking away: the attempt still succeeds and must close its own socket. */
    errno = 0;
    ASSERT(transport_open_async(url) == -1 && errno == EINPROGRESS, "started");
    transport_async_drop();
    ASSERT(transport_async_fd() == -1, "dropped");
    struct pollfd p = {.fd = l, .events = POLLIN};
    ASSERT(poll(&p, 1, 3000) == 1, "it connects later");
    int s = accept(l, NULL, NULL);
    p     = (struct pollfd){.fd = s, .events = POLLIN};
    char b;
    ASSERT(poll(&p, 1, 3000) == 1 && read(s, &b, 1) == 0, "and hangs up by itself");
    close(s);
    close(l);
    atomic_store(&g_lookup_ms, 0);
}

static void test_profiles(void) {
    char dir[] = "/tmp/zt_open_XXXXXX", path[256], real[256], cmd[300];
    ASSERT(mkdtemp(dir) != NULL, "temp dir");
    setenv("XDG_CONFIG_HOME", dir, 1);
    zt_ctx *w = calloc(1, sizeof *w), *r = calloc(1, sizeof *r);
    for (int f = 0; f <= ZT_LOG_CANDUMP; f++) {
        if (f == ZT_LOG__COUNT && f != ZT_LOG_CANDUMP) continue;
        w->log.format = (zt_log_format)f;
        r->log.format = ZT_LOG_JSON;
        ASSERT(profile_save(w, "all") == 0 && profile_load(r, "all") == 0, "round trip");
        ASSERT((int)r->log.format == f, "the log format survives");
    }
    for (int f = 0; f < ZT_FRAME__COUNT; f++) {
        w->proto.mode     = (zt_frame_mode)f;
        w->proto.crc_mode = (zt_crc_mode)(f % ZT_CRC__COUNT);
        ASSERT(profile_save(w, "all") == 0 && profile_load(r, "all") == 0, "round trip");
        ASSERT(r->proto.mode == w->proto.mode && r->proto.crc_mode == w->proto.crc_mode,
               "framing and CRC survive");
    }

    /* Through a link the file behind it changes and the link stays. */
    snprintf(path, sizeof path, "%s/zyterm/link.conf", dir);
    snprintf(real, sizeof real, "%s/real.conf", dir);
    close(open(real, O_WRONLY | O_CREAT, 0600));
    ASSERT(symlink(real, path) == 0, "link");
    struct stat st;
    ASSERT(profile_save(w, "link") == 0 && lstat(path, &st) == 0 && S_ISLNK(st.st_mode),
           "a linked profile stays a link");
    ASSERT(stat(real, &st) == 0 && st.st_size > 0, "and its target is written");

    /* A profile that can't be written keeps its old content. */
    snprintf(path, sizeof path, "%s/zyterm", dir);
    if (geteuid() != 0) {
        chmod(path, 0500);
        ASSERT(profile_save(w, "all") != 0, "reports that it can't write");
        ASSERT(profile_load(r, "all") == 0, "the old one is intact");
        chmod(path, 0700);
    }
    snprintf(cmd, sizeof cmd, "ls %s/zyterm | grep -c 'conf\\.'", dir);
    FILE *fp = popen(cmd, "r");
    int   n  = -1;
    ASSERT(fp && fscanf(fp, "%d", &n) == 1 && n == 0, "no temporary files stay behind");
    if (fp) pclose(fp);
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    ASSERT(system(cmd) == 0, "clean up");
    free(w);
    free(r);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    test_lock();
    test_lock_files();
    test_connect();
    test_profiles();
    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
