# Changelog

All notable changes to **zyterm** are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

> **[Unreleased] discipline:** record every user-visible change here in the
> same change that introduces it — don't defer it to release time.

## [Unreleased]

## [1.8.0] — 2027-01-02

### Added
- Homebrew: `brew install iskandarputra/zyterm/zyterm`, on Linux and on macOS (beta).
- Plain `zyterm` opens a list of serial ports with the name of each adapter. An adapter that is plugged in
  while the list is open appears at once. `--list` prints the same for scripts.
- `--extract '/temp=([0-9.]+)/=log.csv,temp'` writes values from the device's lines to a CSV or JSON lines file.
- Hooks get the groups of their regex as `ZYTERM_1` to `ZYTERM_9`.
- `--history` keeps the lines you send for the next session, in a private file per adapter. Off by default;
  nothing typed at a password prompt is kept (ADR-0016).
- Snippets: named commands in `~/.config/zyterm/snippets`. `Ctrl+A .` now searches them and the history,
  and shows ten results to choose from.
- `--protocol text` with `--send`, and `t` in the `Ctrl+A u` dialog, send a file line by line. `--pace 20ms`
  waits after each line, for boards that lose text while they are busy.
- Settings can come back by themselves: `Ctrl+A o`, then `s`, saves them for the connected adapter, and
  they load the next time it is used. `~/.config/zyterm/config.conf` holds defaults for every port.
  `--no-config` skips both.
- Profiles also hold echo, hex, timestamps, colours, hidden levels and mouse capture. Saving one keeps
  your comments in it.
- zyterm locks the port it opens, and says so when another program already has it. Before, both got a part
  of the data. `--no-lock` opens the port anyway.
- Releases come with `SHA256SUMS` and a build record signed by GitHub, for `gh attestation verify`.

### Changed
- `ZYTERM_MATCH` in a hook is now the first group of the regex, or the matched text, as documented in the
  source. It used to be the whole line, which is in `ZYTERM_LINE`.
- Pasting several lines keeps the screen live, and `Esc` stops it. It follows `--pace`. One pasted line
  waits in the input line for `Enter`, and control characters in a paste are no longer commands.
- A command-line flag now wins over `--profile` wherever it stands on the line, also after a reload.
- `make` sets the hardening flags itself (PIE, RELRO, stack protector, fortify), and `make release` no longer
  builds for the CPU of this computer only.

### Fixed
- The screen no longer freezes while zyterm reconnects to a `tcp://` or `telnet://` address (ZT-079).
- The "link lost" dialog says why a port can't be opened, if it is there.
- Saving a profile with `--log-format candump` read invalid memory (ZT-094), and a full disk could destroy
  a saved profile (ZT-095).
- `--threaded` no longer throws data away when it comes faster than zyterm can show it (ZT-097). The status bar
  entry `dropped` and the metric `zyterm_rx_dropped_bytes_total` counted that, and are gone.
- `--on-connect` and `--on-disconnect` always run. After a quick drop they could be skipped, and a server that
  hangs up at once is now called again once a second, not dozens of times (ZT-098).
- `--attach` no longer fails with "no answer" on a busy computer (ZT-099). A window that hangs for 2 seconds is
  still let go, but the message no longer says that the session ended.
- `--log-max-kb` no longer cuts a line in two, with a time stamp inside it (ZT-096).

## [1.7.0] — 2027-01-01

### Added
- `--dtr`, `--rts` and `Ctrl+A w` set or pulse the DTR and RTS lines. The choice survives a reconnect.
- `--rs485` turns on the kernel's RS-485 mode and names any option the driver ignores. Not yet tried
  on real hardware.
- `--itm` shows the text a Cortex-M chip prints on its SWO pin, and a guide covers RTT, Bus Pirate and
  logic analyzers. Not yet tried with a real chip.
- `--pcapng FILE` records both directions for Wireshark, which decodes Modbus RTU and other serial
  protocols in it.
- CAN and CAN FD through slcan adapters: `--can 500k` shows frames like `candump`, `Ctrl+A i` lists the
  IDs, `--log-format candump` writes a log other tools read. It only listens unless `tx` is given
  (ADR-0015). Not yet tried with a real adapter.
- macOS, as a beta: built and tested in CI, not yet with real adapters (ADR-0014). RS-485,
  `--match-vid-pid` and line-error counters stay Linux only.
- Recipes for Homebrew, the AUR and Debian in `packaging/`. None is published yet.
- Scripts: `--script FILE` or `Ctrl+A z` sends, waits for answers and decides. With `--dump` it runs
  without the interface and returns the script's status, `--script-check` finds mistakes, and
  `contrib/scripts/` has four examples (ADR-0013).
- `--attach` opens the whole interface with its history, `--take` moves it from another window,
  `--sessions` lists what runs, `--headless` starts a session without a window, `Ctrl+A d` detaches.
- Full-screen mode (`Ctrl+A v`, `--fullscreen`) for `vi`, `top` and menus on the board. `Ctrl+A V`
  sends the window size. Clipboard, title and window codes stay blocked (ADR-0011).
- Sending and receiving files: `Ctrl+A u` and `Ctrl+A U`, or `--send`, `--receive` and `--protocol`.
  XMODEM and YMODEM are built in, ZMODEM uses `lrzsz`. Transfers work over `telnet://`, show progress
  and can be cancelled (ZT-078).
- `--theme dark|light|mono`, `theme =` in profiles, and a theme row in the settings menu. A non-empty
  `NO_COLOR` selects `mono` (ADR-0010).

### Changed
- Environment `CFLAGS` no longer replace the flags the source needs, so packages can set their own.
- **`--detach NAME` now runs in the background** (ADR-0012). Closing the window or losing SSH no longer
  ends the session; `Ctrl+A q` does. A name that is in use is refused. Embedded use is unchanged.
