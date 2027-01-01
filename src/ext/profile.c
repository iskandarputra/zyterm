/**
 * @file profile.c
 * @brief Named config profiles stored as tiny INI files.
 *
 * Profiles live in `$XDG_CONFIG_HOME/zyterm/<name>.conf`, falling back
 * to `~/.config/zyterm/<name>.conf`. Only a handful of well-known keys
 * are recognized:
 *
 *   device       = /dev/ttyUSB0
 *   baud         = 115200
 *   data_bits    = 8
 *   parity       = N
 *   stop_bits    = 1
 *   flow         = none
 *   frame        = raw|cobs|slip|hdlc|lenpfx
 *   crc          = none|ccitt|ibm|crc32
 *   log_format   = text|json|raw|candump (only with --can)
 *   reconnect    = true|false
 *   osc52        = true|false
 *   map_out      = none|cr|lf|crlf|cr_crlf|lf_crlf
 *   map_in       = none|cr|lf|crlf|cr_crlf|lf_crlf
 *   pace         = 20ms,2ms       (pause after a line, after a character)
 *   theme        = dark|light|mono
 *   watch_beep   = true|false
 *   echo, hex, timestamps, level_colors, device_colors, hide_dbg, hide_inf,
 *   mouse, tx_timestamps = true|false (the settings menu)
 *   history      = true|false
 *   watch        = <regex>          (repeatable, up to ZT_WATCH_MAX)
 *   macro<n>     = <string>         (n = 1..12, e.g. `macro1 = AT+RST\r`)
 *
 * Unknown keys are ignored on load. Saving rewrites the known ones and keeps the
 * others, and comments, at the top.
 *
 * Two files load without being asked for (not with --no-config): `config.conf` for
 * every port, and `devices/<id>.conf` for the adapter it was saved for. Order, the
 * last one wins: config.conf, then the adapter's file or --profile, then flags.
 *
 * @author  Iskandar Putra (www.iskandarputra.com)
 * @copyright Copyright (c) 2026 Iskandar Putra. All rights reserved.
 * @license MIT — see LICENSE for details.
 */
#include "zt_ctx.h"
#include "zyterm/internal/ext.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void zt_config_path(const char *file, char *out, size_t cap) {
    const char *xdg  = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (!home || !*home) home = "."; /* e.g. a bare systemd unit or cron job */
    if (xdg && *xdg)
        snprintf(out, cap, "%s/zyterm/%s", xdg, file);
    else
        snprintf(out, cap, "%s/.config/zyterm/%s", home, file);
}

/* "$XDG_CONFIG_HOME/zyterm/<name>.conf", or "$HOME/.config/zyterm/<name>.conf".
 * Exposed for ext/profile_watch.c. */
void zt_profile_path(const char *name, char *out, size_t cap) {
    char file[PATH_MAX];
    snprintf(file, sizeof file, "%s.conf", name);
    zt_config_path(file, out, cap);
}

void zt_make_parent(const char *path) {
    char tmp[PATH_MAX];
    strncpy(tmp, path, sizeof tmp - 1);
    tmp[sizeof tmp - 1] = 0;
    char *slash         = strrchr(tmp, '/');
    if (!slash) return;
    *slash = 0;
    /* make each parent */
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0700);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s))
        s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = 0;
    return s;
}

/* Names as written in the file, by enum value. NULL for values no file has. */
static const char *const kFrame[ZT_FRAME__COUNT]  = {"raw", "cobs", "slip", "hdlc", "lenpfx"};
static const char *const kCrc[ZT_CRC__COUNT]      = {"none", "ccitt", "ibm", "crc32"};
static const char *const kLog[ZT_LOG_CANDUMP + 1] = {
    [ZT_LOG_TEXT]    = "text",
    [ZT_LOG_JSON]    = "json",
    [ZT_LOG_RAW]     = "raw",
    [ZT_LOG_CANDUMP] = "candump",
};

/* The index of @p v, or 0 (the default) for a word that is not in the table. */
static int name_index(const char *const *names, int n, const char *v) {
    for (int i = 0; i < n; i++)
        if (names[i] && !strcmp(names[i], v)) return i;
    return 0;
}

