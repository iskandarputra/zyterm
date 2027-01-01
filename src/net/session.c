/**
 * @file session.c
 * @brief The named private socket of a session, and its clients.
 *
 * `zyterm --detach NAME` listens on a per-user UNIX socket. `--attach NAME`
 * connects: it hands over its terminal and gets the whole interface (viewer.c),
 * or, when another window has that or there is no terminal, a plain byte pipe
 * that shows device output and sends what is typed.
 *
 * When embedded, zyterm does not go to the background, and every client gets the
 * plain pipe.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/net.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

/* ZT-012 (INVARIANTS §7): prefer $XDG_RUNTIME_DIR — a per-user 0700 directory
 * the kernel guarantees only we can traverse — over a world-traversable
 * /tmp. The /tmp fallback (rare; only when the var is unset) is still guarded
 * by the 0600 socket perms and the peer-cred check below. Both --detach and
 * --attach resolve the path the same way, so they stay in agreement. */
static int session_path(const char *name, char *out, size_t cap) {
    if (!*name || strchr(name, '/')) { /* it becomes a file name */
        errno = EINVAL;
        return -1;
    }
    const char *rt = getenv("XDG_RUNTIME_DIR");
    int         n  = (rt && *rt) ? snprintf(out, cap, "%s/zyterm.%s.sock", rt, name)
                                 : snprintf(out, cap, "/tmp/zyterm.%s.sock", name);
    if (n < 0 || (size_t)n >= cap) { /* truncated: would name another session */
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

static int session_connect(const char *path) {
    int fd = zt_socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0) return fd;
    int e = errno;
    close(fd);
    errno = e;
    return -1;
}

bool session_running(const char *name) {
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    int  fd = session_path(name, path, sizeof path) == 0 ? session_connect(path) : -1;
    if (fd < 0) return false;
    close(fd);
    return true;
}

int session_detach(zt_ctx *c, const char *name) {
    if (!c || !name || c->net.session_fd >= 0) return -1;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (session_path(name, path, sizeof path) != 0) return -1;
    /* Only a dead socket may be replaced, never a session that runs. */
    if (session_running(name)) {
        errno = EADDRINUSE;
        return -1;
    }
    if (zt_unix_path_prepare(path) != 0) return -1;
    int fd = zt_socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr = {0};
    addr.sun_family         = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    /* ZT-012: create the socket node 0600 regardless of the inherited umask. */
    mode_t old_umask = umask(0177);
    int    brc       = bind(fd, (struct sockaddr *)&addr, sizeof addr);
    umask(old_umask);
    if (brc != 0) {
        close(fd);
        return -1;
    }
    if (listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    c->net.session_fd = fd;
    if (!c->net.background) log_notice(c, "shared — open with: zyterm --attach %s", name);
    /* name may be c->net.session_name itself: copy before freeing (ZT-051). */
    char *copy = strdup(name);
    free(c->net.session_name);
    c->net.session_name = copy;
    return 0;
}

#define ATT_MAX 8
static int             att_fds[ATT_MAX] = {-1, -1, -1, -1, -1, -1, -1, -1};
static bool            att_new[ATT_MAX]; /* said nothing yet: may ask for the full view */
static struct timespec att_since[ATT_MAX];

void                   session_embed_reset(void) {
    /* Close any attached-client fds left dangling from a previous
     * embedded invocation. The detach listening socket itself lives on
     * the zt_ctx (c->net.session_fd) so it gets closed in zyterm_main's
     * cleanup; here we only scrub the static accepted-client table. */
    for (int i = 0; i < ATT_MAX; i++) {
        if (att_fds[i] >= 0) close(att_fds[i]);
        att_fds[i] = -1;
    }
}

/* Self-register the reset above so core's zt_embed_reset() runs it without
 * naming this net-layer symbol (INVARIANTS §8). */
__attribute__((constructor)) static void session_register_embed_reset(void) {
    zt_register_embed_reset(session_embed_reset);
}

/* First message of a client that wants more than the plain byte stream: HELLO, a
 * kind ('V' the full view, with its terminal attached; 'I' a line about us; 'T' only
 * the text, which may be followed by what to send at once), and
 * 1 to take the view from another window. */
#define HELLO     "ZTS1"
#define HELLO_LEN 6

static ssize_t recv_fds(int sock, unsigned char *buf, size_t cap, int fds[2]) {
    union {
        char           b[CMSG_SPACE(2 * sizeof(int))];
        struct cmsghdr align;
    } u;
    struct iovec  io = {.iov_base = buf, .iov_len = cap};
    struct msghdr m  = {
         .msg_iov = &io, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b};
    ssize_t         n = recvmsg(sock, &m, MSG_CMSG_CLOEXEC);
    struct cmsghdr *h = n >= 0 ? CMSG_FIRSTHDR(&m) : NULL;
    if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) {
        size_t k = (h->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        memcpy(fds, CMSG_DATA(h), (k < 2 ? k : 2) * sizeof(int));
        for (int i = 0; i < 2; i++) /* where MSG_CMSG_CLOEXEC is missing */
            if (fds[i] >= 0) fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    return n;
}

/* Returns true when the socket is no longer a plain client. */
static bool hello(zt_ctx *c, int sock, const unsigned char *msg, int fds[2]) {
    if (msg[4] == 'I') {
        char line[512];
        int  n = snprintf(line, sizeof line, "%-8ld %-10s %-9s %s", (long)getpid(),
                         c->tui.disconnected ? "waiting" : "connected",
                         !c->net.background  ? "shared"
                          : c->net.has_viewer ? "open"
                                              : "detached",
                         c->serial.device ? c->serial.device : "");
        if (n > (int)sizeof line) n = (int)sizeof line;
        (void)!send(sock, line, (size_t)n, MSG_NOSIGNAL | MSG_DONTWAIT);
        close(sock);
        return true;
    }
    bool ok = msg[4] == 'V' && c->net.background && fds[0] >= 0 && fds[1] >= 0 &&
              isatty(fds[0]) && isatty(fds[1]) && (!c->net.has_viewer || msg[5]);
    if (ok) {
        session_viewer_open(c, sock, fds[0], fds[1]);
        return true;
    }
    for (int k = 0; k < 2; k++)
        if (fds[k] >= 0) close(fds[k]);
    (void)!send(sock, "P", 1, MSG_NOSIGNAL | MSG_DONTWAIT);
    return false;
}

void session_tick(zt_ctx *c) {
    if (!c) return;
    session_viewer_tick(c);
    if (c->net.session_fd < 0) return;
    while (1) {
        int cfd = zt_accept(c->net.session_fd);
        if (cfd < 0) {
            if (errno == EAGAIN) break;
            if (errno == EINTR) continue;
            break;
        }
        if (!zt_peer_is_self(cfd)) { /* ZT-012: only our own uid may inject */
            close(cfd);
            continue;
        }
        for (int i = 0; i < ATT_MAX; i++) {
            if (att_fds[i] < 0) {
                att_fds[i] = cfd;
                att_new[i] = true;
                now(&att_since[i]);
                cfd = -1;
                break;
            }
        }
        if (cfd >= 0) close(cfd);
    }
    /* Read from each attached client and inject into serial. */
    for (int i = 0; i < ATT_MAX; i++) {
        if (att_fds[i] < 0) continue;
        unsigned char buf[1024];
        int           fds[2] = {-1, -1};
        ssize_t       n      = recv_fds(att_fds[i], buf, sizeof buf, fds);
        bool          first  = n > 0 && att_new[i];
        if (n > 0) att_new[i] = false;
        size_t at = 0;
        if (first && n >= HELLO_LEN && !memcmp(buf, HELLO "T", 5))
            at = HELLO_LEN;
        else if (first && n == HELLO_LEN && !memcmp(buf, HELLO, 4)) {
            if (hello(c, att_fds[i], buf, fds)) att_fds[i] = -1;
            continue;
        }
        for (int k = 0; k < 2; k++)
            if (fds[k] >= 0) close(fds[k]);
        if (n > 0) {
            /* No device right now: drop the keystrokes, keep the client. */
            if (c->serial.fd >= 0 && (size_t)n > at)
                c->core.tx_direct(c, buf + at, (size_t)n - at);
        } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
            close(att_fds[i]);
            att_fds[i] = -1;
        }
    }
}

/* Ours say at once what they want, but on a busy computer "at once" can take a while:
 * device text sent before that was taken for the answer (ZT-099). Only a foreign
 * client, such as socat, says nothing and waits for this to pass. */
static bool att_hold(int i) {
    if (!att_new[i]) return false;
    struct timespec t;
    now(&t);
    if (ts_diff_sec(&t, &att_since[i]) < 2.0) return true;
    att_new[i] = false;
    return false;
}

void session_broadcast(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (!c || c->net.session_fd < 0 || !buf || n == 0) return;
    for (int i = 0; i < ATT_MAX; i++) {
        size_t off = 0;
        /* Not while it may still ask for the full view: it waits for one byte. */
        while (att_fds[i] >= 0 && !att_hold(i) && off < n) {
            ssize_t w = write(att_fds[i], buf + off, n - off);
            if (w > 0)
                off += (size_t)w;
            else if (w < 0 && errno == EINTR)
                continue;
            else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break; /* client not keeping up: it loses bytes, we don't stall */
            else {
                close(att_fds[i]);
                att_fds[i] = -1;
            }
        }
    }
}

size_t session_poll_fds(const zt_ctx *c, struct pollfd *p, size_t cap) {
    if (!c || c->net.session_fd < 0 || cap == 0) return 0;
    size_t n = 0;
    p[n++]   = (struct pollfd){.fd = c->net.session_fd, .events = POLLIN};
    if (c->net.has_viewer && n < cap)
        p[n++] = (struct pollfd){.fd = c->net.viewer_fd, .events = POLLIN};
    for (int i = 0; i < ATT_MAX && n < cap; i++)
        if (att_fds[i] >= 0) p[n++] = (struct pollfd){.fd = att_fds[i], .events = POLLIN};
    return n;
}

void session_stop(zt_ctx *c) {
    if (!c) return;
    session_viewer_drop(c, 'E');
    session_embed_reset();
    if (c->net.session_fd < 0) return;
    close(c->net.session_fd);
    c->net.session_fd = -1;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (c->net.session_name && session_path(c->net.session_name, path, sizeof path) == 0)
        unlink(path);
}

/* Ask for the full view and hand over our terminal. Returns the answer. */
static char ask_view(int fd, bool take) {
    unsigned char msg[HELLO_LEN] = {'Z', 'T', 'S', '1', 'V', take};
    int           fds[2]         = {STDIN_FILENO, STDOUT_FILENO};
    union {
        char           b[CMSG_SPACE(sizeof fds)];
        struct cmsghdr align;
    } u              = {{0}};
    struct iovec  io = {.iov_base = msg, .iov_len = sizeof msg};
    struct msghdr m  = {
         .msg_iov = &io, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b};
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level     = SOL_SOCKET;
    h->cmsg_type      = SCM_RIGHTS;
    h->cmsg_len       = CMSG_LEN(sizeof fds);
    memcpy(CMSG_DATA(h), fds, sizeof fds);
    char a = 0;
    if (sendmsg(fd, &m, MSG_NOSIGNAL) != (ssize_t)sizeof msg) return 0;
    /* The session can be busy for some seconds, e.g. finding the baud rate. */
    struct pollfd p = {.fd = fd, .events = POLLIN};
    while (!zt_g_quit) {
        int r = zt_poll(&p, 1, 15000);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0 || recv(fd, &a, 1, 0) != 1) return 0;
        break;
    }
    return a;
}

int session_list(void) {
    char pat[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (session_path("*", pat, sizeof pat) != 0) return 1;
    glob_t g;
    int    shown = 0;
    if (glob(pat, 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            int fd = session_connect(g.gl_pathv[i]);
            if (fd < 0) continue; /* left by a session that crashed */
            char          line[512];
            ssize_t       n = -1;
            struct pollfd p = {.fd = fd, .events = POLLIN};
            if (zt_peer_is_self(fd) &&
                send(fd, HELLO "I", HELLO_LEN, MSG_NOSIGNAL) == HELLO_LEN &&
                zt_poll(&p, 1, 2000) == 1)
                n = recv(fd, line, sizeof line, 0);
            close(fd);
            const char *base = strrchr(g.gl_pathv[i], '/') + sizeof "/zyterm";
            int         len  = (int)strlen(base) - (int)strlen(".sock");
            if (!shown++)
                printf("%-16s %-8s %-10s %-9s %s\n", "NAME", "PID", "DEVICE", "WINDOW", "PORT");
            printf("%-16.*s %.*s\n", len, base, n > 0 ? (int)n : 15,
                   n > 0 ? line : "does not answer");
        }
        globfree(&g);
    }
    if (!shown) printf("no sessions. Start one with: zyterm --detach NAME <device>\n");
    return 0;
}

int session_attach(const char *name, bool take) {
    if (!name) return -1;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    int  fd = session_path(name, path, sizeof path) == 0 ? session_connect(path) : -1;
    if (fd < 0) {
        bool none = errno == ENOENT || errno == ECONNREFUSED;
        fprintf(stderr, "zyterm: attach %s: %s\n", name,
                none ? "no such session" : strerror(errno));
        return -1;
    }
    /* Our terminal goes only to ourselves. */
    if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && zt_peer_is_self(fd)) {
        viewer_term t;
        viewer_term_save(&t);
        install_signals();
        char a = ask_view(fd, take);
        if (a == 'V') return session_view(fd, name, &t);
        if (a != 'P') {
            fprintf(stderr, "zyterm: attach %s: no answer\n", name);
            close(fd);
            return -1;
        }
        fprintf(
            stderr,
            "[plain text view: another window has the full one. Move it here with --take]\n");
    } else
        (void)!send(fd, HELLO "T", HELLO_LEN, MSG_NOSIGNAL);
    /* stdin may be a pipe (`echo reset | zyterm --attach x`): only touch the
     * terminal settings when there is a terminal. */
    struct termios old_t;
    bool           have_tty = tcgetattr(STDIN_FILENO, &old_t) == 0;
    if (have_tty) {
        struct termios raw_t = old_t;
        cfmakeraw(&raw_t);
        tcsetattr(STDIN_FILENO, TCSANOW, &raw_t);
    }
    fprintf(stderr, "[attached to %s — Ctrl-\\ to detach]\r\n", name);

    /* All fds stay blocking: poll() says when a read won't block, and a blocking
     * write is what we want in a plain relay. Setting O_NONBLOCK on stdin also
     * set it on stdout (same open file on a tty), which dropped output, and on
     * the socket it dropped the tail of large pastes. */
    struct pollfd p[2] = {{.fd = fd, .events = POLLIN}, {.fd = STDIN_FILENO, .events = POLLIN}};
    bool          detached = false;
    unsigned char buf[4096];
    while (!detached) {
        if (zt_poll(p, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (p[0].revents) {
            ssize_t n = read(fd, buf, sizeof buf);
            if (n == 0 || (n < 0 && errno != EINTR)) break; /* session ended */
            if (n > 0 && zt_write_all(STDOUT_FILENO, buf, (size_t)n) != 0) break;
        }
        if (p[1].revents) {
            ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
            if (n == 0 || (n < 0 && errno != EINTR)) {
                /* End of piped input: keep showing output until the session or
                 * the user ends it, but tell the terminal case to leave. */
                if (have_tty) break;
                p[1].fd = -1;
                continue;
            }
            unsigned char *esc = n > 0 ? memchr(buf, 0x1C, (size_t)n) : NULL; /* Ctrl-\ */
            if (esc) {
                n        = esc - buf;
                detached = true;
            }
            if (n > 0 && zt_write_all(fd, buf, (size_t)n) != 0) break;
        }
    }
    if (detached) fprintf(stderr, "\r\n[detached]\r\n");
    if (have_tty) tcsetattr(STDIN_FILENO, TCSANOW, &old_t);
    close(fd);
    return 0;
}