- New status bar: no background fill, one accent colour, and amber or red only when something
  needs attention. It shows the short device name, line format, a live sparkline and the rate. On a
  narrow terminal the least important items are left out.
- Pop-ups have a thin border and no fill. The full key list (`Ctrl+A ?`) fits an 80×24 terminal and
  has pages on smaller ones.
- Only the log-level tag is coloured, not the whole line. Debug lines are dimmed. Lines the device
  colours itself are left alone.
- `--watch` highlights are darker and easier to read, and stay after scrolling.
- The empty input bar shows which keys are useful right now.
- Frames are drawn in one go on terminals with synchronized output, so there is less flicker.
- A thin line separates the status bar from the output on terminals with 12 or more rows.
- Quieter start-up message, prompts, log-level colours, timestamps, scrollbar and hex dump. Colours
  follow what the terminal supports: truecolor, 256, 16 or none.
- Search ignores case unless the search text contains a capital letter.
- Shell completions list every option, and no longer offer ones that never existed (`--hud`,
  `--jsonl` and others). `make flags-check` keeps them, `--help` and the CLI reference in step.

### Documentation
- Corrected the README comparison. `minicom` does reconnect, timestamp its log and open TCP
  connections, `tio --socket` shares a session. Rows where the other tools are ahead were added.

### Fixed
- The command menu no longer stays on screen behind the search and rename prompts (ZT-092).
- **The `.deb` starts on Ubuntu 22.04, 24.04 and Debian 12 again.** The 1.6.0 package needed a newer
  system than any of them (ZT-091).
- The status bar no longer overlaps itself or spills onto the output on narrow terminals (ZT-080).
- The throughput sparkline and the count of lost `--threaded` bytes, both documented, are now
  actually shown (ZT-081).
- The search and rename prompts stay visible while you type (ZT-083).
- The cursor came back hidden after closing a pop-up (ZT-084).
- The key list was 34 rows tall, so most of it was cut off on a 24-row terminal (ZT-085).
- Settings called the 16-bit CCITT and IBM checks "CRC-8" and "CRC-16", and showed letters on rows
  where no key works (ZT-086).
- `--watch` highlights disappeared when the screen was redrawn (ZT-087).
- A search match on the newest line is visible, and `n`/`N` keep working there (ZT-089).
- Pieces of the scrollbar no longer move up the live view (ZT-090).
- Live output no longer draws over the command finder and the bookmark list (ZT-088).
- The start-up message is included in `--rec` recordings (ZT-082), and the first frame no longer
  shows a nonsense uptime.

## [1.6.0] — 2027-01-01

Full source audit: **27 defects** fixed (ZT-051 … ZT-077, see
[KNOWN_ISSUES](docs/tracking/KNOWN_ISSUES.md)).

### Fixed
- `--filter`, `--metrics` and `--detach` no longer read freed memory at startup.
- `tcp://` and `telnet://` sessions reconnect when the peer closes, instead of using 100% CPU.
- `--metrics PATH` no longer deletes a regular file at PATH; renaming a log no longer
  overwrites an existing file.
- UTF-8-encoded C1 controls from a device are neutralized like raw ones.
- `--attach` shows device output.
- XMODEM/YMODEM engines interoperate with `lrzsz` (still no UI entry point).
- Crashes produce a core dump again.
- The screen is repainted after a resize, popup or `Ctrl+A` command.
- `--mute-dbg`/`--mute-inf`, `~.`, bookmark jump/delete, and data bits/parity/stop bits in the
  settings menu now work.
- Search `n` moves to the next match; keys are no longer lost during key repeat or mouse drags;
  scrollback position, selection and bookmarks stay on their text while data arrives.
- Input piped to stdin is sent before exit.

### Changed
- **`--log-format json` files contain only JSON records, and `raw` files only the received
  bytes.** Both used to contain timestamped text as well.
- **`--on-match`, `--watch` and `ZYTERM_LINE` see the line without the `[HH:MM:SS.mmm]` prefix.**
  Remove any workaround for the prefix from existing patterns.
- `--mute-*` hides lines on screen; log files keep them.
- `--replay` plays at about 10 kB/s at speed 1.0. It used to be about 40 MB/s at best;
  use `--replay-speed 0` for full speed.
- Each decoded frame starts a new line.
- `--dump` ignores `--http`, `--metrics`, `--filter`, `--detach` and `--threaded` with a warning,
  and applies `--map-in`.
- `--profile` can supply the device; a missing profile prints a warning.
- Startup notices go to stderr, so they no longer end up in `--dump` output.

### Performance
- Rendering plain text is about 6x faster, and text logging needs far fewer system calls.
- HTTP and `--filter` output respond in milliseconds instead of up to 500 ms.

## [1.5.0] — 2026-07-04

Reliability-hardening release (wave 2) plus profile round-trip completeness. A
second multi-agent source review fixed **21 defects** (ZT-030 … ZT-050, including
a fuzzer-discovered XMODEM-receive hang); the operator HTTP bridge was corrected
and split into small units; and the test/CI foundation gained fuzz targets for
every hostile-input parser, a thread-sanitizer leg, and a coverage-ratchet gate.
No config or CLI break — 1.4.0 profiles load unchanged.

### Added
- **Profiles persist the full runtime config.** `flow` (`none`/`rtscts`/`xonxoff`),
  the `--watch` patterns, `watch_beep`, and the F1..F12 macros now round-trip
  through profile save/load alongside the serial/framing/log keys. (`src/ext/profile.c`)
