/**
 * @file    ext.h
 * @brief   Optional extensions — bookmarks, log diff, filter subprocess,
 *          log-level mute, multi-pane, profile load/save, reconnect popup.
 *
 * Module: @c ext/.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#ifndef ZYTERM_INTERNAL_EXT_H_
#define ZYTERM_INTERNAL_EXT_H_

#include "net.h"

/* ── ext/bookmarks.c ───────────────────────────────────────────────────── */
int  bookmark_add(zt_ctx *c, int sb_offset, const char *note);
void bookmark_remove(zt_ctx *c, int idx);
void bookmark_list_draw(zt_ctx *c);
int  bookmark_goto(zt_ctx *c, int idx);

/* ── ext/diff.c ────────────────────────────────────────────────────────── */
int diff_run(const char *a, const char *b);

/* ── ext/filter.c ──────────────────────────────────────────────────────── */
int  filter_start(zt_ctx *c, const char *shell_cmd);
void filter_stop(zt_ctx *c);
void filter_feed(zt_ctx *c, const unsigned char *buf, size_t n);
int  filter_poll_fd(const zt_ctx *c); /**< -1 when inactive. */
void filter_drain(zt_ctx *c);
/* ── ext/hooks.c ────────────────────────────────────────────────────────── */
enum {
    ZT_HOOK_EVENT_MATCH,      /**< Fires when a complete RX line matches a regex.   */
    ZT_HOOK_EVENT_CONNECT,    /**< Fires once after the device opens successfully.   */
    ZT_HOOK_EVENT_DISCONNECT, /**< Fires when the serial fd is closed (HUP/teardown).*/
};

/** Register a hook from a CLI flag. For MATCH the spec is
 *  "/REGEX/=ACTION"; for CONNECT/DISCONNECT it is just "ACTION".
 *  ACTION starting with @c send: injects bytes (escapes resolved
 *  like F-key macros), otherwise it is shelled out via /bin/sh -c.
 *  Returns 0 on success, -1 on parse error or table full. */
int hooks_register(zt_ctx *c, int event, const char *spec);
/** Match @p line against every MATCH hook (POSIX ERE) and dispatch
 *  the first hit. Cheap when no hooks registered. */
void hooks_on_line(zt_ctx *c, const unsigned char *line, size_t len);
/** Fire all CONNECT or DISCONNECT hooks. */
void hooks_on_event(zt_ctx *c, int event);
/** Reap any zombie hook children. Called from the main loop tick. */
void hooks_reap(zt_ctx *c);
/** Free all hook resources. */
void hooks_free(zt_ctx *c);
/* ── ext/script.c ──────────────────────────────────────────────────────── */
/** Parse @p path and start it. Errors go to stderr as file:line: message. */
int script_start(zt_ctx *c, const char *path);
/** End it. @p why is the reason shown, NULL to end quietly. */
void script_stop(zt_ctx *c, const char *why);
/** Run until the script has to wait. Never blocks. */
void script_tick(zt_ctx *c);
/** Device output, normalised. */
void script_rx(zt_ctx *c, const unsigned char *buf, size_t n);
/** Milliseconds until script_tick() is due, -1 when no script runs. */
int  script_due_ms(const zt_ctx *c);
bool script_where(const zt_ctx *c, char *out, size_t cap);
/** --script-check: exit status 0 or 1. */
int script_check(const char *path);

/* ── ext/profile.c ─────────────────────────────────────────────────────── */
int profile_load(zt_ctx *c, const char *name);
int profile_save(zt_ctx *c, const char *name);
/** A flag set this key: no file may change it, now or on a reload. */
void profile_fix_key(zt_ctx *c, const char *key);

/** ~/.config/zyterm/config.conf, for every port. Missing is fine. */
void settings_load_defaults(zt_ctx *c);
/** The file name (without ".conf") for the adapter behind @p device; @p by_socket:
 *  it has no serial number and is known by where it is plugged in. False when the
 *  port can't be recognised next time. */
bool settings_id(const char *device, char *out, size_t cap, bool *by_socket);
/** Load what was saved for the current port; true if there was something. */
bool settings_load(zt_ctx *c);
/** Save for the current port, or in the --profile in use. Says how it went. */
void settings_save(zt_ctx *c);
/** Resolve a profile name to its on-disk path
 *  ("$XDG_CONFIG_HOME/zyterm/<name>.conf" or
 *  "$HOME/.config/zyterm/<name>.conf"). Out-buffer must be >= PATH_MAX. */
void zt_profile_path(const char *name, char *out, size_t cap);
/** The path of @p file in the same folder. */
void zt_config_path(const char *file, char *out, size_t cap);
/** Create the folders above @p path, for this user only. */
void zt_make_parent(const char *path);

/** Split "/REGEX/=REST" into its parts (caller frees both). -1 if it is not one. */
int rule_split(const char *spec, char **regex_out, char **rest_out);

/* ── ext/extract.c ─────────────────────────────────────────────────────── */
/** --extract '/RE/=FILE,name,...'. NULL, or what is wrong with @p spec. */
const char *extract_add(zt_ctx *c, const char *spec);
/** Open the files. NULL, or what is wrong with @p file. */
const char *extract_open(zt_ctx *c, const char **file);
void        extract_on_line(zt_ctx *c, const unsigned char *line, size_t len);
void        extract_free(zt_ctx *c);

/* ── ext/history.c ─────────────────────────────────────────────────────── */
/** Load this port's history, if --history is on and the port is known by now. */
void history_open(zt_ctx *c);
/** A line was sent: remember it, and save it if --history is on. Nothing typed at a
 *  password prompt is kept; a line that starts with a space is not saved. */
void history_add(zt_ctx *c, const unsigned char *line, size_t n);
void snippets_load(zt_ctx *c);
void snippets_free(zt_ctx *c);

/* ── ext/profile_watch.c ───────────────────────────────────────────────── */
/** Begin watching @p name's profile file. Subsequent
 *  edits trigger a re-load of runtime-safe keys. Returns 0 on success,
 *  -1 if inotify is unavailable or the path can't be derived. */
int profile_watch_start(zt_ctx *c, const char *name);
/** Drain any pending inotify events; debounces and applies a re-load
 *  when the watched profile changes. Cheap no-op when inactive. */
void profile_watch_tick(zt_ctx *c);
/** Descriptor to poll, -1 when there is none. */
int profile_watch_fd(const zt_ctx *c);
/** Milliseconds until a debounced reload is due, -1 when none is pending. */
int profile_watch_due_ms(const zt_ctx *c);
/** Stop watching and release inotify resources. */
void profile_watch_stop(zt_ctx *c);

#endif /* ZYTERM_INTERNAL_EXT_H_ */
