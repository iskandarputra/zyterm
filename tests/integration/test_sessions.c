/**
 * @file test_sessions.c
 * @brief Background sessions with the real ./zyterm: start, detach, lose the
 *        window, attach again, take over, end (ADR-0012).
 *
 * The device and every terminal window are pseudo terminals. The session socket
 * lives in a private XDG_RUNTIME_DIR, so a developer's own sessions are safe.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#define _GNU_SOURCE 1
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include "test_pty.h"
#include "zyterm/internal/compat.h"
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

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

static char g_bin[4096], g_dir[] = "/tmp/zyterm_sess_XXXXXX", g_dev[64];

typedef struct {
    int            m, s;
    pid_t          pid, shell;
    int            said, stay; /* pipes: status from the shell, end of the window */
    struct termios before;
    char           out[1 << 18];
    size_t         n;
} window;

static long ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Collect output until @p want appears (or for the whole time when NULL). */
static bool see(window *w, const char *want, int ms) {
    for (long end = ms_now() + ms; ms_now() < end;) {
        if (want && memmem(w->out, w->n, want, strlen(want))) return true;
        struct pollfd p = {.fd = w->m, .events = POLLIN};
        if (poll(&p, 1, 20) <= 0) continue;
        if (w->n > sizeof w->out - 4096) w->n = 0;
        ssize_t r = read(w->m, w->out + w->n, 4096);
        if (r <= 0) break;
        w->n += (size_t)r;
    }
    return want && memmem(w->out, w->n, want, strlen(want));
}

static void open_window(window *w, char *const argv[]) {
    struct winsize ws = {.ws_row = 24, .ws_col = 80};
    w->n              = 0;
    if (openpty(&w->m, &w->s, NULL, NULL, &ws) != 0) exit(99);
    tcgetattr(w->s, &w->before);
    fcntl(w->m, F_SETFD, FD_CLOEXEC);
    /* A shell leads the window and outlives zyterm. macOS takes the terminal away
     * from everyone once the leader ends. */
    int say[2], stay[2];
    if (zt_pipe2(say, O_CLOEXEC) != 0 || zt_pipe2(stay, O_CLOEXEC) != 0) exit(99);
    pid_t shell = fork();
    if (shell == 0) {
        for (int fd = 3; fd < 64; fd++) /* most of all the window's other end */
            if (fd != w->s && fd != say[1] && fd != stay[0]) close(fd);
        setsid();
        ioctl(w->s, TIOCSCTTY, 0);
        pid_t pid = fork();
        if (pid == 0) {
            for (int i = 0; i < 3; i++)
                dup2(w->s, i);
            close(w->s);
            execv(g_bin, argv);
            _exit(127);
        }
        signal(SIGHUP, SIG_IGN);
        int  st;
        char c;
        (void)!write(say[1], &pid, sizeof pid);
        waitpid(pid, &st, 0);
        (void)!write(say[1], &st, sizeof st);
        close(w->s);
        (void)!read(stay[0], &c, 1);
        _exit(0);
    }
    close(say[1]);
    close(stay[0]);
    w->shell = shell;
    w->said  = say[0];
    w->stay  = stay[1];
    if (read(say[0], &w->pid, sizeof w->pid) != sizeof w->pid) exit(99);
}

/* Exit status of the viewer process, or -1 if it does not end. */
static int ended(window *w) {
    int st;
    for (long end = ms_now() + 5000; ms_now() < end;) {
        struct pollfd p = {.fd = w->said, .events = POLLIN};
        if (poll(&p, 1, 0) == 1 && read(w->said, &st, sizeof st) == sizeof st)
            return WIFEXITED(st) ? WEXITSTATUS(st) : -2;
        see(w, NULL, 20);
    }
    return -1;
}

static bool restored(window *w) {
    struct termios t;
    return tcgetattr(w->s, &t) == 0 && t.c_lflag == w->before.c_lflag &&
           t.c_iflag == w->before.c_iflag && t.c_oflag == w->before.c_oflag;
}

static void shut(window *w) {
    close(w->m);
    close(w->s);
    close(w->stay);
}

/* Output of a command that needs no terminal. */
static const char *run(const char *args) {
    static char out[2048];
    char        cmd[5000];
    snprintf(cmd, sizeof cmd, "%s %s 2>&1", g_bin, args);
    FILE  *f = popen(cmd, "r");
    size_t n = f ? fread(out, 1, sizeof out - 1, f) : 0;
    out[n]   = 0;
    if (f) pclose(f);
    return out;
}

static bool listed(const char *what) {
    for (long end = ms_now() + 3000; ms_now() < end; usleep(50000))
        if (strstr(run("--sessions"), what)) return true;
    return false;
}

