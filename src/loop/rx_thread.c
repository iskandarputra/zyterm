/**
 * @file    rx_thread.c
 * @brief   Optional single-producer/single-consumer reader thread.
 *
 * When enabled via @c --threaded, a dedicated kernel thread drains the
 * serial device into a lock-free SPSC ring buffer. The main thread reads
 * from that ring and runs the render/log pipeline.
 *
 * This decouples UART interrupt latency from render latency, reducing
 * jitter dramatically during high-baud transmissions. At low baud rates
 * it is strictly a pessimization (extra syscall per byte), so it's opt-in.
 *
 * Concurrency model:
 *   - The ring is a power-of-two SPSC buffer with release/acquire atomics.
 *   - The worker owns a private @c dup(2) of the serial fd, so the main
 *     thread may close/reopen @c c->serial.fd (autobaud, reconnect) and
 *     even let the OS recycle the fd number without racing the worker's
 *     in-flight @c read(). To pick up a new fd, call @c rx_thread_stop()
 *     then @c rx_thread_start() — the @c rx_thread_suspend/resume helpers
 *     wrap exactly that and preserve the user-intent flag in
 *     @c spsc_enabled (owned by the CLI parser).
 *   - The worker sleeps in poll() on {its dup, a stop eventfd}, so it costs
 *     nothing while the line is idle and reacts at once to data or shutdown.
 *   - Shutdown: main flips the running flag (release), clears the worker's dup
 *     (local_fd = -1) and signals the eventfd; it then joins and closes the dup
 *     (closing before the join would race the worker's in-flight read()).
 *   - Wake-ups are coalesced through @c wake_pending: the worker writes the
 *     pipe only on a 0→1 transition, and main clears the flag before its final
 *     look at @c head, so a chunk is never left in the ring without a wake.
 *   - When the link dies the worker sets @c link_down, wakes main and exits;
 *     main drives reconnect (INVARIANTS §4).
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/loop.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__)
#include <pthread.h>
#define ZT_HAVE_PTHREAD 1
#endif

typedef struct {
#if ZT_HAVE_PTHREAD
    pthread_t thread;
#endif
    atomic_size_t  head; /**< producer */
    atomic_size_t  tail; /**< consumer */
    unsigned char *buf;
    size_t         cap;
    _Atomic int    running;      /**< release on stop, acquire in loop */
    _Atomic int    local_fd;     /**< private dup of serial fd; owned here */
    _Atomic int    wake_pending; /**< a wake byte is in the pipe, unconsumed */
    _Atomic int    link_down;    /**< worker saw EOF / a hard error and exited */
    int            stop_fd[2];   /**< pipe: interrupts the worker's poll() */
} spsc_ring_t;

/* Active ctx for rx_thread_embed_reset() — set on a successful start,
 * cleared on stop. Lets the embedded fatal-exit paths (which have no
 * handle to zyterm_main's stack-local zt_ctx) stop the worker. Main-thread
 * access only. See rx_thread_embed_reset(). ZT-033. */
static zt_ctx *g_rx_embed_ctx = NULL;

#if ZT_HAVE_PTHREAD
static void wake_main(zt_ctx *c, spsc_ring_t *r) {
    if (atomic_exchange_explicit(&r->wake_pending, 1, memory_order_acq_rel)) return;
    unsigned char w = 1;
    ssize_t       n __attribute__((unused));
    n = write(c->serial.spsc_wake_pipe[1], &w, 1); /* never fills: at most two in flight */
}