/* Every key a file may hold. Its place here is its bit in ctx.ext.fixed_keys. */
static const char *const kKeys[] = {
    "device",       "baud",          "data_bits",  "parity",   "stop_bits",  "flow",
    "reconnect",    "osc52",         "frame",      "crc",      "log_format", "map_out",
    "map_in",       "theme",         "watch_beep", "echo",     "hex",        "timestamps",
    "level_colors", "device_colors", "hide_dbg",   "hide_inf", "mouse",      "tx_timestamps",
    "pace",         "history"};
enum { BIT_DEVICE = 0, BIT_WATCH = 40, BIT_MACRO1 = 41 };

static int key_bit(const char *k) {
    for (size_t i = 0; i < sizeof kKeys / sizeof kKeys[0]; i++)
        if (!strcmp(kKeys[i], k)) return (int)i;
    if (!strcmp(k, "watch")) return BIT_WATCH;
    if (!strncmp(k, "macro", 5) && isdigit((unsigned char)k[5])) {
        int n = atoi(k + 5);
        if (n >= 1 && n <= ZT_MACRO_COUNT) return BIT_MACRO1 + n - 1;
    }
    return -1;
}

void profile_fix_key(zt_ctx *c, const char *key) {
    int bit = key_bit(key);
    if (bit >= 0) c->ext.fixed_keys |= 1ull << bit;
}

static void add_watch(zt_ctx *c, const char *re) {
    for (int i = 0; i < c->log.watch_count; i++)
        if (c->log.watch[i] && !strcmp(c->log.watch[i], re)) return;
    if (*re && c->log.watch_count < ZT_WATCH_MAX)
        c->log.watch[c->log.watch_count++] = strdup(re);
}

static void set_hex(zt_ctx *c, bool on) {
    if (on == c->log.hex_mode) return;
    if (on) {
        if (c->log.line_len) flush_line(c);
        c->log.hex_col     = 0;
        c->log.hex_row_len = 0;
        c->log.hex_offset  = 0;
    } else
        hex_flush_row(c);
    c->log.hex_mode = on;
}

/* Apply a file. What a command-line flag set stays, and so does anything in
 * @p skip (bits of kKeys). */
