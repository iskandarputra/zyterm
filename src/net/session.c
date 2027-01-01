/**
 * @file session.c
 * @brief Detach/attach over a named UNIX socket.
 *
 * `zyterm --detach NAME` shares the running session: it accepts clients on
 * a per-user UNIX socket, relays RX to each attached client and forwards
 * client-sent bytes to the device. It does not go to the background; the
 * session ends when this process does, for example when its terminal closes.
 *
 * `zyterm --attach NAME` connects to that socket, forwards stdin raw
 * bytes, and prints RX bytes raw. Multiple attached clients see the
 * same multiplexed RX stream.
 *
 * The sharing process owns all rendering and line editing; the
 * attach path is a transparent byte pipe.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/net.h"

#include <errno.h>
#include <fcntl.h>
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
    const char *rt = getenv("XDG_RUNTIME_DIR");
    int         n  = (rt && *rt) ? snprintf(out, cap, "%s/zyterm.%s.sock", rt, name)
                                 : snprintf(out, cap, "/tmp/zyterm.%s.sock", name);
    if (n < 0 || (size_t)n >= cap) { /* truncated: would name another session */
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

/* Reject any attaching client whose uid isn't ours. */
static bool session_peer_is_self(int fd) {
    struct ucred cr;
    socklen_t    len = sizeof cr;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) != 0) return false;
    return cr.uid == geteuid();
}

int session_detach(zt_ctx *c, const char *name) {
    if (!c || !name || c->net.session_fd >= 0) return -1;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (session_path(name, path, sizeof path) != 0) return -1;
    if (zt_unix_path_prepare(path) != 0) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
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
    log_notice(c, "detached — attach with: zyterm --attach %s", name);
    /* name may be c->net.session_name itself: copy before freeing (ZT-051). */
    char *copy = strdup(name);
    free(c->net.session_name);
    c->net.session_name = copy;
    return 0;
}

#define ATT_MAX 8
static int att_fds[ATT_MAX] = {-1, -1, -1, -1, -1, -1, -1, -1};

void       session_embed_reset(void) {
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

void session_tick(zt_ctx *c) {
    if (!c || c->net.session_fd < 0) return;
    while (1) {
        int cfd = accept4(c->net.session_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (cfd < 0) {
            if (errno == EAGAIN) break;
            if (errno == EINTR) continue;
            break;
        }
        if (!session_peer_is_self(cfd)) { /* ZT-012: only our own uid may inject */
            close(cfd);
            continue;
        }
        for (int i = 0; i < ATT_MAX; i++) {
            if (att_fds[i] < 0) {
                att_fds[i] = cfd;
                cfd        = -1;
                break;
            }
        }
        if (cfd >= 0) close(cfd);
    }
    /* Read from each attached client and inject into serial. */
    for (int i = 0; i < ATT_MAX; i++) {
        if (att_fds[i] < 0) continue;
        unsigned char buf[1024];
        ssize_t       n = read(att_fds[i], buf, sizeof buf);
        if (n > 0) {
            /* No device right now: drop the keystrokes, keep the client. */
            if (c->serial.fd >= 0) c->core.tx_direct(c, buf, (size_t)n);
        } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
            close(att_fds[i]);
            att_fds[i] = -1;
        }
    }
}

void session_broadcast(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (!c || c->net.session_fd < 0 || !buf || n == 0) return;
    for (int i = 0; i < ATT_MAX; i++) {
        size_t off = 0;
        while (att_fds[i] >= 0 && off < n) {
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
    for (int i = 0; i < ATT_MAX && n < cap; i++)
        if (att_fds[i] >= 0) p[n++] = (struct pollfd){.fd = att_fds[i], .events = POLLIN};
    return n;
}

void session_stop(zt_ctx *c) {
    if (!c) return;
    session_embed_reset();
    if (c->net.session_fd < 0) return;
    close(c->net.session_fd);
    c->net.session_fd = -1;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (c->net.session_name && session_path(c->net.session_name, path, sizeof path) == 0)
        unlink(path);
}

int session_attach(const char *name) {
    if (!name) return -1;
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (session_path(name, path, sizeof path) != 0) {
        fprintf(stderr, "zyterm: attach %s: %s\n", name, strerror(errno));
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr = {0};
    addr.sun_family         = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        fprintf(stderr, "zyterm: attach %s: %s\n", name, strerror(errno));
        close(fd);
        return -1;
    }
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
        if (poll(p, 2, -1) < 0) {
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