- **HTTP bridge robustness.** `POST /tx` waits for a `Content-Length` body split
  across TCP segments (413 if oversized); `/ws` sends binary frames so non-UTF-8
  device bytes no longer drop the socket; idle/half-open SSE/WS peers are reaped;
  oversized request headers get a 431. (`src/net/http*.c`)

### Changed
- **Autobaud** requires a printable-score threshold before locking instead of
  picking the least-bad rate, and recovers cleanly on failure. (`src/serial/autobaud.c`)
- Device RX neutralizes standalone C1 (`0x80–0x9F`) control bytes under the same
  default-deny policy as C0/ESC. (`src/render/render.c`, INVARIANTS §6)

### Removed
- **The inert "OSC 8 hyperlinks" settings toggle (ZT-019).** It flipped a flag
  nothing read (the rewriter had zero call sites), so it and the dead
  `osc8_rewrite()` were removed rather than left misreporting On/Off. The
  Pause/Auto-reconnect settings keys are unchanged.

### Fixed
- **`--profile-save NAME /dev/tty…` crash (ZT-030)** — it freed a non-heap argv
  pointer on exit; the device string is now heap-owned.
- **Fuzzy-history injection out-of-bounds (ZT-031)** — the Enter path now resets
  `sent_len`, restoring the editing invariant.
- **`--filter` could freeze the UI (ZT-032)** — the filter child's stdin is
  non-blocking, so a slow filter no longer blocks the event loop.
- **Embedded `--threaded` use-after-free (ZT-033)** — every exit path now stops
  the reader thread before the stack `zt_ctx` goes away.
- **XMODEM receive could hang forever (ZT-050)** — a corrupt block-number
  complement now NAKs and reads the retransmission instead of spinning the modal
  loop (found by the new XMODEM fuzz target).
- Plus JSONL log truncation (ZT-040), a HUD buffer clamp (ZT-042), a bounded
  connect timeout (ZT-037), and several fd-leak / error-handling gaps
  (ZT-045/046/047/048/049). Full list: [KNOWN_ISSUES](docs/tracking/KNOWN_ISSUES.md).

### Internal
- `net/http.c` split into six focused units behind a private header; the
  scrollback ring recycles per-line allocations instead of malloc-per-line;
  module layering is compiler-enforced (`make layering-check`); new libFuzzer
  targets (framing / xmodem / http), a thread-sanitizer CI job, and a
  `make coverage` ratchet gate (baseline 33%). Dead code (`fastio.c`, `multi.c`,
  `osc8_rewrite`) deleted.

## [1.4.0] — 2026-06-13

Device-output rendering. Device-emitted SGR colour now renders by default through
a new bounded SGR-only filter — coloured logs (`<wrn>`/`<err>`) show in colour out
of the box, while OSC 52 clipboard writes, title injection and cursor/erase escapes
are still neutralized, so the v1.3.0 security posture ([INVARIANTS §6](docs/invariants/INVARIANTS.md))
holds. `--no-sgr` selects the strict deny-all mode, and shell completion-candidate
listings keep their column alignment (the device's cursor-forward padding is
rendered as spaces instead of `^[[nC` litter). Fixes the mislabeled/unsafe
`sgr_passthrough` (ZT-029).

### Changed
- **Device SGR colour now renders by default (ADR-0009).** Level-coloured device
  logs (`<wrn>` yellow, `<err>` red, …) show in colour out of the box instead of
  as inert `^[[1;33m` caret text. This is done through a new **bounded SGR-only
  filter**: only well-formed `CSI … m` sequences pass; OSC 52 clipboard writes,
  title injection, cursor/erase and every other escape are still neutralized, so
  the [INVARIANTS §6](docs/invariants/INVARIANTS.md) safety posture holds. Pass
  `--no-sgr` (or toggle `E` in the settings screen) for the strict deny-all mode.
  Cursor-forward (`CSI n C`, which shells use to align completion-candidate
  listings into columns — e.g. `foo ESC[6C bar`) renders as n spaces
  so the columns stay aligned, instead of showing `^[[nC` litter. Full raw
  passthrough (`Ctrl+A G`) is unchanged. (`src/render/render.c`,
  `src/proto/sgr_passthrough.c`)

### Fixed
- **"SGR passthrough" was mislabeled and unsafe (ZT-029).** The flag disabled
  escape neutralization *wholesale* (it shared the `raw_ok` gate with full raw
  passthrough), so turning it on forwarded OSC/title/cursor sequences too — and
  the `sgr_filter()` meant to isolate SGR was dead, no-op code. It is now a real,
  bounded, unit-tested SGR-only parser (`sgr_feed`); the parameter whitelist
  (`0-9 ; :`) rejects private-marker sequences such as `CSI ? 1 m`, and the fixed
  parameter buffer cannot overrun. (`src/proto/sgr_passthrough.c`)

## [1.3.0] — 2026-06-13

Security-audit closeout. Closes the 28-defect source-review audit recorded
2026-06-03 — the unauthenticated `POST /tx` device-command path, hostile-device
RX driving the operator's terminal, world-reachable IPC sockets, and a long tail
of silent-failure, bounds, and memory-leak fixes — adds opt-in `--http-token`
bridge auth, makes the cold-start path wait for the device instead of aborting,
and rebuilds `docs/` into a source-verified, kind-based tree.

### Added
- **`--http-token <tok>`.** When set, the HTTP bridge requires
  `Authorization: Bearer <tok>` on the state-changing routes `POST /tx` and
  `POST /api/send` (`401` otherwise). Without it the bridge stays
  anonymous-but-origin-pinned, so the built-in web UI keeps working. (ZT-004)

