/**
 * @file profile_watch.c
 * @brief Linux inotify-based config hot-reload for `--profile`.
 *
 * When zyterm starts with `--profile NAME`, this module watches the
 * resolved profile file for edits. On change we re-load the profile
 * (delegated to @ref profile_load) so users tweaking macros, watch
 * patterns, or line-ending modes see them apply without restarting.
 *
 * Watch strategy: we watch the *parent directory* (not the file
 * itself). Editors save via atomic rename ("write tmp, rename onto
 * final path"), which immediately invalidates a file-level inotify
 * watch (the inode the kernel was tracking is gone). Watching the
 * directory and filtering events by basename is the standard fix and
 * survives both atomic-rename and in-place truncate-write flows.
 *
 * Event mask: IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE — these cover
 * vim, neovim (writebackup), helix, vscode, nano, sed -i, sponge,
 * cp/mv, and direct fopen("w") writers.
 *
 * Debounce: edits often fire multiple events in <50 ms (e.g. vim does
 * a CREATE + CLOSE_WRITE + MOVED_TO sequence on `:w`). We coalesce
 * events arriving within 200 ms and apply a single re-load.
 *
 * Runtime safety: per planning/04-FEATURES.md F6, only "runtime-safe"
 * keys take effect immediately (macros, watch patterns, line endings,
 * log level). Profile fields like `baud`/`device`/`frame` are still
 * loaded into the ctx but won't reach the live serial fd until the
 * user reconnects — we surface a notice in the scrollback so they
 * know.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/ext.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <sys/inotify.h>
#else
#include <sys/stat.h>
#endif
#include <unistd.h>

/* Wait until the file has been quiet this long before loading it. Editors and
 * shell redirections produce a burst (CREATE of an empty file, then the writes,
 * then CLOSE_WRITE / MOVED_TO); loading on the first event read the empty file
 * and then ignored the event for the finished one (ZT-063). */
#define ZT_PROFILE_DEBOUNCE_MS 200

#if !defined(__linux__)
/* No inotify: look at the file on each tick, twice a second. */
static bool watch_look(zt_ctx *c, const char *name) {
    char        path[PATH_MAX];
    struct stat st;
    zt_profile_path(name, path, sizeof path);
    if (stat(path, &st) != 0) return false; /* an editor may be replacing it */
#if defined(__APPLE__)
    struct timespec t = st.st_mtimespec;
#else
    struct timespec t = st.st_mtim;
#endif
    bool changed = t.tv_sec != c->ext.profile_mtime.tv_sec ||
                   t.tv_nsec != c->ext.profile_mtime.tv_nsec ||
                   (unsigned long long)st.st_ino != c->ext.profile_ino;
    c->ext.profile_mtime = t;
    c->ext.profile_ino   = (unsigned long long)st.st_ino;
    return changed;
}
#endif

int profile_watch_start(zt_ctx *c, const char *name) {
    if (!c || !name || !*name) return -1;
    if (c->ext.profile_inotify_fd > 0) profile_watch_stop(c);

    char path[PATH_MAX];
    zt_profile_path(name, path, sizeof path);

    /* Split into dir + basename. The trailing component is what
     * inotify events will report in struct inotify_event::name. */
    char *slash = strrchr(path, '/');
    if (!slash) {
        errno = EINVAL;
        return -1;
    }
    *slash             = '\0';
    const char *dir    = path;
    const char *basenm = slash + 1;
    snprintf(c->ext.profile_basename, sizeof c->ext.profile_basename, "%s", basenm);
    c->ext.profile_reload_pending = false;

#if defined(__linux__)
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) return -1;

    int wd = inotify_add_watch(fd, dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
    if (wd < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }

    c->ext.profile_inotify_fd = fd;
    c->ext.profile_inotify_wd = wd;
#else
    c->ext.profile_inotify_fd = 1; /* only says "active" here */
    watch_look(c, name);
#endif
    c->ext.profile_name = name;
    log_notice(c, "config hot-reload: watching %s/%s", dir, basenm);
    return 0;
}

int profile_watch_due_ms(const zt_ctx *c) {
    if (!c || c->ext.profile_inotify_fd <= 0 || !c->ext.profile_reload_pending) return -1;
    struct timespec t;
    now(&t);
    double left = ZT_PROFILE_DEBOUNCE_MS - ts_diff_sec(&t, &c->ext.profile_event_at) * 1000.0;
    return left > 0 ? (int)left + 1 : 0;
}

int profile_watch_fd(const zt_ctx *c) {
#if defined(__linux__)
    return c->ext.profile_inotify_fd > 0 ? c->ext.profile_inotify_fd : -1;
#else
    (void)c;
    return -1;
#endif
}

void profile_watch_tick(zt_ctx *c) {
    if (!c || c->ext.profile_inotify_fd <= 0) return;

#if defined(__linux__)
    /* Drain all queued events in one syscall. The buffer must be
     * large enough for at least one event (sizeof + NAME_MAX + 1)
     * per kernel docs; a single 4 KiB page comfortably holds the
     * editor-save burst we typically see. */
    char    buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t n = read(c->ext.profile_inotify_fd, buf, sizeof buf);
    if (n < 0) n = 0; /* EAGAIN / no events — a reload may still be due */

    bool        match = false;
    const char *end   = buf + n;
    for (char *p = buf; p + sizeof(struct inotify_event) <= end;) {
        const struct inotify_event *ev   = (const struct inotify_event *)p;
        size_t                      step = sizeof(struct inotify_event) + ev->len;
        /* Defensive bounds check: inotify guarantees events don't cross
         * read() boundaries on a non-blocking fd of sufficient buffer,
         * but a runaway ev->len (e.g. on a corrupted/extended kernel)
         * would walk off the end of buf and segfault. */
        if (step > (size_t)(end - p)) break;
        /* ev->name is NUL-terminated by the kernel within ev->len, but
         * only inspect it when len > 0. */
        if (ev->len > 0) {
            /* Bound the strcmp at ev->len so we can't run past the event
             * record if the NUL is missing. */
            size_t name_max = ev->len;
            if (strnlen(ev->name, name_max) < name_max &&
                strcmp(ev->name, c->ext.profile_basename) == 0) {
                match = true;
            }
        }
        p += step;
    }

#else
    bool match = watch_look(c, c->ext.profile_name);
#endif

    struct timespec t;
    now(&t);
    if (match) {
        c->ext.profile_event_at       = t;
        c->ext.profile_reload_pending = true;
        return;
    }
    if (profile_watch_due_ms(c) != 0) return;
    c->ext.profile_reload_pending = false;

    zt_theme was                  = c->tui.theme;
    if (profile_load(c, c->ext.profile_name) == 0) {
        if (c->tui.theme != was) c->tui.sb_redraw = true;
        log_notice(c,
                   "config reloaded: %s "
                   "(non-runtime-safe keys e.g. baud/device take effect on next reconnect)",
                   c->ext.profile_name);
        c->tui.ui_dirty = true;
    } else {
        log_notice(c, "config reload failed: %s", c->ext.profile_name);
    }
}

void profile_watch_stop(zt_ctx *c) {
    if (!c || c->ext.profile_inotify_fd <= 0) return;
#if defined(__linux__)
    if (c->ext.profile_inotify_wd > 0)
        inotify_rm_watch(c->ext.profile_inotify_fd, c->ext.profile_inotify_wd);
    close(c->ext.profile_inotify_fd);
#endif
    c->ext.profile_inotify_fd = 0;
    c->ext.profile_inotify_wd = 0;
}