static int load_file(zt_ctx *c, const char *name, unsigned long long skip) {
    char path[PATH_MAX];
    zt_profile_path(name, path, sizeof path);
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    /* Watches are repeatable, so the first `watch =` line of a load pass clears
     * the set of an earlier file (not --watch) before appending — otherwise a profile-watch
     * re-load (or a second profile_load) would accumulate duplicates. */
    bool watch_cleared = false;
    char line[512];
    while (fgets(line, sizeof line, fp)) {
        char *p = trim(line);
        if (!*p || *p == '#' || *p == ';') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq     = 0;
        char *k = trim(p), *v = trim(eq + 1);
        int   bit = key_bit(k);
        bool  on  = !strcmp(v, "true");
        if (bit < 0 || ((skip | c->ext.fixed_keys) >> bit & 1)) continue;
        if (bit == BIT_DEVICE) {
            free((void *)c->serial.device);
            c->serial.device = strdup(v);
        } else if (!strcmp(k, "baud")) {
            /* Out-of-range values keep the current setting, as an unknown key does:
             * baud 0 is the internal "autobaud" sentinel, not a rate. */
            long b = strtol(v, NULL, 10);
            if (b > 0 && b <= 100000000L) c->serial.baud = (unsigned)b;
        } else if (!strcmp(k, "data_bits")) {
            int d = atoi(v);
            if (d >= 5 && d <= 8) c->serial.data_bits = d;
        } else if (!strcmp(k, "parity")) {
            char p0 = (char)tolower((unsigned char)v[0]);
            if (p0 == 'n' || p0 == 'e' || p0 == 'o') c->serial.parity = p0;
        } else if (!strcmp(k, "stop_bits")) {
            int d = atoi(v);
            if (d == 1 || d == 2) c->serial.stop_bits = d;
        } else if (!strcmp(k, "flow"))
            c->serial.flow = !strcmp(v, "rtscts") ? 1 : !strcmp(v, "xonxoff") ? 2 : 0;
        else if (!strcmp(k, "reconnect"))
            c->core.reconnect = !strcmp(v, "true");
        else if (!strcmp(k, "osc52"))
            c->proto.osc52_enabled = !strcmp(v, "true");
        else if (!strcmp(k, "frame")) {
            c->proto.mode = (zt_frame_mode)name_index(kFrame, ZT_FRAME__COUNT, v);
        } else if (!strcmp(k, "crc")) {
            c->proto.crc_mode = (zt_crc_mode)name_index(kCrc, ZT_CRC__COUNT, v);
        } else if (!strcmp(k, "log_format")) {
            c->log.format = (zt_log_format)name_index(kLog, ZT_LOG_CANDUMP + 1, v);
        } else if (!strcmp(k, "map_out")) {
            (void)eol_parse(v, &c->proto.map_out);
        } else if (!strcmp(k, "map_in")) {
            (void)eol_parse(v, &c->proto.map_in);
        } else if (!strcmp(k, "pace")) {
            (void)pace_parse(c, v);
        } else if (!strcmp(k, "theme")) {
            zt_theme t;
            if (theme_parse(v, &t)) theme_set(c, t);
        } else if (!strcmp(k, "watch_beep")) {
            c->log.watch_beep = !strcmp(v, "true");
        } else if (!strcmp(k, "watch")) {
            if (!watch_cleared) {
                while (c->log.watch_count > c->ext.cli_watches) {
                    free(c->log.watch[--c->log.watch_count]);
                    c->log.watch[c->log.watch_count] = NULL;
                }
                watch_cleared = true;
            }
            add_watch(c, v);
        } else if (bit >= BIT_MACRO1) {
            free(c->ext.macros[bit - BIT_MACRO1]);
            c->ext.macros[bit - BIT_MACRO1] = strdup(v);
        } else if (!strcmp(k, "echo"))
            c->proto.local_echo = on;
        else if (!strcmp(k, "hex"))
            set_hex(c, on);
        else if (!strcmp(k, "timestamps"))
            c->proto.show_ts = on;
        else if (!strcmp(k, "level_colors"))
            c->proto.color_on = on;
        else if (!strcmp(k, "device_colors"))
            c->proto.sgr_passthrough = on;
        else if (!strcmp(k, "hide_dbg"))
            c->log.mute_dbg = on;
        else if (!strcmp(k, "hide_inf"))
            c->log.mute_inf = on;
        else if (!strcmp(k, "tx_timestamps"))
            c->proto.tx_ts = on;
        else if (!strcmp(k, "history"))
            c->ext.history_on = on;
        else if (!strcmp(k, "mouse") && !zt_g_ui_active) /* the terminal is told once */
            c->tui.mouse_tracking = on;
    }
    fclose(fp);
    return 0;
}

int profile_load(zt_ctx *c, const char *name) {
    if (!c || !name || load_file(c, name, 0) != 0) return -1;
    log_notice(c, "profile loaded: %s", name);
    return 0;
}

/* ── settings that come back by themselves ────────────────────────────── */

/* A file loaded without being asked for must not stop zyterm from starting. */
static int load_unasked(zt_ctx *c, const char *name) {
    if (load_file(c, name, 1ull << BIT_DEVICE) != 0) return -1;
    if (c->log.format == ZT_LOG_CANDUMP && !c->proto.can) c->log.format = ZT_LOG_TEXT;
    return 0;
}

void settings_load_defaults(zt_ctx *c) {
    (void)load_unasked(c, "config");
}

/* The text names a file. It may come from a device, so nothing that could lead to
 * another folder gets through. */
static void append_clean(char *out, size_t cap, const char *s) {
    size_t n = strlen(out);
    for (; *s && n + 1 < cap; s++)
        out[n++] = isalnum((unsigned char)*s) || *s == '.' || *s == '_' ? *s : '-';
    out[n] = '\0';
}