### Security
- **Unauthenticated `POST /tx` → device command execution (ZT-004).** Any web
  page the operator visited could push bytes to the serial line cross-site
  (CORS simple request) or via DNS rebinding. The write routes now pin
  `Host`/`Origin` to a loopback literal and, with `--http-token`, require a
  bearer token; `cors_block` no longer advertises `POST` to `*`. (`src/net/http.c`)
- **Hostile device RX could drive the operator's terminal (ZT-003).** Device
  output was echoed verbatim (only `\r` stripped), so a device could write the
  operator's clipboard (OSC 52), set the title, or spoof the screen. ESC and
  other C0/DEL controls are now neutralized to inert `cat -v` caret notation on
  the default render path; raw escapes need the explicit `passthrough` /
  `sgr_passthrough` opt-in. (`src/render/render.c`)
- **WebSocket / SSE read the live RX stream cross-origin (ZT-013).** The `/ws`
  upgrade and `/stream` now validate `Origin`/`Host` before streaming.
- **Local IPC sockets were world-reachable (ZT-012, ZT-028).** The detach
  socket moves to `$XDG_RUNTIME_DIR`, both the detach and metrics sockets are
  created `0600`, and each verifies the peer's uid via `SO_PEERCRED`.
  (`src/net/session.c`, `src/net/metrics.c`)

### Fixed
- **Web view truncated RX bursts at 4 KiB (ZT-007).** SSE/WS broadcast now
  iterates the whole payload in ≤4096-byte segments. (`src/net/http.c`)
- **Fuzzy finder was entirely non-functional (ZT-008).** It scanned history
  from index 0 (always NULL) and keystrokes were never routed to it; it now
  scans from index 1 and `handle_stdin_chunk()` drives it. (`src/tui/fuzzy.c`,
  `src/loop/input.c`)
- **Dead WebSocket peers leaked connection slots (ZT-009, ZT-017).** A failed
  frame write is detected and the peer closed, so 16 ungraceful disconnects no
  longer DoS the bridge. (`src/net/http.c`)
- **Silent failures hardened:** log-rotation `rename`/`open` errors now warn
  (ZT-010); a non-blocking metrics scraper can't stall the loop (ZT-024); a
  flow-controlled `--webroot` transfer isn't truncated on `EAGAIN` (ZT-011); a
  signal no longer drops filter bytes (ZT-015); an OOM TX flashes "TX dropped"
  (ZT-025); a hung-up serial port is drained before reconnect (ZT-027).
- **Memory/bounds correctness:** the X11 clipboard worker NULL-checks its
  allocation (ZT-014); `osc8_rewrite`'s bound reserves the doubled URL length
  (ZT-019); `encode_cobs` reserves the true COBS worst case (ZT-021); a
  zero-length LENPFX frame dispatches without swallowing the next byte (ZT-022);
  the fuzzy selection clamp leaves NUL room (ZT-023).
- **`--http` port is range-validated** with `strtol` (1–65535) instead of an
  unchecked `atoi` (ZT-020). (`src/main.c`)
- **Early-return memory leaks consolidated (ZT-018).** `--replay`/`--attach`/
  `--diff`/`-h`/`-V`/`--profile-save` free every parse-owned field via a single
  `cleanup_ctx()` helper. (`src/main.c`)
- **Heap corruption on profile hot-reload / USB replug (ZT-001, ZT-002).**
  `c->serial.device` was sometimes a borrowed `argv` pointer yet was
  `free()`d as if heap-owned — by `profile_load()` on an inotify reload and
  by `port_rediscover()` on reconnect — causing an abort or heap corruption.
  The device string is now always heap-owned (duplicated at assignment,
  freed once on exit); this also closes the related startup leak (ZT-016).
  (`src/main.c`, `src/ext/profile.c`, `src/serial/port_discover.c`)
- **Device stranded after a failed interactive autobaud (ZT-005).** A failed
  `Ctrl+A A` left `serial.fd == -1` with no recovery path (RX silently dead,
  HUD still "connected"); it now drives the reconnect flow like `Ctrl+A r`.
  (`src/loop/input.c`)
- **UI hang on filter teardown (ZT-006).** `filter_stop()` no longer issues a
  blocking `waitpid()` from the event loop — it reaps with a short grace
  window then escalates to `SIGKILL`. (`src/ext/filter.c`)
- **UI hang on a flow-controlled serial write (ZT-026).** Outgoing writes now
  bound their `EAGAIN` retry with a progress-resetting stall deadline and
  report "TX stalled" instead of looping forever. (`src/loop/send.c`)

### Documentation
- **ADR-0007 (HTTP bridge auth model)** and **ADR-0008 (device RX escape
  default-deny)** record the *why* behind the two security decisions above;
  `INVARIANTS §6/§7` and `SECURITY.md` now reflect the enforced behaviour, and
  the man page gained a `SECURITY` section.
- **Docs rebuilt into a kind-based `docs/` tree.** Documentation is now
  organized by *kind* rather than topic: `reference/` (how it works now),
  `guide/` (task-oriented learning), `invariants/`, `decisions/` (ADRs),
  `design/`, `plans/`, `tracking/`, `ops/`, and `archive/`. A router at
  `docs/README.md` maps the layout. `CONTRIBUTING.md` and `SECURITY.md` now
  live at the repository root.

### Known issues
- A source-review audit (recorded 2026-06-03) catalogued **28 defects**, all
  now fixed on this branch — see **Security** and **Fixed** above and the full
  Resolved table in `docs/tracking/KNOWN_ISSUES.md`. The remaining
  advertised-but-dead paths (OSC 8 hyperlinks, the epoll/splice fast path,
  multi-pane) are tracked in `docs/tracking/STATUS.md`, not as defects.

## [1.2.0] — 2026-05-23

