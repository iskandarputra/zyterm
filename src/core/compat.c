/**
 * @file compat.c
 * @brief Calls that differ between Linux and macOS (ADR-0014).
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zyterm/internal/compat.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif

#if !defined(__linux__)
/* Two steps instead of one: a fork() in another thread in between could leak the
 * descriptor to a child. No thread of zyterm forks. */
static int set_flags(int fd, bool cloexec, bool nonblock) {
    if (cloexec && fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) return -1;
    if (nonblock && fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) != 0) return -1;
    return 0;
}

static int close_keep_errno(int fd) {
    int e = errno;
    close(fd);
    errno = e;
    return -1;
}
#endif

int zt_socket(int domain, int type, int protocol) {
#if defined(__linux__)
    return socket(domain, type, protocol);
#else
    int fd = socket(domain, type & ~(SOCK_CLOEXEC | SOCK_NONBLOCK), protocol);
    if (fd >= 0 && set_flags(fd, type & SOCK_CLOEXEC, type & SOCK_NONBLOCK) != 0)
        return close_keep_errno(fd);
    return fd;
#endif
}

int zt_socketpair(int domain, int type, int sv[2]) {
#if defined(__linux__)
    return socketpair(domain, type, 0, sv);
#else
    if (socketpair(domain, type & ~(SOCK_CLOEXEC | SOCK_NONBLOCK), 0, sv) != 0) return -1;
    for (int i = 0; i < 2; i++)
        if (set_flags(sv[i], type & SOCK_CLOEXEC, type & SOCK_NONBLOCK) != 0) {
            close_keep_errno(sv[0]);
            return close_keep_errno(sv[1]);
        }
    return 0;
#endif
}

int zt_accept(int fd) {
#if defined(__linux__)
    return accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
#else
    int cfd = accept(fd, NULL, NULL);
    if (cfd >= 0 && set_flags(cfd, true, true) != 0) return close_keep_errno(cfd);
    return cfd;
#endif
}

int zt_pipe2(int fds[2], int flags) {
#if defined(__linux__)
    return pipe2(fds, flags);
#else
    if (pipe(fds) != 0) return -1;
    for (int i = 0; i < 2; i++)
        if (set_flags(fds[i], flags & O_CLOEXEC, flags & O_NONBLOCK) != 0) {
            close_keep_errno(fds[0]);
            return close_keep_errno(fds[1]);
        }
    return 0;
#endif
}

bool zt_peer_is_self(int fd) {
#if defined(__linux__)
    struct ucred cr;
    socklen_t    len = sizeof cr;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) == 0 && cr.uid == geteuid();
#else
    uid_t uid;
    gid_t gid;
    return getpeereid(fd, &uid, &gid) == 0 && uid == geteuid();
#endif
}

int zt_rename_noreplace(const char *from, const char *to) {
#if defined(__linux__)
    int rc = renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE);
#elif defined(__APPLE__)
    int rc = renamex_np(from, to, RENAME_EXCL);
#else
    int rc = -1;
    errno  = ENOSYS;
#endif
    if (rc == 0 || (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP)) return rc;
    /* This filesystem can't do it in one step. */
    if (access(to, F_OK) == 0) {
        errno = EEXIST;
        return -1;
    }
    return rename(from, to);
}

size_t zt_malloc_size(void *p) {
#if defined(__APPLE__)
    return malloc_size(p);
#else
    return malloc_usable_size(p);
#endif
}

int zt_poll_select(struct pollfd *p, nfds_t n, int ms) {
    fd_set r, w;
    int    top = -1;
    FD_ZERO(&r);
    FD_ZERO(&w);
    for (nfds_t i = 0; i < n; i++) {
        p[i].revents = 0;
        if (p[i].fd < 0) continue;
        if (p[i].fd >= FD_SETSIZE) {
            errno = EINVAL;
            return -1;
        }
        if (p[i].events & POLLIN) FD_SET(p[i].fd, &r);
        if (p[i].events & POLLOUT) FD_SET(p[i].fd, &w);
        if (p[i].fd > top) top = p[i].fd;
    }
    struct timeval tv = {.tv_sec = ms / 1000, .tv_usec = ms % 1000 * 1000};
    if (select(top + 1, &r, &w, NULL, ms < 0 ? NULL : &tv) < 0) return -1;
    int hits = 0;
    for (nfds_t i = 0; i < n; i++) {
        if (p[i].fd < 0) continue;
        if (FD_ISSET(p[i].fd, &w)) p[i].revents |= POLLOUT;
        if (FD_ISSET(p[i].fd, &r)) {
            /* Readable with nothing to read is how select() says "gone". A
             * listening socket looks the same, but is never a device. */
            int         left = 0;
            struct stat st; /* isatty() fails once the device is gone */
            p[i].revents |= POLLIN;
            if (fstat(p[i].fd, &st) == 0 && S_ISCHR(st.st_mode)
                    ? ioctl(p[i].fd, FIONREAD, &left) != 0 || left == 0
                    : fcntl(p[i].fd, F_GETFD) < 0)
                p[i].revents |= POLLHUP;
        }
        if (p[i].revents) hits++;
    }
    return hits;
}

#if defined(__APPLE__)
/* The manual says poll() does not support devices. Where that is so it reports
 * POLLNVAL at once, for a descriptor that is fine. */
int zt_poll(struct pollfd *p, nfds_t n, int ms) {
    int rc = poll(p, n, ms);
    if (rc <= 0) return rc;
    for (nfds_t i = 0; i < n; i++)
        if (p[i].fd >= 0 && (p[i].revents & POLLNVAL) && fcntl(p[i].fd, F_GETFD) >= 0)
            return zt_poll_select(p, n, ms);
    return rc;
}
#endif