bool settings_id(const char *device, char *out, size_t cap, bool *by_socket) {
    *by_socket = false;
    out[0]     = '\0';
    if (!device || cap < 192 || strlen(device) >= 160) return false;
    if (transport_is_url(device)) {
        append_clean(out, cap, device);
        return true;
    }
    zt_port p;
    port_describe(device, &p);
    if (p.vid) {
        *by_socket = !p.serial[0];
        snprintf(out, cap, "%04x-%04x-%s", p.vid, p.pid, *by_socket ? "at-" : "");
        append_clean(out, cap, *by_socket ? p.socket : p.serial);
        size_t n = strlen(out);
        if (p.iface > 0) snprintf(out + n, cap - n, "-if%d", p.iface);
        return true;
    }
    /* A fixed name stands for a fixed port. Numbers that are given out again do not:
     * USB adapters we know nothing about, and pseudo-terminals. */
    if (strncmp(device, "/dev/", 5) != 0 || strchr(device + 5, '/')) return false;
    const char *name = device + 5;
    if (!*name || *name == '.' || !strncmp(name, "ttyUSB", 6) || !strncmp(name, "ttyACM", 6) ||
        access(device, F_OK) != 0)
        return false;
#if defined(__APPLE__)
    if (!strncmp(name, "ttys", 4)) return false;
#endif
    append_clean(out, cap, name);
    return true;
}

bool settings_load(zt_ctx *c) {
    char id[192], name[208];
    bool by_socket;
    if (!c->ext.settings_auto || c->ext.settings_file[0]) return false;
    if (!settings_id(c->serial.device, id, sizeof id, &by_socket)) return false;
    snprintf(name, sizeof name, "devices/%s", id);
    if (load_unasked(c, name) != 0) return false;
    snprintf(c->ext.settings_file, sizeof c->ext.settings_file, "%s.conf", id);
    return true;
}

/* Comments, and keys this version doesn't know, outlive a save. */
static void copy_unknown(FILE *out, const char *path, bool keep_device) {
    FILE *in = fopen(path, "r");
    if (!in) return;
    char  *line = NULL;
    size_t cap  = 0;
    while (getline(&line, &cap, in) > 0) {
        char  *p    = trim(line);
        size_t word = strcspn(p, " \t=");
        bool   keep = *p == '#' || *p == ';';
        if (!strncmp(p, "# zyterm profile: ", 18)) keep = false;
        if (*p && !keep && strchr(p, '=')) {
            char key[32] = "";
            if (word < sizeof key) memcpy(key, p, word);
            int bit = key_bit(key);
            keep    = bit < 0 || (bit == BIT_DEVICE && keep_device);
        }
        if (keep) fprintf(out, "%s\n", p);
    }
    free(line);
    fclose(in);
}

static const char *yes_no(bool on) {
    return on ? "true" : "false";
}

/* @p with_device: write which port it is for. @p all: also theme and clipboard when
 * they are what every port gets; those belong to the terminal, not to an adapter. */