Reliability + UX audit. Hunts a long-standing deadlock that left zyterm
unresponsive after a USB unplug, finishes wiring `--threaded` (which
shipped half-implemented), opens up the disconnect popup so scrollback
keeps working, removes several dormant bug classes (HTTP slowloris,
XMODEM padding, framer state bleed between panes, ASan SEGV in the
glibc symbol pin), and brings every documented `--help` flag in line
with what the code actually does.

### Fixed
- **Ctrl+A X deadlock after USB unplug.** Three inner stdin-read loops
  (`run_reconnect_loop`, both replay loops) lacked the "short read →
  break" guard the main loop has. After the kernel queued bytes from a
  single keypress, the loop's second blocking `read()` on raw-mode stdin
  (VMIN=1, no `O_NONBLOCK`) hung indefinitely — so `zt_g_quit` was set
  but never observed. Adds the missing short-read break + EOF/EINTR
  handling at all three sites. (`src/ext/reconnect.c`,
  `src/loop/runtime.c`)
- **Disconnect popup blocking scrollback.** The centred "device link
  lost" modal owned the screen; PgUp / PgDn / mouse selection /
  Ctrl+A / search were all swallowed. The popup now auto-hides as soon
  as `sb_offset > 0` and the wait loop honours `sb_redraw`/`ui_dirty`,
  so the user can review what was on screen before the unplug, copy
  text, search, and bookmark — everything except keys that need a live
  serial fd (Ctrl+A a / A / b are politely refused). A persistent
  amber `◆ DISCONNECTED` pill in the HUD keeps the state visible even
  when the modal is hidden. Returning to bottom restores the modal.
  Reconnect doesn't yank the view away from a user mid-scroll — flashes
  `✓ reconnected` instead. (`src/ext/reconnect.c`, `src/loop/input.c`,
  `src/tui/hud.c`, `src/zt_ctx.h`)
- **Ctrl+A k / ? popup stuck on screen.** The keybind help popup set
  `popup_active = true` so the main loop's repaint pass was suppressed
  — but no key was wired to dismiss it, and Esc only cleared the input
  buffer. The footer hint "Esc to close" was a lie. Adds
  `tui.keybind_visible`; any subsequent key dismisses the popup and is
  consumed. Hint now reads "any key to close". (`src/loop/input.c`,
  `src/tui/hud.c`)
- **RX-thread fd race (`--threaded`).** The worker read directly from
  `c->serial.fd` while the main thread could close + reopen it (manual
  reconnect, autobaud, hot-unplug). Window for `read()` from a recycled
  fd → garbage bytes (or worse, the contents of another fd) into the
  ring. Worker now owns a private `dup(2)` of the fd; `rx_thread_pause`
  / `rx_thread_unpause` helpers bracket every fd swap site so the
  worker is cleanly stopped and restarted across the close+reopen.
  Memory orders on the running flag tightened to release/acquire; fd
  leak on `pthread_create` failure fixed. (`src/loop/rx_thread.c`,
  `src/serial/autobaud.c`, `include/zyterm/internal/loop.h`)
- **`--threaded` half-wired.** Previously the worker filled an SPSC
  ring that nobody drained, and *both* threads read from the same fd
  in parallel. Main loop now polls `spsc_wake_pipe[0]` and drains via
  `rx_thread_drain` when threaded mode is on, with `serial.fd` kept in
  the poll set with `events=0` for unplug detection only.
  (`src/loop/runtime.c`)
- **HTTP slowloris stall.** `accept_and_classify` busy-waited up to
  200 ms (`20 × usleep(10ms)`) for the request headers, blocking the
  whole UI/serial loop per slow client. Rewritten as
  `accept_one` (non-blocking accept) + per-connection HC_NEW slots
  pumped by `http_tick` with a 5 s header-read timeout. UI no longer
  freezes. (`src/net/http.c`)
- **HTTP `snprintf` truncation reads past stack buffer.** Eight call
  sites used the `int` return of `snprintf` directly as a `write()`
  length. On truncation the return is the would-be length, so the
  kernel read past the buffer and emitted attacker-influenced bytes to
  the network. Adds `snprintf_len` clamp and applies at all sites.
  (`src/net/http.c`)
- **XMODEM receiver wrote trailing 0x1A pad bytes.** The standard
  XMODEM block size is 128 and the last block is zero-filled with
  0x1A (CP/M SUB). The receiver wrote them verbatim, so files always
  ended with garbage and the size was rounded up to a 128-byte
  boundary. Now buffers one block ahead and trims trailing 0x1A on
  EOT. `fwrite` and `fclose` return values are checked so a full disk
  surfaces as an error instead of a silently truncated file.
  (`src/proto/xmodem.c`)
- **ZMODEM relay could hang on a wedged child.** Serial-side
  EOF/POLLHUP wasn't an exit condition for the relay loop, and the
  final `waitpid` was unbounded. Now exits on either side closing;
  child is reaped with a bounded SIGTERM → SIGKILL fallback (~4 s
  worst case). (`src/proto/xmodem.c`)
- **Framer file-static state.** `feed_cobs` and `feed_len16` kept
  decoder state in file-statics — `framing_reset()` couldn't clear it
  on mode change, and the multi-pane code shared the same statics
  across panes (frames bled between devices). State moved into
  `c->proto`. Defensive `wr > rd` guard added against malformed COBS.
  (`src/proto/framing.c`, `src/zt_ctx.h`)
- **F-key parser dropped trailing bytes.** When a terminal coalesced
  an F-key escape sequence with the next keystroke into a single
  `read()`, the trailing key was silently lost. `fkey_index_consume`
  now returns the prefix length so `handle_escape_seq` can re-dispatch
  the remainder. (`src/proto/macros.c`, `src/loop/input.c`)