int main(void) {
    static const char *at[] = {"../../../zyterm", "../../zyterm", "../zyterm", "./zyterm"};
    struct stat        st;
    for (int i = 0; i < 4 && !g_bin[0]; i++)
        if (stat(at[i], &st) == 0 && S_ISREG(st.st_mode) && !realpath(at[i], g_bin)) return 1;
    if (!g_bin[0]) {
        fprintf(stderr, "zyterm binary not found, skipping\n");
        return 0;
    }
    alarm(60);
    signal(SIGPIPE, SIG_IGN);
    int dm, ds;
    if (!mkdtemp(g_dir) || openpty(&dm, &ds, g_dev, NULL, NULL) != 0) return 1;
    struct termios raw;
    tcgetattr(ds, &raw);
    cfmakeraw(&raw);
    tcsetattr(ds, TCSANOW, &raw);
    fcntl(dm, F_SETFD, FD_CLOEXEC);
    fcntl(ds, F_SETFD, FD_CLOEXEC);
    setenv("XDG_RUNTIME_DIR", g_dir, 1);
    setenv("TERM", "xterm", 1);
    char *detach[] = {g_bin, "--detach", "t", g_dev, NULL};
    char *attach[] = {g_bin, "--attach", "t", NULL},
         *take[]   = {g_bin, "--attach", "t", "--take", NULL};
    static window a, b;

    SECTION("detach and come back");
    open_window(&a, detach);
    ASSERT(see(&a, "connected to", 5000), "the interface opens");
    (void)!write(dm, "first\r\n", 7);
    ASSERT(see(&a, "first", 3000), "device output is shown");
    (void)!write(a.m,
                 "\x01"
                 "d",
                 2);
    ASSERT(ended(&a) == 0, "Ctrl+A d ends the command");
    ASSERT(restored(&a), "the terminal is as it was");
    ASSERT(listed("detached"), "the session runs on");
    shut(&a);
    (void)!write(dm, "while away\r\n", 12);
    usleep(200000);
    open_window(&a, attach);
    ASSERT(see(&a, "while away", 5000) && see(&a, "first", 100), "the history is back");

    SECTION("a window that is slow to ask (ZT-099)");
    struct sockaddr_un sa = {.sun_family = AF_UNIX};
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s/zyterm.t.sock", g_dir);
    int  slow = socket(AF_UNIX, SOCK_STREAM, 0);
    char early;
    ASSERT(connect(slow, (struct sockaddr *)&sa, sizeof sa) == 0, "connects");
    usleep(500000);
    (void)!write(dm, "too early\r\n", 11);
    usleep(200000);
    ASSERT(recv(slow, &early, 1, MSG_DONTWAIT) < 0, "gets no device text before it asked");
    close(slow);
    char piped[5000];
    snprintf(piped, sizeof piped,
             "(printf 'typed\\r' | %s --attach t >/dev/null 2>&1 & p=$!; sleep 1; kill $p)", g_bin);
    (void)!system(piped);
    char   sent[64] = {0};
    size_t sn       = 0;
    for (long end = ms_now() + 1500; ms_now() < end && sn < sizeof sent - 1;) {
        struct pollfd p = {.fd = dm, .events = POLLIN};
        if (poll(&p, 1, 50) != 1) continue;
        ssize_t r = read(dm, sent + sn, sizeof sent - 1 - sn);
        if (r <= 0) break;
        sn += (size_t)r;
    }
    ASSERT(!strcmp(sent, "typed\r"), "piped text arrives, and nothing else");

    SECTION("the window is closed");
    shut(&a);
    ASSERT(listed("detached"), "the session survives");
    (void)ended(&a);

    SECTION("a second window");
    open_window(&a, attach);
    ASSERT(see(&a, "while away", 5000), "the first has the view");
    open_window(&b, attach);
    ASSERT(see(&b, "plain text view", 5000), "the second gets plain text");
    /* It listens for keys from here on. */
    ASSERT(see(&b, "to detach]", 5000), "and says how to leave");
    (void)!write(b.m, "\x1c", 1);
    ASSERT(ended(&b) == 0, "and leaves with Ctrl+\\");
    shut(&b);
    open_window(&b, take);
    ASSERT(see(&b, "while away", 5000), "--take gets the view");
    ASSERT(ended(&a) == 0 && restored(&a), "the other one is released");
    shut(&a);

    SECTION("the viewer is killed");
    kill(b.pid, SIGKILL);
    ASSERT(listed("detached"), "the session survives");
    ASSERT(restored(&b), "and restored the terminal");
    (void)ended(&b);
    shut(&b);

    SECTION("names");
    char args[128];
    snprintf(args, sizeof args, "--detach t --headless %s", g_dev);
    ASSERT(strstr(run(args), "already running"), "a running session is not replaced");
    ASSERT(strstr(run("--attach nope"), "no such session"), "an unknown one is reported");

    SECTION("the end");
    open_window(&a, attach);
    ASSERT(see(&a, "while away", 5000), "attached");
    (void)!write(a.m,
                 "\x01"
                 "q",
                 2);
    ASSERT(ended(&a) == 0 && restored(&a), "Ctrl+A q ends the session");
    ASSERT(listed("no sessions"), "it is gone");
    shut(&a);
    ASSERT(rmdir(g_dir) == 0, "its socket is gone");

    fprintf(stderr, "\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
