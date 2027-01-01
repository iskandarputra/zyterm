/**
 * @file viewer.c
 * @brief Background sessions: the process that owns the port, and the terminal
 *        window that looks at it (ADR-0012).
 *
 * `--detach NAME` splits zyterm in two. The background process (the session)
 * leaves the terminal's process group, so closing the window or losing SSH does
 * not end it. The foreground process (the viewer) only waits: the session draws
 * on the terminal and reads its keys directly, through file descriptors it
 * inherited, or got over the private socket with `--attach` (SCM_RIGHTS). The
 * drawing code therefore needs no second copy.
 *
 * Messages are single bytes. Viewer to session: 'W' window resized, 'D' let me
 * go. Session to viewer: 'V' you have the view, 'P' plain text only, 'R' ready,
 * 'D' detached, 'T' taken over elsewhere, 'E' session ended.
 *
 * Without a viewer, descriptors 0 to 2 point to /dev/null and drawing goes there.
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
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static void tell(int sock, char msg) {
    (void)!send(sock, &msg, 1, MSG_NOSIGNAL | MSG_DONTWAIT);
}

static void std_to_null(void) {
    int fd = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (fd < 0) return;
    for (int i = 0; i <= STDERR_FILENO; i++)
        dup2(fd, i);
    if (fd > STDERR_FILENO) close(fd);
}

/* ------------------------------ session side ------------------------------ */

void session_viewer_drop(zt_ctx *c, char why) {
    if (!c->net.has_viewer) return;
    ui_close_dialogs(c);
    if (why) { /* the viewer is there: leave its screen in order */
        fullscreen_leave(c);
        ob_flush();
    } else
        fullscreen_leave(c); /* only the state; the output is thrown away below */
    restore_terminal();
    std_to_null();
    ob_flush();
    zt_g_ui_active    = true; /* keep drawing, into /dev/null */
    zt_g_tty_stalled  = false;
    c->net.has_viewer = false;
    if (why) tell(c->net.viewer_fd, why);
    close(c->net.viewer_fd);
    c->net.viewer_fd = -1;
}

void session_viewer_open(zt_ctx *c, int sock, int in, int out) {
    session_viewer_drop(c, 'T');
    dup2(in, STDIN_FILENO);
    dup2(out, STDOUT_FILENO);
    dup2(out, STDERR_FILENO);
    close(in);
    close(out);
    c->net.viewer_fd    = sock;
    c->net.has_viewer   = true;
    c->tui.key_pend_len = 0;
    tell(sock, 'V');
    ui_open(c);
    c->tui.sb_redraw = true;
    c->tui.ui_dirty  = true;
}

void session_viewer_tick(zt_ctx *c) {
    if (!c->net.has_viewer) return;
    char    m;
    ssize_t n = recv(c->net.viewer_fd, &m, 1, MSG_DONTWAIT);
    if (n == 1 && m == 'W')
        zt_g_winch = 1;
    else if (n == 1 && m == 'D')
        session_viewer_drop(c, 'D');
    else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR) || zt_g_tty_stalled)
        /* The window is gone, or takes no output: a dead network connection must
         * not hold up the port. */
        session_viewer_drop(c, 0);
}

void session_ready(zt_ctx *c) {
    if (c->net.ready_fd <= 0) return;
    std_to_null();
    zt_g_ui_active = true;
    tell(c->net.ready_fd, 'R');
    close(c->net.ready_fd);
    c->net.ready_fd = 0;
}

int session_background(zt_ctx *c, bool headless, int *rc) {
    int sp[2];
    if (zt_socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, sp) != 0) return -1;
    viewer_term t;
    if (!headless) viewer_term_save(&t);
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        close(sp[0]);
        close(sp[1]);
        return -1;
    }
    if (pid == 0) {
        /* New session, then a second fork: not its leader, so opening a serial
         * port can never make that our controlling terminal. */
        setsid();
        pid = fork();
        if (pid != 0) _exit(pid < 0);
        close(sp[1]);
        struct sigaction sa = {.sa_handler = SIG_IGN};
        sigaction(SIGHUP, &sa, NULL);
        c->net.background = true;
        if (headless)
            c->net.ready_fd = sp[0];
        else {
            c->net.viewer_fd  = sp[0];
            c->net.has_viewer = true;
        }
        return 0;
    }
    close(sp[0]);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    if (!headless) {
        *rc = session_view(sp[1], c->net.session_name, &t);
        return 1;
    }
    /* Its error messages still reach this terminal; then it either reports that
     * it runs, or is gone. */
    char m = 0;
    while (recv(sp[1], &m, 1, 0) < 0 && errno == EINTR && !zt_g_quit) {}
    close(sp[1]);
    *rc = m == 'R' ? 0 : 1;
    if (m == 'R')
        fprintf(stderr, "zyterm: session %s is running. Open it with: zyterm --attach %s\n",
                c->net.session_name, c->net.session_name);
    return 1;
}

/* ------------------------------ viewer side ------------------------------- */

void viewer_term_save(viewer_term *t) {
    t->have = tcgetattr(STDIN_FILENO, &t->attr) == 0;
    t->fl   = fcntl(STDIN_FILENO, F_GETFL, 0);
}

static void viewer_term_restore(const viewer_term *t) {
    if (t->have) tcsetattr(STDIN_FILENO, TCSANOW, &t->attr);
    if (t->fl >= 0) fcntl(STDIN_FILENO, F_SETFL, t->fl);
}

int session_view(int sock, const char *name, const viewer_term *t) {
    char          m     = 0;
    bool          asked = false;
    struct pollfd p     = {.fd = sock, .events = POLLIN};
    for (;;) {
        /* The handlers only set flags; the timeout covers a signal that lands
         * just before poll(). */
        if (zt_g_winch) {
            zt_g_winch = 0;
            tell(sock, 'W');
        }
        if (zt_g_quit && !asked) {
            asked = true; /* killed, or the window closed: the session stays */
            tell(sock, 'D');
        }
        int r = zt_poll(&p, 1, asked ? 1000 : 500);
        if (r == 0 && asked) break;
        if (r <= 0) continue;
        ssize_t n = recv(sock, &m, 1, 0);
        if (n == 1 && (m == 'V' || m == 'R')) {
            m = 0;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) m = 0;
        break;
    }
    close(sock);
    if (m == 0) /* it had no chance to tidy up */
        (void)zt_write_cstr(STDOUT_FILENO, ZT_SCREEN_RESET "\033[?1049l\033[?12h\033[0 q");
    viewer_term_restore(t);
    if (m == 'D' || (m == 0 && asked))
        fprintf(stderr, "\r\n[detached. Back with: zyterm --attach %s]\n", name);
    else if (m == 'T')
        fprintf(stderr, "\r\n[session %s was opened in another window]\n", name);
    else if (m == 'E')
        fprintf(stderr, "\r\n[session %s ended]\n", name);
    else if (session_running(name)) { /* see session_viewer_tick() */
        fprintf(stderr,
                "\r\nzyterm: this window took no output for 2 s and was let go. "
                "The session goes on: zyterm --attach %s\n",
                name);
        return 1;
    } else {
        fprintf(stderr, "\r\nzyterm: session %s ended unexpectedly\n", name);
        return 1;
    }
    return 0;
}