- **`sig_crash` longjmp from fault signals was unsafe.** `siglongjmp`
  out of SIGSEGV / SIGBUS / SIGFPE-fault back into running host code
  is C-language UB — the heap is suspect and the next `malloc`/`free`
  double-faults. Restricted embed-host recovery to SIGABRT/SIGFPE.
  Memory-fault signals now restore the terminal and re-raise so the
  process dies cleanly with a known exit status. (`src/core/core.c`)
- **`profile_watch_tick` could walk past the inotify event buffer.**
  Defensive bounds check and `strnlen` before `strcmp` on `ev->name`.
  (`src/ext/profile_watch.c`)
- **`selection_copy` 256 KB cap math could underflow.** The
  saturating arithmetic was fragile against a future change that
  allowed `len + 1 > kMaxSel`. Hardened with explicit `room` calc.
  (`src/log/scrollback.c`)
- **`reconnect_attempt` recursion via Ctrl+A r during disconnect.**
  Pressing Ctrl+A r from inside the disconnect popup would re-enter
  `run_reconnect_loop`, leaking the inner fd on success. Now
  short-circuits to a `set_flash("retrying…")` and lets the existing
  wait-loop tick do the actual retry. (`src/loop/input.c`)
- **`--profile-save NAME` was wired to `session_detach`.** The handler
  stored the name in `net.session_name` instead of calling
  `profile_save` — so the documented "snapshot and exit" instead
  silently tried to detach as a session named NAME. Now actually saves
  to `~/.config/zyterm/NAME.conf` and exits. (`src/main.c`)
- **`Ctrl+A ?` did nothing.** The connect banner and `--help` both
  advertised `Ctrl+A ?` → help but no handler existed; `?` now aliases
  `k`. (`src/loop/input.c`)