static int save_file(zt_ctx *c, const char *name, bool with_device, bool all) {
    char path[PATH_MAX];
    zt_profile_path(name, path, sizeof path);
    zt_make_parent(path);
    /* Into a new file that then takes the name, so a full disk or a crash can't
     * leave half a profile. A link, as dotfile managers make, keeps pointing to
     * its file. */
    char real[PATH_MAX], tmp[PATH_MAX + 8];
    if (realpath(path, real)) snprintf(path, sizeof path, "%s", real);
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int   fd = mkstemp(tmp);
    FILE *fp = fd < 0 ? NULL : fdopen(fd, "w");
    if (!fp) {
        if (fd >= 0) close(fd);
        return -1;
    }
    fprintf(fp, "# zyterm profile: %s\n", name);
    copy_unknown(fp, path, !with_device);
    if (c->serial.device && with_device) fprintf(fp, "device = %s\n", c->serial.device);
    fprintf(fp, "baud = %u\n", c->serial.baud);
    fprintf(fp, "data_bits = %d\n", c->serial.data_bits);
    fprintf(fp, "parity = %c\n", c->serial.parity);
    fprintf(fp, "stop_bits = %d\n", c->serial.stop_bits);
    fprintf(fp, "flow = %s\n",
            c->serial.flow == 1   ? "rtscts"
            : c->serial.flow == 2 ? "xonxoff"
                                  : "none");
    fprintf(fp, "reconnect = %s\n", yes_no(c->core.reconnect));
    if (all || c->proto.osc52_enabled != c->ext.base_osc52)
        fprintf(fp, "osc52 = %s\n", yes_no(c->proto.osc52_enabled));
    if (all || c->ext.history_on != c->ext.base_history)
        fprintf(fp, "history = %s\n", yes_no(c->ext.history_on));
    fprintf(fp, "frame = %s\n", kFrame[c->proto.mode]);
    fprintf(fp, "crc = %s\n", kCrc[c->proto.crc_mode]);
    fprintf(fp, "log_format = %s\n", kLog[c->log.format]);
    fprintf(fp, "map_out = %s\n", eol_name(c->proto.map_out));
    fprintf(fp, "pace = %dms,%dms\n", c->proto.pace_line_ms, c->proto.pace_char_ms);
    fprintf(fp, "map_in = %s\n", eol_name(c->proto.map_in));
    if (all || c->tui.theme != c->ext.base_theme)
        fprintf(fp, "theme = %s\n", theme_name(c->tui.theme));
    fprintf(fp, "watch_beep = %s\n", yes_no(c->log.watch_beep));
    fprintf(fp, "echo = %s\n", yes_no(c->proto.local_echo));
    fprintf(fp, "hex = %s\n", yes_no(c->log.hex_mode));
    fprintf(fp, "timestamps = %s\n", yes_no(c->proto.show_ts));
    fprintf(fp, "level_colors = %s\n", yes_no(c->proto.color_on));
    fprintf(fp, "device_colors = %s\n", yes_no(c->proto.sgr_passthrough));
    fprintf(fp, "hide_dbg = %s\n", yes_no(c->log.mute_dbg));
    fprintf(fp, "hide_inf = %s\n", yes_no(c->log.mute_inf));
    fprintf(fp, "mouse = %s\n", yes_no(c->tui.mouse_tracking));
    fprintf(fp, "tx_timestamps = %s\n", yes_no(c->proto.tx_ts));
    /* --watch patterns (repeatable) and F1..F12 macros. Both are single-line
     * (macros store literal \r/\n/\xNN escapes, resolved at fire time), so they
     * round-trip through the INI value verbatim. */
    for (int i = 0; i < c->log.watch_count; i++)
        if (c->log.watch[i]) fprintf(fp, "watch = %s\n", c->log.watch[i]);
    for (int i = 0; i < ZT_MACRO_COUNT; i++)
        if (c->ext.macros[i]) fprintf(fp, "macro%d = %s\n", i + 1, c->ext.macros[i]);
    /* Buffered writes report a full disk only here. */
    bool bad = ferror(fp) != 0;
    if (fclose(fp) != 0 || bad || rename(tmp, path) != 0) {
        int e = errno;
        unlink(tmp);
        errno = e;
        return -1;
    }
    return 0;
}

int profile_save(zt_ctx *c, const char *name) {
    if (!c || !name || save_file(c, name, true, true) != 0) return -1;
    log_notice(c, "profile saved: %s", name);
    return 0;
}

void settings_save(zt_ctx *c) {
    char id[192], name[208];
    bool by_socket = false;
    if (c->ext.profile_name) { /* that is the file in use */
        if (save_file(c, c->ext.profile_name, false, true) != 0)
            set_flash(c, "not saved: %s", strerror(errno));
        else
            set_flash(c, "saved in profile %s", c->ext.profile_name);
        return;
    }
    if (!settings_id(c->serial.device, id, sizeof id, &by_socket)) {
        set_flash(c, "not saved: this port can't be recognised next time");
        return;
    }
    snprintf(name, sizeof name, "devices/%s", id);
    if (save_file(c, name, false, false) != 0) {
        set_flash(c, "not saved: %s", strerror(errno));
        return;
    }
    snprintf(c->ext.settings_file, sizeof c->ext.settings_file, "%s.conf", id);
    if (by_socket)
        set_flash(c, "saved for this USB socket: the adapter has no serial number");
    else
        set_flash(c, "saved, loads by itself next time");
}
