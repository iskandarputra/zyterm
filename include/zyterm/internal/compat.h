/**
 * @file    compat.h
 * @brief   Calls that differ between Linux and macOS (ADR-0014).
 *
 * Everything else uses these names and has no `#if` of its own. Exceptions are
 * features of one system only: RS-485 and line counters in serial/, inotify in
 * ext/profile_watch.c, and the speed ioctls in serial/serial.c.
 *
 * Module: @c core/.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_COMPAT_H_
#define ZYTERM_INTERNAL_COMPAT_H_

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/socket.h>

/* Same meaning as on Linux, for the functions below. */
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0x10000000
#endif
#ifndef SOCK_NONBLOCK
#define SOCK_NONBLOCK 0x20000000
#endif
/* SIGPIPE is ignored anyway (INVARIANTS §2); recv_fds() sets close-on-exec. */
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#ifndef MSG_CMSG_CLOEXEC
#define MSG_CMSG_CLOEXEC 0
#endif

/** socket(2) and socketpair(2); @p type may contain the SOCK_* flags above. */
int zt_socket(int domain, int type, int protocol);
int zt_socketpair(int domain, int type, int sv[2]);
/** Accept a connection, non-blocking and close-on-exec. */
int zt_accept(int fd);
/** pipe2(2); @p flags are O_CLOEXEC and O_NONBLOCK. */
int zt_pipe2(int fds[2], int flags);
/** Does the process at the other end of this UNIX socket run as our user? */
bool zt_peer_is_self(int fd);
/** rename(2) that fails with EEXIST instead of replacing @p to. */
int zt_rename_noreplace(const char *from, const char *to);
/** How much of an allocation can be used. */
size_t zt_malloc_size(void *p);

/** poll(2) by way of select(2), for systems where poll() refuses devices. */
int zt_poll_select(struct pollfd *p, nfds_t n, int ms);
#if defined(__APPLE__)
int zt_poll(struct pollfd *p, nfds_t n, int ms);
#else
static inline int zt_poll(struct pollfd *p, nfds_t n, int ms) {
    return poll(p, n, ms);
}
#endif

#endif /* ZYTERM_INTERNAL_COMPAT_H_ */