- **Compact key list in `--help` lied.** The one-liner
  `(q x p e c h t b s f r / a ?)` listed `?` (didn't exist) and omitted
  ~14 keys that did. Replaced with a pointer to the actual help popup
  plus six high-traffic shortcuts. (`src/main.c`)
- **ASan SEGV in `strtol` from `atoi("230400")`.** The glibc symbol
  pin (`.symver __isoc23_strtol → strtol@GLIBC_2.2.5` — needed so
  binaries built on 24.04 still run on 22.04) bypassed the
  AddressSanitizer / ThreadSanitizer / MemorySanitizer interceptors,
  which are keyed on the modern `GLIBC_2.38` symbol. SEGV on the
  fabricated pointer `0x303034303332` (ASCII bytes of the input
  string). The pin is now skipped under any sanitizer
  (`__SANITIZE_ADDRESS__` / `__SANITIZE_THREAD__` / clang
  `__has_feature`). Sanitizer builds are dev-only and don't need
  old-glibc portability. (`src/zt_internal.h`)
- **`--autobaud` was broken.** The flag set `serial.baud = 0` as a
  sentinel, but `setup_serial` would then call `set_custom_baud(fd, 0)`
  and `zt_die`. Now opens at 115200 first, then runs `autobaud_probe`
  to discover the right rate. (`src/main.c`)
- **`--epoll` was a no-op stub.** `fastio_init` was never called from
  anywhere. Flag removed from the parser. (`src/main.c`)

### Added
- **Wired-up `--threaded` mode.** Documented in `--help` ADVANCED I/O.
  Worker thread drains serial into a 1 MiB SPSC ring; main thread
  consumes via wake-pipe poll. Designed to reduce UART-latency jitter
  at ≥ 1 Mbaud. (`src/loop/rx_thread.c`, `src/loop/runtime.c`)
- **`--help` honesty pass.** Surfaced previously-hidden flags in five
  new sections: `LOGGING & CAPTURE` (added `--log-format`,
  `--mute-dbg`, `--mute-inf`), `FRAMING & CRC` (`--frame`, `--crc`),
  `ADVANCED I/O` (`--threaded`, `--autobaud`), `HTTP & STREAMING`
  (`--http`, `--webroot`, `--http-cors`, `--metrics`),
  `SESSIONS & INTEGRATION` (`--detach`, `--attach`, `--filter`,
  `--diff`), `CLIPBOARD` (`--osc52`, `--no-osc52`). Three new
  examples in the footer. (`src/main.c`)
- **HUD `◆ DISCONNECTED` pill** while reconnect loop runs.
  (`src/tui/hud.c`)
- **`zt_cached_hhmmss`** helper. The render path's per-line
  `localtime_r` + per-field `snprintf` was hot at ≥ 500k baud / 1000+
  lines/sec; now cached on the second boundary. (`src/core/core.c`)

### Changed
- **CI matrix is Linux-only.** macOS dropped — zyterm targets Linux
  serial surfaces (termios2, inotify, `/sys/class/tty` USB discovery)
  and we don't ship macOS binaries. Both gcc and clang are still in
  matrix, both with and without ASan+UBSan. Per-job (`timeout-minutes:
  15`) and per-step timeouts added; `timeout(1)` belt-and-braces
  around the actual test/smoke invocations.
  (`.github/workflows/ci.yml`)
- **GitHub Actions bumped off Node 20.** `actions/checkout@v4 → v5`,
  `actions/upload-artifact@v4 → v5`, `actions/download-artifact@v4 →
  v5`. The transitive Node-20 dep via `awalsh128/cache-apt-pkgs-action`
  was removed by inlining `apt-get install`.
  (`.github/workflows/ci.yml`, `.github/workflows/release.yml`)
- **Whole-tree clang-format pass.** The format-check guard had been
  drifting on `main` for a while; now clean against clang-format-18+.

## [1.1.3] — 2026-04-21

Patch release to align the tagged release with `main` after a follow-up
warning cleanup.

### Fixed
- **USB port discovery build warnings** — `src/serial/port_discover.c`
  now bounds-checks sysfs attribute path construction for `idVendor`
  and `idProduct`, which removes fortified `snprintf` truncation
  warnings on strict Linux builds without changing runtime behaviour.

## [1.1.2] — 2026-04-21

Linux feature push: hooks, hot-reload, asciinema recording, TCP/Telnet,
USB hot-plug discovery, line-ending mapping. Plus a deep multi-chapter
tutorial book and a real test suite (208 unit + 11 e2e + 20 pty).

### Added
- **Event hooks** — three new flags fire shell actions in response to
  session events: `--on-match '/REGEX/=ACTION'` (POSIX ERE, matched
  per line after reassembly), `--on-connect ACTION`, and
  `--on-disconnect ACTION`. Each flag can be passed multiple times.
  Actions run under `/bin/sh -c` with stdin redirected to `/dev/null`,
  so `>`, `|`, `&&`, environment substitution and shell built-ins all
  work. An `ACTION` prefixed with `send:` is instead injected back
  down the TX path (with the usual `\n`/`\r`/`\xHH` escape expansion),
  enabling match→respond automation like `--on-match '/login:/=send:root\n'`.
  Child processes are reaped non-blocking (`waitpid(WNOHANG)`) once
  per main-loop tick; up to 32 simultaneous children tracked. Each
  hook is individually rate-limited to 100 ms between fires to tame
  pathological chatter. Four env vars are set in the child:
  `ZYTERM_PORT`, `ZYTERM_BAUD`, `ZYTERM_LINE` (full matched line),
  `ZYTERM_MATCH` (the raw pattern). Works in both interactive and
  `--dump` modes.
- **Config hot-reload** — `--profile NAME` now auto-watches the
  resolved profile file (`$XDG_CONFIG_HOME/zyterm/NAME.conf` or
  `~/.config/zyterm/NAME.conf`) via Linux **inotify** and re-applies
  the profile on every edit. Watching the *parent directory* (not the
  file itself) means atomic-rename writers — vim, neovim, helix,
  vscode, `sponge`, `cp/mv` — survive the inode swap. A 200 ms debounce
  coalesces editors that fire CREATE + CLOSE_WRITE + MOVED_TO in
  rapid succession on `:w`. Runtime-safe keys (macros, watch
  patterns, line endings, log level) take effect instantly; non-
  runtime-safe keys (baud, device, framing) are loaded into context
  and surfaced via a scrollback notice ("take effect on next
  reconnect"). Cheap when not in use: zero-overhead non-blocking
  drain on the inotify fd in the existing main-loop tick block, no
  extra threads.
- **Asciinema cast v2 session recording** — `--rec session.cast` taps
  every byte the renderer is about to emit (single static callback
  registered on the shared stdout output buffer in `core.c`) and
  writes a standards-conformant `.cast` file: a JSON header line
  (`{"version":2,"width":W,"height":H,"timestamp":T,"env":{TERM,SHELL},
  "title":"zyterm <ver>"}`) followed by `[t_seconds,"o","data"]`
  events with `\b\f\n\r\t`, backslash, double-quote, and `\u00XX`
  control-byte escaping. Plays back with `asciinema play file.cast`,
  embeds in the asciinema web player, and round-trips through `agg`
  to GIF/SVG. Works in both interactive mode (records the rendered
  TUI: scrollback, HUD, colour passthrough) and `--dump` mode
  (records raw RX from a serial / TCP transport — perfect for
  shareable bug repros). File is line-buffered so a Ctrl+C still
  leaves a parseable artefact on disk.
- **Man page and shell completions.** `docs/zyterm.1` (groff), plus
  `contrib/completions/{zyterm.bash,_zyterm,zyterm.fish}`. `make install`
  now lays them down under `$MANDIR`, `$BASHCOMPDIR`, `$ZSHCOMPDIR`,
  `$FISHCOMPDIR` (all overridable). Completions know the option list,
  baud-rate / parity / EOL-mode value sets, common USB VID:PID examples,
  and offer `tcp://` / `telnet://` / `rfc2217://` for the positional
  device argument.
- **TCP / Telnet transport** — `<device>` may now be a network URL:
  `tcp://host:port`, `telnet://host:port`, or `rfc2217://host:port`
  (the last is stubbed with an actionable error pointing at the
  ser2net raw-mode workaround). Lets zyterm talk to remote serial
  servers (ser2net, esp-link, USB-IP, SSH-tunneled tty) the same way
  it talks to a local `/dev/ttyUSB0`. TCP defaults to `TCP_NODELAY`
  + `SO_KEEPALIVE` + non-blocking; `telnet://` adds passive IAC
  negotiation (escape outgoing `0xFF`, strip incoming
  WILL/WONT/DO/DONT and sub-negotiations). Baud / parity flags are
  silently ignored on socket transports.
- **`--port-glob` / `--match-vid-pid`** — USB hot-plug-aware port
  discovery. `--port-glob "/dev/ttyUSB*"` re-resolves the device path
  on every reconnect attempt, so an FT232 / CH340 that comes back as
  a different `ttyUSBn` after a replug is found again automatically.
  `--match-vid-pid 0403:6001` filters discovered ports by USB
  vendor:product (sysfs walk; no libudev dependency). Either flag
  alone makes the positional `<device>` argument optional — handy for
  `zyterm --match-vid-pid 1a86:7523` to "open whatever CH340 is
  plugged in right now".
- **`--map-out` / `--map-in`** — line-ending translation between host and
  device. Modes: `none | cr | lf | crlf | cr-crlf | lf-crlf`. Streaming,
  stateful (CRLF coalescing survives chunk boundaries), wired through
  both TX (`trickle_send` / `direct_send`) and RX (`rx_ingest`) paths,
  so logging, JSONL, HTTP/SSE and the renderer all see the same
  normalised stream. Persisted by `--profile-save`. Resolves the
  most-reported minicom-parity gap (Windows-firmware devices that
  expect CRLF, RTOS shells that expect bare CR).
- `CHANGELOG.md` (this file) and `.github/` issue / PR templates.
- **Modern, color-aware `--help` layout** — banner, section headers,
  per-row aligned columns, ANSI palette that auto-disables on
  `NO_COLOR`, `TERM=dumb`, or non-TTY stderr.
- **Deep tutorial book** under `docs/tutorial/` (10 chapters, ~1500
  lines): install, first session, logging, profiles, hooks, recording,
  recipes, troubleshooting, full reference. Cross-linked from
  `README.md` and `docs/USER_GUIDE.md`.
- **USER_GUIDE first-5-minutes** quickstart and new-flag rows for
  `--rec`, `--profile`, `--on-*`, `--port-glob`, `--match-vid-pid`,
  `--map-out`, `--map-in`.
- **README comparison table** vs minicom / picocom / screen / tio /
  PuTTY.

### Fixed
- `--on-match '/REGEX/=ACTION'` parser now scans forward for the `/=`
  separator instead of using `strrchr`, so `ACTION` values that
  contain `/` (paths, sed expressions, etc.) are no longer mis-split.
- `docs/USER_GUIDE.md` profile example now uses real, parser-supported
  keys. The previous example listed `log-dir`, `watch`, `macro` —
  the parser silently ignored those keys, so users editing the
  example saw no effect. Real keys are documented in
  `docs/tutorial/04-profiles.md`.
- Removed phantom `--list` flag reference from `USER_GUIDE.md` (no
  such flag exists; use `ls /dev/tty*` + `dmesg`).

### Tests
- **208 unit tests** (`tests/unit/test_subsystems.c`) covering the
  hooks parser, asciinema cast writer, profile inotify watcher, and
  the existing CRC / log-level / OSC8 / sparkline subsystems.
- **11 e2e tests** (`tests/integration/test_e2e_hooks.c`) drive the
  real `./zyterm` binary against a TCP listener with `fork+exec`
  hook actions and a 100 ms rate-limit assertion.
- **20 pty tests** (`tests/pty/pty_harness.c`) — pre-existing.
- Total **239/239 passing**. Run with `make -C tests run`.

## [1.1.1] — 2025-01

### Fixed
- **Scrollback selection alignment** — mouse selections in scrollback
  now line up correctly when the `--ts` timestamp gutter is hidden,
  matching the visible layout.

### Changed
- **libxcb is no longer a build dependency.** The X11 clipboard owner
  is loaded at runtime via `dlopen("libxcb.so.1")`, so packages can
  ship a single `.deb` that runs on minimal hosts (no X) and
  graphical hosts alike. `--no-osc52` users are unaffected.

### Released
- Debian package: `zyterm_1.1.1_amd64.deb`
  ([GitHub Release](https://github.com/iskandarputra/zyterm/releases/tag/v1.1.1))

## [1.2.0-dev → 1.1.1] — internal

Pre-release work that became part of 1.1.1:

### Added
- HTTP/SSE/WS bridge (`--http`, `--webroot`, `--http-cors`)
- Detach / attach sessions (`--detach`, `--attach`)
- Saved profiles (`--profile`, `--profile-save`)
- OSC 52 selection-to-clipboard (on by default; `--no-osc52` to disable)
- OSC 8 hyperlink rendering
- ANSI SGR pass-through for device-emitted colour
- KGDB / gdbserver raw passthrough mode
- Frame decoders: COBS, SLIP, HDLC, length-prefix (`--frame`)
- CRC modes: CCITT, IBM, CRC32 (`--crc`)
- Filter subprocess (`--filter "jq ."`)
- Metrics socket (`--metrics`)
- JSONL log format (`--log-format json`)
- Bookmarks, log-level mute, fuzzy command palette
- Diff mode (`--diff a.log b.log`)
- Threaded RX (`--threaded`) and epoll fast path (`--epoll`)
- Autobaud (`--autobaud`)
- Replay (`--replay`, `--replay-speed`)

## [1.0.0] — 2025-01

Initial public release.

### Core
- termios2 / `BOTHER` for arbitrary baud rates (Linux)
- Per-byte trickle send with `--flow n|r|x`
- Auto-reconnect on USB hot-unplug (default ON; `--no-reconnect` to
  exit instead)
- Hex view (`--hex`), local echo (`-e`), timestamp gutter (`--ts`)
- Scrollback with search (`Ctrl+A /`), watch patterns (`--watch`)
- F1..F12 macros (`--macro F<n>=<str>`)
- Headless capture (`--dump <sec>`)
- Log rotation (`--log-max-kb`)

[Unreleased]: https://github.com/iskandarputra/zyterm/compare/v1.3.0...HEAD
[1.3.0]: https://github.com/iskandarputra/zyterm/releases/tag/v1.3.0
[1.2.0]: https://github.com/iskandarputra/zyterm/releases/tag/v1.2.0
[1.1.3]: https://github.com/iskandarputra/zyterm/releases/tag/v1.1.3
[1.1.2]: https://github.com/iskandarputra/zyterm/releases/tag/v1.1.2
[1.1.1]: https://github.com/iskandarputra/zyterm/releases/tag/v1.1.1
[1.0.0]: https://github.com/iskandarputra/zyterm/releases/tag/v1.0.0