static void ring_put(zt_ctx *c, spsc_ring_t *r, const unsigned char *src, size_t n) {
    size_t head    = atomic_load_explicit(&r->head, memory_order_relaxed);
    size_t tail    = atomic_load_explicit(&r->tail, memory_order_acquire);
    size_t free_sp = r->cap - (head - tail);
    size_t wr      = n < free_sp ? n : free_sp;
    if (wr < n) /* ring full: account the dropped tail (INVARIANTS §4) */
        atomic_fetch_add_explicit(&c->serial.spsc_dropped, (unsigned long long)(n - wr),
                                  memory_order_relaxed);
    /* Copy in up to two contiguous spans across the wrap (mirrors the
     * consumer in rx_thread_drain). */
    size_t off   = head & (r->cap - 1);
    size_t first = (r->cap - off < wr) ? (r->cap - off) : wr;
    memcpy(r->buf + off, src, first);
    if (wr > first) memcpy(r->buf, src + first, wr - first);
    atomic_store_explicit(&r->head, head + wr, memory_order_release);
    wake_main(c, r);
}

/* Read until the fd has nothing more to give. Returns false when the link is
 * gone. A VMIN=0 tty reads 0 when merely idle, so 0 means end-of-stream only on
 * a socket or together with a hangup. */
static bool drain_fd(zt_ctx *c, spsc_ring_t *r, int fd, bool hup) {
    unsigned char tmp[ZT_READ_CHUNK];
    while (atomic_load_explicit(&r->running, memory_order_acquire)) {
        ssize_t n = read(fd, tmp, sizeof tmp);
        if (n > 0) {
            ring_put(c, r, tmp, (size_t)n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return !hup;
        if (n == 0 && !hup && !c->serial.is_socket) return true;
        return false;
    }
    return true;
}

static void *rx_thread_main(void *arg) {
    zt_ctx      *c = (zt_ctx *)arg;
    spsc_ring_t *r = (spsc_ring_t *)c->serial.spsc_impl;
    while (atomic_load_explicit(&r->running, memory_order_acquire)) {
        /* poll() ignores a negative fd, so "no device yet" just waits for stop. */
        struct pollfd p[2] = {
            {.fd = atomic_load_explicit(&r->local_fd, memory_order_acquire), .events = POLLIN},
            {.fd = r->stop_fd[0], .events = POLLIN},
        };
        if (zt_poll(p, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (p[1].revents) break;
        if (!p[0].revents) continue;
        if (!drain_fd(c, r, p[0].fd, (p[0].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0)) {
            /* Device gone. Polling a dead fd returns at once, so exit rather than
             * spin; main sees link_down after draining what was read. */
            atomic_store_explicit(&r->link_down, 1, memory_order_release);
            wake_main(c, r);
            break;
        }
    }
    return NULL;
}
#endif

int rx_thread_start(zt_ctx *c) {
#if ZT_HAVE_PTHREAD
    if (!c) return -1;
    /* Idempotent: spsc_impl is the authoritative "thread is up" marker.
     * spsc_enabled may be set by the CLI parser before the thread is
     * actually created, so checking that here would skip start. */
    if (c->serial.spsc_impl) return 0;

    spsc_ring_t *r = calloc(1, sizeof *r);
    if (!r) return -1;
    r->cap = ZT_SPSC_CAP;
    r->buf = malloc(r->cap);
    if (!r->buf) {
        free(r);
        return -1;
    }
    atomic_init(&r->head, 0);
    atomic_init(&r->tail, 0);
    atomic_init(&r->running, 1);
    atomic_init(&r->local_fd, -1);
    atomic_init(&r->wake_pending, 0);
    atomic_init(&r->link_down, 0);
    if (zt_pipe2(r->stop_fd, O_CLOEXEC | O_NONBLOCK) != 0) {
        free(r->buf);
        free(r);
        return -1;
    }

    /* Private dup of the serial fd — see file-header comment for why. */
    if (c->serial.fd >= 0) {
        int dupfd = fcntl(c->serial.fd, F_DUPFD_CLOEXEC, 3);
        if (dupfd < 0) {
            close(r->stop_fd[0]);
            close(r->stop_fd[1]);
            free(r->buf);
            free(r);
            return -1;
        }
        atomic_store_explicit(&r->local_fd, dupfd, memory_order_release);
    }

    if (zt_pipe2(c->serial.spsc_wake_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        int dupfd = atomic_load_explicit(&r->local_fd, memory_order_relaxed);
        if (dupfd >= 0) close(dupfd);
        close(r->stop_fd[0]);
        close(r->stop_fd[1]);
        free(r->buf);
        free(r);
        return -1;
    }

    c->serial.spsc_impl = r;
    sigset_t saved;
    zt_thread_sigmask_begin(&saved);
    int prc = pthread_create(&r->thread, NULL, rx_thread_main, c);
    zt_thread_sigmask_end(&saved);
    if (prc != 0) {
        c->serial.spsc_impl = NULL;
        close(c->serial.spsc_wake_pipe[0]);
        c->serial.spsc_wake_pipe[0] = -1;
        close(c->serial.spsc_wake_pipe[1]);
        c->serial.spsc_wake_pipe[1] = -1;
        int dupfd                   = atomic_load_explicit(&r->local_fd, memory_order_relaxed);
        if (dupfd >= 0) close(dupfd);
        close(r->stop_fd[0]);
        close(r->stop_fd[1]);
        free(r->buf);
        free(r);
        return -1;
    }
    g_rx_embed_ctx = c;
    return 0;
#else
    (void)c;
    return -1;
#endif
}

#if ZT_HAVE_PTHREAD
/* Stop and join the worker, leaving the ring readable. Idempotent. The dup is
 * closed only AFTER the join: closing it while the worker might be inside
 * read() on it is a real close/read race (ThreadSanitizer flags it). */
static void join_worker(spsc_ring_t *r) {
    if (r->stop_fd[0] < 0) return;
    atomic_store_explicit(&r->running, 0, memory_order_release);
    int     dupfd = atomic_exchange_explicit(&r->local_fd, -1, memory_order_acq_rel);
    ssize_t n __attribute__((unused));
    n = write(r->stop_fd[1], "x", 1);
    pthread_join(r->thread, NULL);
    if (dupfd >= 0) close(dupfd);
    close(r->stop_fd[0]);
    close(r->stop_fd[1]);
    r->stop_fd[0] = r->stop_fd[1] = -1;
}
#endif

void rx_thread_stop(zt_ctx *c) {
#if ZT_HAVE_PTHREAD
    if (!c) return;
    spsc_ring_t *r = (spsc_ring_t *)c->serial.spsc_impl;
    if (!r) return;
    join_worker(r);

    if (c->serial.spsc_wake_pipe[0] >= 0) {
        close(c->serial.spsc_wake_pipe[0]);
        c->serial.spsc_wake_pipe[0] = -1;
    }
    if (c->serial.spsc_wake_pipe[1] >= 0) {
        close(c->serial.spsc_wake_pipe[1]);
        c->serial.spsc_wake_pipe[1] = -1;
    }
    free(r->buf);
    free(r);
    c->serial.spsc_impl = NULL;
    g_rx_embed_ctx      = NULL;
    /* NOTE: spsc_enabled is user intent (set by --threaded). We must
     * not clear it here, otherwise rx_thread_resume() after a paired
     * suspend would skip the restart. */
#else
    (void)c;
#endif
}

/* Stop an orphaned worker from a fatal/embedded exit path — zt_die(),
 * sig_crash()→host, or zt_embed_reset() — where zyterm_main's normal
 * rx_thread_stop(&c) is skipped by the siglongjmp back to the host. The
 * worker holds a pointer to zyterm_main's stack-local zt_ctx; if it keeps
 * running while the host reuses that stack for the next run it writes
 * through a stale pointer (use-after-free), and its dup fd + 1 MiB ring
 * leak. See ZT-033 / INVARIANTS §4.
 *
 * MAIN-THREAD ONLY: this joins the worker and frees the ring, which are
 * not async-signal-safe — sig_crash() must NOT call it and instead relies
 * on the host invoking zt_embed_reset() before the next zyterm_main().
 * Idempotent: rx_thread_stop() nulls g_rx_embed_ctx and spsc_impl. */
void rx_thread_embed_reset(void) {
    if (g_rx_embed_ctx) rx_thread_stop(g_rx_embed_ctx);
}

/* Self-register the reset above so core's zt_embed_reset() / zt_die() run it
 * without naming this loop-layer symbol (INVARIANTS §8). */
__attribute__((constructor)) static void rx_thread_register_embed_reset(void) {
    zt_register_embed_reset(rx_thread_embed_reset);
}

size_t rx_thread_drain(zt_ctx *c, unsigned char *dst, size_t cap) {
#if ZT_HAVE_PTHREAD
    if (!c || !c->serial.spsc_impl || !dst || cap == 0) return 0;
    spsc_ring_t *r     = (spsc_ring_t *)c->serial.spsc_impl;
    size_t       tail  = atomic_load_explicit(&r->tail, memory_order_relaxed);
    size_t       head  = atomic_load_explicit(&r->head, memory_order_acquire);
    size_t       avail = head - tail;
    if (avail == 0) {
        /* Looks empty: acknowledge the wake, then look once more. The order
         * matters — a chunk published after wake_pending is cleared writes a new
         * wake byte, one published before it is visible to this second load.
         * Returning early without emptying the pipe left it readable forever and
         * main's poll() spinning at 100% CPU (ZT-052). */
        unsigned char dump[16];
        while (c->serial.spsc_wake_pipe[0] >= 0 &&
               read(c->serial.spsc_wake_pipe[0], dump, sizeof dump) > 0) {}
        (void)atomic_exchange_explicit(&r->wake_pending, 0, memory_order_acq_rel);
        avail = atomic_load_explicit(&r->head, memory_order_acquire) - tail;
        if (avail == 0) return 0;
    }
    size_t rd = avail < cap ? avail : cap;
    /* Copy in up to two contiguous spans so we don't loop byte-by-byte
     * across the wrap. */
    size_t off   = tail & (r->cap - 1);
    size_t first = (r->cap - off < rd) ? (r->cap - off) : rd;
    memcpy(dst, r->buf + off, first);
    if (rd > first) memcpy(dst + first, r->buf, rd - first);
    atomic_store_explicit(&r->tail, tail + rd, memory_order_release);
    return rd;
#else
    (void)c;
    (void)dst;
    (void)cap;
    return 0;
#endif
}

bool rx_thread_is_running(zt_ctx *c) {
#if ZT_HAVE_PTHREAD
    return c && c->serial.spsc_impl != NULL;
#else
    (void)c;
    return false;
#endif
}

bool rx_thread_link_down(zt_ctx *c) {
#if ZT_HAVE_PTHREAD
    if (!c || !c->serial.spsc_impl) return false;
    spsc_ring_t *r = (spsc_ring_t *)c->serial.spsc_impl;
    return atomic_load_explicit(&r->link_down, memory_order_acquire) != 0;
#else
    (void)c;
    return false;
#endif
}

/* Idempotent pause/unpause helpers, intended to bracket c->serial.fd
 * swaps (autobaud, reconnect_attempt, manual reopen). Nesting is safe:
 * pause is a no-op when already stopped, and unpause only restarts if
 * the user actually asked for threaded mode via --threaded. The truth
 * for "should it be running?" lives in c->serial.spsc_enabled.
 *
 * Bytes the worker already read are delivered through the RX pipeline between
 * the join and the free, so no pause site can lose them (ZT-036). */
void rx_thread_pause(zt_ctx *c) {
    if (!rx_thread_is_running(c)) return;
#if ZT_HAVE_PTHREAD
    join_worker((spsc_ring_t *)c->serial.spsc_impl);
#endif
    rx_ring_ingest(c, SIZE_MAX);
    rx_thread_stop(c);
}

void rx_thread_unpause(zt_ctx *c) {
    if (c && c->serial.spsc_enabled && !rx_thread_is_running(c)) (void)rx_thread_start(c);
}
