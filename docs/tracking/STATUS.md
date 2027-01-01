# Status

The non-defect work board: what has shipped, what is partial, and what is deliberately deferred.
Defects do not live here — confirmed bugs are in [KNOWN_ISSUES.md](KNOWN_ISSUES.md). This board
tracks feature/work state, not correctness.

**Legend:** ✅ shipped · 🟡 partial · ⏸ deferred · 📋 planned.

## Open / backlog

This board records *state*, not the detailed work. Where the work itself lives:

- Feature direction and future epics → [ROADMAP.md](../plans/ROADMAP.md).
- Fix order, perf, testing, and security-posture hardening → [RELIABILITY_HARDENING.md](../plans/RELIABILITY_HARDENING.md) (wave 1, ZT-001…028, COMPLETE) and [HARDENING_2026-07.md](../plans/HARDENING_2026-07.md) (wave 2 — ZT-030…049 defects merged to main; arch/testability/perf work still open).
- Confirmed defects (with severity, location, and fix direction) → [KNOWN_ISSUES.md](KNOWN_ISSUES.md) — **ZT-030 … ZT-049 fixed** on branch `fix/zt-030-033-high-severity` (merged); none open.

## Shipped

The real, verified-working feature set of zyterm 1.7.0. Each line is grounded in `src/`; anything
absent or marked deferred below is not a working feature.

