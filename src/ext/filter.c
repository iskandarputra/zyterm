/**
 * @file filter.c
 * @brief External filter subprocess — pipes RX bytes through a shell command.
 *
 * User launches `--filter 'jq -c .'` or similar; we fork a child, set up
 * two pipes (our stdout → child stdin, child stdout → our read), and
 * relay:
 *      device RX  →  filter stdin
 *      filter stdout  →  render / log / http
 *
 * TX bytes bypass the filter entirely. The filter is expected to be
 * line-buffered (set `stdbuf -oL` in the shell command if needed).
 *
 * The main event loop polls filter_poll_fd(c) alongside the serial fd
 * and drains via filter_drain() into render_rx().
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/ext.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int filter_start(zt_ctx *c, const char *shell_cmd) {
    if (!c || !shell_cmd || c->ext.filter_pid > 0) return -1;
    int in_pipe[2], out_pipe[2];
    /* O_CLOEXEC so the pipe ends don't leak into any other subprocess
     * we might fork later (xmodem, multi-pane shell, ...). dup2() in
     * the child clears CLOEXEC on the new fd. */
    if (zt_pipe2(in_pipe, O_CLOEXEC) != 0) return -1;
    if (zt_pipe2(out_pipe, O_CLOEXEC) != 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        zt_child_reset_signals();
        execl("/bin/sh", "sh", "-c", shell_cmd, (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    /* Non-blocking on our read end for clean draining. */
    int fl = fcntl(out_pipe[0], F_GETFL, 0);
    fcntl(out_pipe[0], F_SETFL, fl | O_NONBLOCK);
    /* Non-blocking on our write end too, so filter_feed() drops bytes on a
     * full pipe instead of blocking the single-threaded event loop when the
     * filter can't keep up with device RX (ZT-032, INVARIANTS §3). The
     * child's stdin (in_pipe[0], dup2'd to fd 0) is a separate open file
     * description, so it stays blocking — only our end is affected. */
    int fl_in = fcntl(in_pipe[1], F_GETFL, 0);
    fcntl(in_pipe[1], F_SETFL, fl_in | O_NONBLOCK);

    c->ext.filter_stdin_fd  = in_pipe[1];
    c->ext.filter_stdout_fd = out_pipe[0];
    c->ext.filter_pid       = pid;
    /* main passes ctx's own string back in: copy before freeing the old one, and
     * don't touch shell_cmd after the free (ZT-051). */
    char *cmd = strdup(shell_cmd);
    log_notice(c, "filter started: %s (pid %d)", shell_cmd, (int)pid);
    free(c->ext.filter_cmd);
    c->ext.filter_cmd = cmd;
    return 0;
}

void filter_stop(zt_ctx *c) {
    if (!c || c->ext.filter_pid <= 0) return;
    if (c->ext.filter_stdin_fd >= 0) {
        close(c->ext.filter_stdin_fd);
        c->ext.filter_stdin_fd = -1;
    }
    kill(c->ext.filter_pid, SIGTERM);
    int status = 0;
    /* Never block the UI/serial loop on a filter that ignores SIGTERM
     * (e.g. `--filter 'trap "" TERM; cat'`) or is wedged (ZT-006). Poll
     * for exit over a short grace window, then escalate to SIGKILL —
     * after which the final reap returns promptly. */
    bool reaped = false;
    for (int i = 0; i < 20; i++) { /* ~100ms grace (20 x 5ms) */
        if (waitpid(c->ext.filter_pid, &status, WNOHANG) != 0) {
            reaped = true; /* >0 = exited, -1 = already gone */
            break;
        }
        nanosleep(&(struct timespec){0, 5 * 1000000L}, NULL);
    }
    if (!reaped) {
        kill(c->ext.filter_pid, SIGKILL);
        waitpid(c->ext.filter_pid, &status, 0);
    }
    if (c->ext.filter_stdout_fd >= 0) {
        close(c->ext.filter_stdout_fd);
        c->ext.filter_stdout_fd = -1;
    }
    c->ext.filter_pid = 0;
    if (c->ext.filter_cmd) {
        free(c->ext.filter_cmd);
        c->ext.filter_cmd = NULL;
    }
    if (zt_g_ui_active) log_notice(c, "filter stopped");
}

void filter_feed(zt_ctx *c, const unsigned char *buf, size_t n) {
    if (!c || c->ext.filter_stdin_fd < 0 || !buf || n == 0) return;
    /* Best-effort: drop bytes if the pipe is full rather than blocking the TTY. */
    const unsigned char *p    = buf;
    size_t               left = n;
    while (left > 0) {
        ssize_t w = write(c->ext.filter_stdin_fd, p, left);
        if (w < 0) {
            /* ZT-015: EINTR is a spurious interrupt — retry, don't drop the
             * rest of the chunk. Only EAGAIN (pipe full) is a real "drop and
             * move on"; anything else means the filter died. */
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            filter_stop(c);
            return;
        }
        if (w == 0) break; /* nothing written, no error — avoid a busy spin */
        p += w;
        left -= (size_t)w;
    }
}

int filter_poll_fd(const zt_ctx *c) {
    return c ? c->ext.filter_stdout_fd : -1;
}

void filter_drain(zt_ctx *c) {
    if (!c || c->ext.filter_stdout_fd < 0) return;
    unsigned char buf[4096];
    /* Bounded per tick: a filter that never stops printing (`yes`) must not keep
     * the loop from ever reaching stdin or the serial port again. */
    for (int budget = 16; budget > 0; budget--) {
        ssize_t n = read(c->ext.filter_stdout_fd, buf, sizeof buf);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
            if (n == 0) {
                filter_stop(c);
                break;
            }
            break;
        }
        render_rx(c, buf, (size_t)n);
    }
}