| Area | State | Notes |
|------|-------|-------|
| Framing | ✅ | `raw`, `cobs`, `slip`, `hdlc`, `lenpfx` via `--frame` (`src/proto/framing.c`); cycle live with `Ctrl+A F`. |
| CRC | ✅ | `none`, `ccitt`, `ibm`, `crc32` via `--crc`; cycle live with `Ctrl+A K`. |
| Full-screen programs | ✅ | `Ctrl+A v`, `--fullscreen` (`src/tui/fullscreen.c`, `src/proto/screen_filter.c`, [ADR-0011](../decisions/0011-full-screen-mode.md)). Checked with BusyBox `vi`, `less` and `top` on simulated ports. |
| Text at the board's speed | ✅ | `--protocol text`, `--pace`, and pastes of several lines (`src/loop/text.c`). Checked with a simulated board. |
| File transfer | ✅ | `Ctrl+A u` / `U`, `--send`, `--receive` (`src/loop/xfer.c`). XMODEM and YMODEM built in (`src/proto/xmodem.c`), ZMODEM through `lrzsz`. Checked both ways against `lrzsz` on simulated ports, not yet on a board. |
| Control lines, RS-485 | ✅ | `--dtr`, `--rts`, `Ctrl+A w`; `--rs485` (`src/serial/lines.c`). DTR/RTS checked against the Linux 16550 driver in QEMU, RS-485 against a simulated driver only. |
| Autobaud | ✅ | `--autobaud` flag and `Ctrl+A A` probe. |
| Port list | ✅ | Plain `zyterm` and `--list` (`src/tui/picker.c`, `port_list` in `src/serial/port_discover.c`). On macOS it shows names only. Tried with emulated USB adapters. |
| Reconnect & discovery | ✅ | On by default ([ADR-0004](../decisions/0004-reconnect-on-by-default.md)); `--no-reconnect`, `--port-glob`, `--match-vid-pid` (`src/serial/port_discover.c`). |
| Threaded reader | ✅ | `--threaded` SPSC ring reader (`src/loop/rx_thread.c`). |
| Line-ending mapping | ✅ | `--map-in` / `--map-out` (`none\|cr\|lf\|crlf\|cr-crlf\|lf-crlf`) — `src/proto/line_endings.c`. |
| Transports | ✅ | Local serial, `tcp://`, `telnet://` (`src/serial/transport.c`). |
| HTTP / SSE / WS bridge | ✅ | `--http`, `--webroot`, `--http-cors` (`src/net/http.c`). See security caveats below. |
| Prometheus metrics | ✅ | `--metrics <path>` UNIX socket (`src/net/metrics.c`). |
| Background sessions | ✅ | `--detach`, `--attach`, `--take`, `--sessions`, `--headless`, `Ctrl+A d` (`src/net/session.c`, `src/net/viewer.c`, [ADR-0012](../decisions/0012-background-sessions.md)). |
| Scripts | ✅ | `--script`, `--script-check`, `Ctrl+A z` (`src/ext/script.c`, [SCRIPTING.md](../reference/SCRIPTING.md)). The U-Boot and ESP32 examples are not tried on hardware. |
| CAN | 🟡 | `--can` with slcan adapters, CAN FD, `Ctrl+A i`, `--log-format candump` (`src/proto/can.c`, [ADR-0015](../decisions/0015-can-as-text.md)). Checked against simulated adapters only. Linux `can0` is not supported. |
| SWO text | 🟡 | `--itm` (`src/proto/itm.c`). Agrees with pyOCD's decoder on random streams; not tried with a real chip. |
| Wireshark export | ✅ | `--pcapng`, link type 250 (`src/log/pcapng.c`). Read back with tshark, including Modbus RTU and file transfers. |
| Endurance test | ✅ | `make soak` (`tests/soak/soak.py`): a minute in CI, 30 minutes weekly. |
| macOS | 🟡 | Beta. Built and tested in CI (`src/core/compat.c`, [ADR-0014](../decisions/0014-macos-beta.md)). Not tried with a real adapter. |
| AUR, Debian | 🟡 | Recipes in `packaging/` build in CI. Publishing needs the maintainer: [RELEASE.md](../ops/RELEASE.md#package-channels). |
| Output filter | ✅ | `--filter <cmd>` pipes RX through an external command (`src/ext/filter.c`). |
| Event hooks | ✅ | `--on-match /RE/=CMD`, `--on-connect`, `--on-disconnect`; `send:` action injects TX (`src/ext/hooks.c`). |
| History, snippets, finder | ✅ | `--history` saves per adapter (`src/ext/history.c`, [ADR-0016](../decisions/0016-history-on-disk-opt-in.md)); `Ctrl+A .` searches history and snippets (`src/tui/fuzzy.c`). |
| Values into a table | ✅ | `--extract` to CSV or JSON lines (`src/ext/extract.c`). |
| Saved settings | ✅ | Per adapter (`devices/<id>.conf`) and for every port (`config.conf`), loaded by themselves (`src/ext/profile.c`). |
| Profiles | ✅ | `--profile` / `--profile-save`, persisted at `~/.config/zyterm/<name>.conf`, inotify hot-reload (`src/ext/profile.c`, `profile_watch.c`). |
| Recording (asciinema) | ✅ | `--rec <file>` cast capture (`src/log/record_cast.c`). |
| Replay | ✅ | `--replay <file>` / `--replay-speed <x>`. |
| Logging | ✅ | `--log` with `text` / `json` (NDJSON) / `raw` formats + size rotation (`src/log/logio.c`, `log_json.c`). |
| Scrollback & search | ✅ | Ring buffer + plain-text search that ignores case unless the query has a capital (`search_match`, `src/tui/search.c` — *not* regex) + bookmarks (in-memory) — `src/log/scrollback.c`, `src/ext/bookmarks.c`. |
| Settings menu | ✅ | `Ctrl+A o` — 4 pages (serial / screen / keyboard / logging). |
| Clipboard | ✅ | In-app mouse selection, OSC 52, and native xcb clipboard (runtime `dlopen("libxcb.so.1")`) — `src/proto/clipboard.c`. |
| Device SGR filter | ✅ | Bounded SGR-only filter, **on by default**: device colour renders, OSC/cursor/title still neutralized; `--no-sgr` (or settings `E`) = strict deny-all. `src/proto/sgr_passthrough.c` (`sgr_feed`) → [ADR-0009](../decisions/0009-device-rx-sgr-only-filter.md). |
| KGDB passthrough | ✅ | `Ctrl+A G` raw passthrough; `~.` at the start of a line ends it. |
| Diff | ✅ | `--diff <a> <b>` (`src/ext/diff.c`). |
| Embedding API | ✅ | 7 exported symbols, `build/zyterm_embed.a` — see [EMBEDDING.md](../reference/EMBEDDING.md). |

## Deferred / stubbed

These are not working features. They are recorded here so they are never mistaken for shipped
functionality and never re-advertised in the README. Latent bugs in the dead paths are tracked in
[KNOWN_ISSUES.md](KNOWN_ISSUES.md).

| Item | State | Why / where |
|------|-------|-------------|
| epoll/splice fast path | ⏸ | **Removed 2026-07** — `src/serial/fastio.c` was entirely unwired dead code (no call site) and is deleted; the runtime uses `poll(2)`. Rationale in [ADR-0003](../decisions/0003-epoll-splice-fastpath-deferred.md); the old code is in git history if the `splice`-to-logfile idea is ever revived ([ROADMAP](../plans/ROADMAP.md)). |
| `rfc2217://` transport | ⏸ | Intentional stub: `transport_open()` `zt_die`s "NYI; use ser2net raw + tcp://" (`src/serial/transport.c`) → [ADR-0005](../decisions/0005-rfc2217-deferred.md). |
| Multi-pane | 📋 | **No code today** — the non-functional stub (`src/ext/multi.c`, file-static panes + a blocking read) was removed 2026-07. Real multi-pane is greenfield on the [ROADMAP](../plans/ROADMAP.md). |
| In-memory bookmarks | ⏸ | Lost on exit: they point into the scrollback of one session → [ADR-0006](../decisions/0006-in-memory-history-and-bookmarks.md). |

_Last updated: 2026-12-31._
