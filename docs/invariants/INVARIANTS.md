# INVARIANTS — the don't-regress contract

This document records the properties that **must stay true** in zyterm. Each rule is one thing
that, if broken, reintroduces a defect we have already paid for. Most rules carry a `where`
source pointer and a link to the [ADR](../decisions/README.md) that decided it or the
[ZT-NNN defect](../tracking/KNOWN_ISSUES.md) it was learned from.

This is a contract, not a tutorial. For *how* a subsystem works today see
[`reference/`](../reference/ARCHITECTURE.md); for *why* a choice was made see
[`decisions/`](../decisions/README.md); for the live defect board see
[`tracking/KNOWN_ISSUES.md`](../tracking/KNOWN_ISSUES.md).

When you change code in an area below, re-read its section first. When you add a new invariant,
add it here with a `where` pointer and link the ADR or defect that motivated it.

Sections (cite as `INVARIANTS §N`):

1. [Resource & pointer ownership](#1-resource--pointer-ownership)
2. [Signals & async-signal-safety](#2-signals--async-signal-safety)
3. [The single-threaded event loop (never block in it)](#3-the-single-threaded-event-loop-never-block-in-it)
4. [Reader thread & fd lifecycle (the SPSC ring)](#4-reader-thread--fd-lifecycle-the-spsc-ring)
5. [Framing & protocol-decoder bounds](#5-framing--protocol-decoder-bounds)
6. [Terminal output & escape-sequence safety](#6-terminal-output--escape-sequence-safety)
7. [Network bridge & local-IPC trust boundary](#7-network-bridge--local-ipc-trust-boundary)
8. [Module dependency chain & `zt_ctx` ownership](#8-module-dependency-chain--zt_ctx-ownership)
9. [Build & release](#9-build--release)

---

## 1. Resource & pointer ownership

zyterm mixes heap-allocated strings with non-heap pointers (`argv`, string literals) in the same
`zt_ctx` fields, and that mix has been the single richest source of high-severity bugs. The
governing rule is **single ownership**: a pointer field is either always-heap (and freed exactly
once) or never-heap (and never freed) — never both depending on the code path.

- **`c->serial.device` must be single-owned.** It is read in `zt_ctx` as `const char *device`
  (`src/zt_ctx.h:171`) and is set on different paths from the positional `argv[optind]` (non-heap),
  from a profile `device=` key (heap), and from port discovery (heap). Any `free()` of this field
  is only safe if every writer `strdup`s — which now holds: `main.c` duplicates the positional
  `argv` device and teardown frees it once, so the `profile.c` / `port_discover.c` `free()`+`strdup()`
  sites operate on heap memory.
  - `where`: `src/main.c` (positional assignment `strdup`s), `src/ext/profile.c`
    (`free((void*)c->serial.device)` on inotify reload), `src/serial/port_discover.c`
    (free on first reconnect when a glob resolves a different path).
  - Paid for by [ZT-001](../tracking/issues/ZT-001-profile-load-frees-argv-device.md) and
    [ZT-002](../tracking/issues/ZT-002-port-rediscover-frees-argv-device.md) (free-of-`argv` → abort),
    [ZT-016](../tracking/KNOWN_ISSUES.md) (startup strdup leaked when a positional device is also
    given), and [ZT-018](../tracking/KNOWN_ISSUES.md) (early-return leaks of the same family of
    fields).

- **Every `malloc`/`calloc`/`strdup` is paired with a `free` on every exit path**, including error
  and early-return paths. Allocation that succeeds before a later failure must be unwound; a single
  cleanup label is preferred over scattered returns.
  - `where`: `src/loop/rx_thread.c:114-172` is the model — `rx_thread_start` frees `r->buf`, `r`,
    the dup fd, and the wake pipe on each of its failure branches.
  - Enforced for the early-return paths by a single `cleanup_ctx()` helper that frees every
    parse-owned field (`filter_cmd` / `metrics_path` / `session_name` / `http_webroot` /
    `http_token` / hooks / device); `--replay`/`--attach`/`--diff`/`-h`/`-V`/`--profile-save` all
    call it (replay nulls its non-heap `device` alias first). Closed
    [ZT-018](../tracking/KNOWN_ISSUES.md).

- **Allocation results are NULL-checked before use** — including in worker threads, where an
  unchecked allocation crashes the whole process.
  - `where`: `src/proto/clipboard.c` (`handle_selection_request` splits the alloc from the copy and
    NULL-checks it; `snap_len` stays 0 on OOM). Closed [ZT-014](../tracking/KNOWN_ISSUES.md).

- **`zt_ctx` field ownership follows its tier comment.** Opaque `void *` impl fields
  (`spsc_impl`, `http_impl`, `hooks`) are owned solely by their defining module; ctx consumers
  must not free or reinterpret them. See [§8](#8-module-dependency-chain--zt_ctx-ownership).
  - `where`: `src/zt_ctx.h:210` (`spsc_impl`), `:337` (`http_impl`), `:413` (`hooks`).

---

## 2. Signals & async-signal-safety

Signal handlers run asynchronously and may interrupt the allocator, libc, or the render path.
The rule is **handlers do almost nothing**: they flip a flag or perform only async-signal-safe
work, and the main loop does everything else.

- **Quit/winch handlers touch only `volatile sig_atomic_t` globals.** `sig_quit` sets `zt_g_quit`;
  `sig_winch` sets `zt_g_winch`. No handler reads or writes `zt_ctx` or calls non-async-safe libc.
  - `where`: `src/core/core.c:267-275` (handlers), `src/zt_ctx.h:140-141` (the two globals).

- **SIGINT / SIGTERM / SIGHUP / SIGQUIT all route to the quit flag**, never to immediate teardown.
  The main loop observes the flag and tears down on its own schedule.
  - `where`: `src/core/core.c:337-341` (installation).

- **SIGPIPE stays ignored.** We handle write errors explicitly on every fd; a broken HTTP/SSE/WS
  peer or a hung-up serial device must not deliver SIGPIPE.
  - `where`: `src/core/core.c:346-348` (`sa.sa_handler = SIG_IGN; sigaction(SIGPIPE, …)`).

- **There is no SIGCHLD handler.** Child reaping (filter subprocess, event hooks) is the main
  loop's job via `hooks_reap` / `filter_stop` — never an async handler. Adding a SIGCHLD handler
  would reintroduce async non-safe reaping and race the loop's own `waitpid`.
  - `where`: absence is intentional; `src/core/core.c:328-362` installs no `SIGCHLD`.

- **The crash handler is async-signal-safe and one-shot.** `sig_crash` calls only `tcsetattr`,
  `write`, `raise`, `_exit` (plus `siglongjmp` on the embed path). `SA_RESETHAND` makes it fire
  once, so the re-raise hits `SIG_DFL` and produces a core dump. `SA_NODEFER` is required with it:
  without it the signal is blocked inside its own handler, `raise` only marks it pending, and
  `_exit` turns the crash into an ordinary exit status.
  - `where`: `sig_crash` / `install_signals` in `src/core/core.c`. Closed
    [ZT-058](../tracking/KNOWN_ISSUES.md).

- **Only the main thread receives asynchronous signals.** Every `pthread_create` is bracketed by
  `zt_thread_sigmask_begin/end`, so SIGINT/SIGWINCH/… always interrupt the main `poll()`.
  - `where`: `src/core/core.c`; callers `src/loop/rx_thread.c`, `src/proto/clipboard.c`. Closed
    [ZT-057](../tracking/KNOWN_ISSUES.md).

- **Between `fork` and `exec` a child makes only async-signal-safe calls.** The process can have
  other threads, so `setenv`, `malloc` or stdio in the child can deadlock on a lock another thread
  held. Build the environment before forking, and call `zt_child_reset_signals()` so the child does
  not inherit our ignored SIGPIPE.
  - `where`: `run_shell_action` in `src/ext/hooks.c`. Closed
    [ZT-059](../tracking/KNOWN_ISSUES.md).

- **Embed recovery via `siglongjmp` is restricted to SIGABRT and SIGFPE.** SIGSEGV / SIGBUS imply
  memory corruption; longjmping out and resuming host code is undefined behaviour and a near-certain
  double-fault on the next `malloc`/`free`. For those we restore the terminal and re-raise.
  - `where`: `src/core/core.c:295` (`embed_recover = … && (s == SIGABRT || s == SIGFPE)`).

- **The crash handler restores the operator's terminal before exiting.** It emits the same
  alt-screen / mouse / bracketed-paste reset inventory as `restore_terminal()`, in the same order
  (reset scroll region → leave alt-screen → reset main buffer). A regression here leaves the
  operator (or host shell) in a broken terminal after a crash.
  - `where`: `src/core/core.c:299-309`; mirror of `src/core/core.c:451-458`.

---

## 3. The single-threaded event loop (never block in it)

zyterm's runtime is one `poll(2)`-driven loop on a single thread (see
[ADR-0002](../decisions/0002-single-ctx-poll-driven-loop.md)). The loop owns the UI; **any
blocking call inside a loop tick freezes the entire UI**. The rule: every wait either has a bounded
deadline or is non-blocking, and never depends on a remote peer or child cooperating.

- **No blocking `waitpid` on a loop tick.** Reaping a child must use `WNOHANG` and escalate
  (SIGTERM → SIGKILL) rather than block on a child that ignores the signal.
  - `where`: `src/ext/filter.c` (`filter_stop` reaps `WNOHANG` with a grace window then `SIGKILL`).
    Closed [ZT-006](../tracking/issues/ZT-006-filter-stop-blocking-waitpid.md).

- **Every `poll()`-driven wait has an overall deadline.** TX trickle/flow-control loops must bound
  total time and surface a "TX stalled" flash rather than spin or hang forever under stuck flow
  control.
  - `where`: `src/loop/send.c` (`direct_send`/`trickle_send` bound the EAGAIN retry with
    `ZT_TX_STALL_DEADLINE_S`). Closed [ZT-026](../tracking/KNOWN_ISSUES.md).

- **No blocking client fds in the loop.** Sockets the loop services (metrics, HTTP) must be created
  `SOCK_NONBLOCK`; a non-draining client must be dropped on `EAGAIN`, never stall the tick.
  - `where`: `src/net/metrics.c` (`metrics_tick` accepts with `SOCK_NONBLOCK`; the write helper
    drops on `EAGAIN`). Closed [ZT-024](../tracking/KNOWN_ISSUES.md).

- **`poll()` must watch a live fd.** When a serial reopen fails the loop must drive reconnect, not
  leave `serial.fd == -1` in the poll set where it is silently ignored while the HUD still shows
  "connected".
  - `where`: `src/loop/input.c` (a failed `Ctrl+A A` autobaud drives the reconnect flow like
    `Ctrl+A r`). Closed [ZT-005](../tracking/KNOWN_ISSUES.md).

- **HUP paths drain like POLLIN paths.** A `POLLHUP` must read until empty before reconnecting, so
  buffered RX is not lost across a disconnect. A short read is not "empty": a tty returns at most
  4095 bytes per `read`.
  - `where`: `serial_drain` in `src/loop/runtime.c`.
    Closed [ZT-027](../tracking/KNOWN_ISSUES.md).

- **`read() == 0` means different things on a tty and a socket.** Our ttys use `VMIN=0`, so 0 is
  "nothing right now"; on a socket it is the peer closing, and must drive reconnect. Never `break`
  out of a read loop on 0 without checking `serial.is_socket`.
  - `where`: `serial_drain` in `src/loop/runtime.c`, `drain_fd` in `src/loop/rx_thread.c`. Closed
    [ZT-060](../tracking/issues/ZT-060-tcp-peer-close-spins.md).

- **Every fd the loop serves is in the poll set.** Serving an fd only from the periodic tick adds up
  to 500 ms of latency. A new service adds its fds in `services_poll_fds` and its work in
  `services_tick`, which the reconnect loop also calls.
  - `where`: `src/loop/runtime.c`. Closed [ZT-075](../tracking/KNOWN_ISSUES.md).

- **A file transfer waits only in `io_wait`.** The engines read like straight-line code, but each
  wait goes through `core.io_wait`, which serves the keyboard, the screen and every service, and
  returns -1 once the operator cancels. Never call `poll`, `sleep` or a blocking `read` in them.
  The one exception is stopping `sz`/`rz`: at most 3 s, then `SIGKILL`.
  - `where`: `xfer_wait` in `src/loop/xfer.c`, `io_wait` in `src/proto/xmodem.c`, `src/loop/text.c`.

- **A paste is text, never keys.** What the terminal sends between `ESC[200~` and `ESC[201~` is not looked at
  for commands. Everything that takes the terminal over (full screen, leaving) switches the marks off, and
  coming back switches them on.
  - `where`: `paste_*` in `src/loop/input.c`, `ui_open`, `fullscreen_leave`; `tests/unit/test_text.c`.

- **The reconnect loop never looks up a name or connects itself.** It asks `transport_open_async()`, whose
  helper thread gets a copy of the address and never sees `zt_ctx`. Main and the thread each hold a
  reference, so main can walk away from a lookup, which can't be cancelled.
  - `where`: `src/serial/transport.c`; `test_connect` in `tests/unit/test_open.c`. Closed
    [ZT-079](../tracking/KNOWN_ISSUES.md).

- **Locks are checked before a port is opened, and ours is taken before its settings change.** Code that opens the port while `serial.fd` still is open
  drops the lock first (`serial_lock(fd, false)`), or zyterm locks itself out.
  - `where`: `open_tty` in `src/serial/serial.c`, `autobaud_probe` in `src/loop/autobaud.c`.

- **Every byte read from or written to the open port goes through `pcapng_now()` or `pcapng_packet()`,**
  before telnet, EOL or CAN handling. A new `read()` or `write()` on `serial.fd` needs the call too. Each
  packet is written whole or not at all.
  - `where`: `src/log/pcapng.c`, `runtime.c`, `send.c`, `xmodem.c`; `tests/unit/test_pcapng.c`.

- **`--can` never sends a frame unless `tx` was given,** and nothing typed or scripted reaches the adapter
  as a command. `can_tx()` takes everything that goes through `direct_send` and `trickle_send`.
  - `where`: `src/proto/can.c`; `tests/unit/test_can.c`, `tests/fuzz/fuzz_can.c`.

- **A script never blocks, and never turns device text into a command.** `script_tick()` runs at most
  1000 steps, and a step that waits returns. `run` takes its command literally and hands variables to
  the shell in the environment; nothing may insert them into the command.
  - `where`: `src/ext/script.c`; `test_waiting` and `test_untrusted` in `tests/unit/test_script.c`,
    `tests/fuzz/fuzz_script.c`. See [ADR-0013](../decisions/0013-own-script-language.md).

- **A background session outlives its terminal** ([ADR-0012](../decisions/0012-background-sessions.md)).
  Poll keys through `zt_keys_fd()`, never `STDIN_FILENO` directly, and report a lost terminal to
  `keys_gone()`, never by setting `zt_g_quit`. The fork happens before any thread or child process
  starts. Terminal writes are non-blocking there, and a viewer that stalls is dropped.
  - `where`: `src/net/viewer.c`, `keys_gone` in `src/loop/runtime.c`, `zt_keys_fd` in `src/zt_ctx.h`.

- **Work per tick is bounded.** Serial input is limited to `RX_TICK_BYTES` per iteration and filter
  output to 16 reads, so a fast source cannot starve stdin and repaints.
  - `where`: `src/loop/runtime.c`, `filter_drain` in `src/ext/filter.c`.

---

## 4. Reader thread & fd lifecycle (the SPSC ring)

The optional `--threaded` reader (`src/loop/rx_thread.c`) is the only long-lived second thread of
the event loop. (The clipboard and the `tcp://` connect helper use short ones that never see `zt_ctx`.)
Its correctness rests on a strict ownership split and the SPSC memory ordering. See
[`design/THREADING_AND_RECONNECT.md`](../design/THREADING_AND_RECONNECT.md).

- **The worker owns only its private `dup` fd and the SPSC ring — nothing else in `zt_ctx`.** It
  reads `c` for the ring and wake pipe but mutates no main-thread state. This lets the main thread
  freely close/reopen `c->serial.fd` (autobaud, reconnect) without racing the worker's in-flight
  `read()`.
  - `where`: the file comment and `rx_thread_start` in `src/loop/rx_thread.c`. The struct comment in
    `src/zt_ctx.h` states the same: most fields are main-thread-only.

- **Producer↔consumer hand-off uses release/acquire atomics, with relaxed only on the owner's own
  index.** The producer publishes `head` with `release` after filling the ring; the consumer reads
  `head` with `acquire` before copying. Neither side may downgrade the cross-thread store/load to
  relaxed.
  - `where`: producer `drain_fd`, consumer `rx_thread_drain` in `src/loop/rx_thread.c`.

- **A wake-up is acknowledged before the final look at the ring.** The worker writes the wake pipe
  only when `wake_pending` goes 0→1. The consumer, on finding the ring empty, empties the pipe,
  clears `wake_pending`, and then loads `head` again. Checking first and clearing afterwards loses a
  wake-up; returning without emptying the pipe makes `poll()` spin.
  - `where`: `wake_main` / `rx_thread_drain` in `src/loop/rx_thread.c`. Closed
    [ZT-052](../tracking/KNOWN_ISSUES.md).

- **A full ring makes the worker wait; it never drops.** The bytes stay in the kernel, so flow control works as it
  does without `--threaded`. The wait watches `stop_fd`, so that stopping never waits for room.
  - `where`: `ring_room` in `src/loop/rx_thread.c`. Closed [ZT-097](../tracking/KNOWN_ISSUES.md).

- **`r->running`, `r->local_fd` and `r->stop_fd` are the shutdown handshake.** Stop flips `running`
  (release), exchanges `local_fd` to `-1`, signals the `stop_fd` eventfd that wakes the worker's
  `poll()`, joins, and only then closes the dup. Closing it before the join races the worker's
  `read()`.
  - `where`: `join_worker` in `src/loop/rx_thread.c`.

- **The worker reports a dead link and exits; it never reconnects.** It sets `link_down`, wakes main
  and returns. Main delivers what is left in the ring, then drives reconnect.
  - `where`: `rx_thread_main`; `rx_thread_link_down` checked in `src/loop/runtime.c`.

- **Pausing delivers the ring before freeing it.** `rx_thread_pause()` joins the worker, passes the
  remaining bytes through the RX pipeline, then frees, so no fd swap can lose received data.
  - `where`: `rx_thread_pause` in `src/loop/rx_thread.c`.

- **fd swaps are bracketed by pause/unpause, never by a bare `fd` reassignment.** Any code that
  changes `c->serial.fd` (autobaud, `reconnect_attempt`, manual reopen) must call
  `rx_thread_pause()` before and `rx_thread_unpause()` after, so the worker re-dups the new fd.
  - `where`: the end of `src/loop/rx_thread.c`. Pause is a no-op when stopped; unpause restarts only
    when the user actually asked for `--threaded`.

- **`spsc_enabled` is user intent and is never cleared by stop.** It records that `--threaded` was
  requested. `rx_thread_stop()` must not clear it, or a paired suspend/resume around an fd swap
  would silently fail to restart the reader.
  - `where`: `src/loop/rx_thread.c` (the NOTE in `rx_thread_stop`; `rx_thread_unpause` gates on it).

- **`spsc_impl` is the authoritative "thread is up" marker** — not `spsc_enabled`. Idempotent
  start/stop/is-running all key off `spsc_impl`, because the CLI parser may set `spsc_enabled`
  before the thread is created.
  - `where`: `rx_thread_start` / `_stop` / `_is_running` in `src/loop/rx_thread.c`.

- **Every path that installs a new `serial.fd` calls `serial_apply_lines()`.** DTR, RTS and RS-485
  mode belong to the device, and opening it can reset them. A path that forgets the call leaves the
  board in reset, or a transceiver silent, after a replug.
  - `where`: `src/main.c`, `reconnect_attempt` in `src/loop/reconnect.c`, `autobaud_probe` in
    `src/loop/autobaud.c`; checked by `tests/unit/test_lines.c`.

---

## 5. Framing & protocol-decoder bounds

The framing/CRC decoders (`src/proto/framing.c`) run over hostile-by-assumption device input. Every
accumulator is fixed-size, so **every write into a decoder buffer is bounded** and decoder state is
**reset on every mode change and reconnect**. See
[`design/FRAMING_AND_CRC.md`](../design/FRAMING_AND_CRC.md).

- **Every decoder/render/log write is bounded by its compile-time cap.** Line and frame buffers are
  `ZT_LINEBUF_CAP` (4096); the input line is `ZT_INPUT_CAP`; the read chunk is `ZT_READ_CHUNK`.
  No decoder may write past `buf[ZT_LINEBUF_CAP]`.
  - `where`: caps in `src/zt_ctx.h:55-57`; the framing accumulator `proto.buf[ZT_LINEBUF_CAP]` at
    `src/zt_ctx.h:349`.

- **Capacity checks must count the true worst case.** COBS overhead is `n + n/254 + 2`; a bound that
  undercounts it is a latent overflow even if the current caller oversizes its buffer.
  - `where`: `src/proto/framing.c` (`encode_cobs` reserves `n + n/254 + 2`).
    Closed [ZT-021](../tracking/KNOWN_ISSUES.md).

- **Zero-length frames dispatch immediately.** A LENPFX frame with `len16_need == 0` must be
  emitted at once; consuming the next byte as payload desyncs the whole stream.
  - `where`: `src/proto/framing.c` (`feed_len16` dispatches on header completion when
    `len16_need == 0`); state fields `len16_*` at `src/zt_ctx.h`.
    Closed [ZT-022](../tracking/KNOWN_ISSUES.md).

- **A file name sent by the device is untrusted.** Only the last path part is used, without leading
  dots and control characters. The file is opened as `NAME.part` with `O_NOFOLLOW`, and renaming it
  never replaces an existing file.
  - `where`: `safe_name` and `receive_file` in `src/proto/xmodem.c`; fuzzed by
    `tests/fuzz/fuzz_ymodem.c`.

- **All per-decoder accumulator state lives in `zt_ctx.proto`, not file-static, so it can be
  reset.** `framing_reset()` must clear `escape`, `cobs_pending`, `len16_lenb/have/need/skip` on
  every framing-mode change and on reconnect; `rx_reset_decoders()` does that and also resets the
  escape, UTF-8, telnet and EOL parsers when a new link opens. The fields were deliberately moved
  out of `framing.c` statics for exactly this reason.
  - `where`: the `proto` struct in `src/zt_ctx.h`; `rx_reset_decoders` in `src/loop/runtime.c`.

- **OSC-8 rewrite removed (2026-07, ZT-019).** `osc8_rewrite`, the inert `Ctrl+A o` "OSC 8" toggle,
  and the `proto.hyperlinks` flag were deleted — the routine had zero call sites and the toggle read
  nothing. If OSC 8 is ever implemented, it must go through the device-RX escape policy (§6), not a
  raw rewrite.
  - `where`: `src/proto/osc.c`. Closed [ZT-019](../tracking/KNOWN_ISSUES.md); see also the
    "dead code, do not advertise" note in [`tracking/STATUS.md`](../tracking/STATUS.md).

---

## 6. Terminal output & escape-sequence safety

The operator's terminal is a trust sink: bytes written to it can move the cursor, set the title,
or drive OSC 52 clipboard writes. Device RX is **untrusted** (see
[ADR-0008](../decisions/0008-device-rx-escape-default-deny.md) and
[ADR-0009](../decisions/0009-device-rx-sgr-only-filter.md)). The rule: **a device must not be able
to inject any escape sequence other than colour (SGR) into the operator's terminal** unless the
operator explicitly switched on raw passthrough or full-screen mode.

- **Device RX is filtered before it reaches the operator terminal.** `render_rx` runs one of three
  modes: STRICT neutralizes *every* escape; SGR_FILTER (the default) passes only well-formed SGR and
  neutralizes the rest; RAW passes everything. In STRICT and SGR_FILTER, ESC and other C0/DEL
  controls are rewritten to inert `cat -v` caret notation (`^[`, `^G`, …) before they enter
  `c->log.line`; `\t` passes; `\r`/`\n` are handled separately. A UTF-8 character is held until it
  is complete and passes only if it is valid and not an encoded C1 control (`C2 80`–`C2 9F`); raw
  C1 bytes, overlong forms and broken sequences are shown in `M-` notation
  ([ZT-056](../tracking/issues/ZT-056-utf8-encoded-c1-bypass.md)).
  - `where`: `src/render/render.c` (`emit_inert_byte` + the `esc_mode` gate in `render_rx`'s byte
    loop). Closed [ZT-003](../tracking/issues/ZT-003-device-rx-escape-injection.md).

- **Dangerous OSC / cursor / DCS sequences are default-deny — only SGR colour is allowed by
  default.** A device must not silently write the operator's clipboard (OSC 52), set the terminal
  title, or move/erase the screen via emitted RX. The SGR filter (`sgr_feed`) admits *only*
  `ESC [ <params> m` whose parameter bytes are digits, `;` or `:` — a private-parameter marker
  (`< = > ?`) or intermediate, even with an `m` final (e.g. `CSI ? 1 m`), is neutralized. The param
  buffer is fixed (`ZT_SGR_PARAM_CAP`) and overflow aborts to inert, so the parser cannot overrun.
  - `where`: `src/proto/sgr_passthrough.c` (`sgr_feed`); render path `src/render/render.c`;
    clipboard module `src/proto/clipboard.c`. See
    [ZT-003](../tracking/issues/ZT-003-device-rx-escape-injection.md) / ADR-0009.

- **SGR-filter is the default; KGDB/raw passthrough is an explicit opt-in that must stay off by
  default.** `proto.sgr_passthrough` (SGR_FILTER) is on by default and is *safe* — it only ever
  forwards colour. `proto.passthrough` (RAW) forwards every escape and must remain off by default;
  it is the deliberate, surfaced choice for a trusted device. `--no-sgr` selects STRICT.
  - `where`: `src/zt_ctx.h` proto struct (`sgr_passthrough`, `sgr` parser, `passthrough`);
    default set in `src/main.c`; RAW toggled by `Ctrl+A G` (`src/loop/input.c`).

- **Full-screen mode passes only what `screen_filter` allows** ([ADR-0011](../decisions/0011-full-screen-mode.md)).
  It is an allow-list: strings (OSC, DCS, APC, PM, SOS, `ESC k`), window operations, `CSI 3 J` and
  keyboard-encoding modes never pass, and sequences are checked as a whole before they are written.
  While `tui.full` is set nothing else may write to the screen. A mode added to the allow-list must
  also be undone in `ZT_SCREEN_RESET` (`core.h`), which leaving and crash clean-up both send. The
  device can never switch the mode on.
  - `where`: `src/proto/screen_filter.c`, `src/tui/fullscreen.c`; checked by
    `tests/unit/test_fullscreen.c` and `tests/fuzz/fuzz_screen.c`.

- **All terminal output goes through the output buffer (`ob_*`), flushed once per frame.** Direct
  `write(STDOUT_FILENO, …)` is reserved for the bounded emergency cleanup string in the crash
  handler and the oversized-chunk fast path. This keeps rendering flicker-free and gives the cast
  recorder a single observation point.
  - `where`: `src/core/core.c:150-174` (`ob_write` / `ob_flush`), `:144-148` (record callback).

- **zyterm's own colours are defined only in `src/core/theme.c`.** Drawing code names a role
  (`th(c, ZT_ROLE_MUTED)`), never a colour, and a state is never shown by colour alone: it also has
  a word or a symbol. Role strings start with a reset and set no background, so nothing leaks from
  one item into the next and the operator's own background shows through. The only backgrounds are
  the `--watch` highlights. See [ADR-0010](../decisions/0010-theme-roles-no-autodetect.md). This concerns zyterm's
  text only; device colours pass unchanged as described above.
  - `where`: `make theme-check` (runs in CI) rejects colour escapes elsewhere in `src/`. Only the
    `--help` text in `main.c` is exempt.

- **Every synchronized frame is ended.** Paints are wrapped in `CSI ? 2026 h` / `l` so a terminal
  that supports it shows them at once. Begin and end never nest, and both terminal clean-up strings
  send the end code first, so a crash cannot leave the screen frozen.
  - `where`: `paint_if_due()`, `apply_layout()`, `draw_dialog()`, `restore_terminal()` and
    `sig_crash()`; checked by `tests/unit/test_ui.c`.

- **Rows are mapped to lines only through `zt_body_top()` / `zt_body_rows()`.** The output area does
  not start on a fixed row: there is a rule under the status bar when the terminal has at least
  `ZT_RULE_MIN_ROWS` rows. Drawing, scrolling, search, bookmarks and the mouse must agree.
  - `where`: `src/zt_ctx.h` (end of file); checked by `tests/unit/test_ui.c`.

---

## 7. Network bridge & local-IPC trust boundary

The HTTP/SSE/WS bridge, the detach/attach session socket, and the metrics socket are all
**state-mutating or data-leaking endpoints**. The trust boundary is the rule here:
**loopback and the local user are not automatically trusted.** A localhost-only listener is still
reachable cross-site (CORS simple-request, DNS rebind) and a `/tmp` socket is still reachable by
any local user under a loose umask. The bridge's auth model is recorded in
[ADR-0007](../decisions/0007-http-bridge-auth-model.md). See [`SECURITY.md`](../../SECURITY.md) and
[`design/HTTP_BRIDGE.md`](../design/HTTP_BRIDGE.md).

- **Loopback ≠ trusted: mutating HTTP endpoints are origin-pinned (and optionally token-gated).**
  `POST /tx` and `/api/send` write a line to the serial device. They require `Host`/`Origin` to be a
  loopback literal (rejecting cross-site simple requests and DNS-rebound hosts), and — when
  `--http-token` is set — a matching `Authorization: Bearer` token. A foreign origin gets `403`; a
  missing/bad token gets `401`.
  - `where`: `request_origin_ok` / `request_token_ok` in `src/net/http.c`. Closed
    [ZT-004](../tracking/issues/ZT-004-unauth-http-tx-csrf.md).

- **No wildcard CORS on state-changing routes.** `--http-cors` advertises only `GET, OPTIONS`;
  `POST` is never granted to the `*` origin.
  - `where`: `cors_block` in `src/net/http.c` (flag `http_cors`, `src/zt_ctx.h`).
    See [ZT-004](../tracking/issues/ZT-004-unauth-http-tx-csrf.md).

- **WebSocket upgrades and the SSE stream validate Origin.** The live RX stream is sensitive; no
  foreign origin may open a `/ws` or `/stream` and read device output cross-origin.
  - `where`: the `request_origin_ok` gate on the `GET /ws` and `GET /stream` branches in
    `src/net/http.c`. Closed [ZT-013](../tracking/KNOWN_ISSUES.md).

- **IPC sockets are created with restrictive permissions and peer-cred checks.** The detach session
  socket lives under `$XDG_RUNTIME_DIR` (0700; `/tmp` only as a last resort); both it and the
  metrics socket are created `0600` via a scoped `umask` and verify `SO_PEERCRED` on every accept.
  - `where`: `session_path` / `session_peer_is_self` in `src/net/session.c`
    ([ZT-012](../tracking/KNOWN_ISSUES.md)); `metrics_start` / `metrics_peer_is_self` in
    `src/net/metrics.c` ([ZT-028](../tracking/KNOWN_ISSUES.md)).

- **Terminals are passed only between processes of the same user.** A session checks the peer before it
  reads a message, and `--attach` checks the session before it sends its terminal. Received
  descriptors are close-on-exec, at most two, used only if both are terminals, and closed otherwise.
  - `where`: `recv_fds` / `hello` / `ask_view` in `src/net/session.c`; checked by
    `tests/integration/test_sessions.c`.

- **A running session is never replaced.** `--detach` connects to an existing socket first and fails
  if something answers.
  - `where`: `session_detach` in `src/net/session.c`.

- **A socket path never destroys a file.** Before binding, only a stale *socket* may be unlinked,
  and a path too long for `sun_path` is refused.
  - `where`: `zt_unix_path_prepare` in `src/net/metrics.c`. Closed
    [ZT-054](../tracking/issues/ZT-054-metrics-unlinks-any-file.md).

- **Bridge writes to network fds are EAGAIN-aware and bounded, and dead peers are closed.** The
  loop's `zt_write_all` retries only `EINTR`, so the bridge uses its own `http_write_all`
  (bounded `POLLOUT` wait) for one-shot responses on the non-blocking fds; broadcast loops over the
  full payload in ≤4096-byte segments; and a peer whose frame write fails is closed, not leaked.
  - `where`: `http_write_all` / `http_stream_write` / `http_broadcast` / `ws_frame_text` in
    `src/net/http.c`. Closed [ZT-011](../tracking/KNOWN_ISSUES.md),
    [ZT-007](../tracking/issues/ZT-007-http-broadcast-truncates-4k.md),
    [ZT-009](../tracking/issues/ZT-009-ws-broadcast-ignores-errors.md),
    [ZT-017](../tracking/KNOWN_ISSUES.md).

- **The `--http` port is parsed and range-validated.** Parsed with `strtol` and range-checked to
  1–65535 (`zt_die` on garbage/out-of-range), not `atoi` truncated to `uint16`.
  - `where`: `src/main.c` (`OPT_HTTP`). Closed [ZT-020](../tracking/KNOWN_ISSUES.md).

---

## 8. Module dependency chain & `zt_ctx` ownership

zyterm is 9 modules under `src/` plus `main.c`. The architecture rule is a **strictly layered,
header-enforced dependency chain** with a single shared context object. See
[`reference/ARCHITECTURE.md`](../reference/ARCHITECTURE.md) and
[ADR-0001](../decisions/0001-linux-first-single-binary.md) /
[ADR-0002](../decisions/0002-single-ctx-poll-driven-loop.md).

- **The dependency chain only ever points down the layer stack:**
  `core ← serial ← log ← proto ← render ← tui ← net ← ext ← loop`. A module never calls up the chain.
  - `where`: **compiler-enforced** — each non-`main` `.c` includes only its own
    `include/zyterm/internal/<m>.h` (which includes exactly the one beneath it), so a call to a
    higher layer has no declaration in scope. `-Werror=implicit-function-declaration` (Makefile
    `WARN`) turns that into a compile error rather than a silent link, and `make layering-check`
    rejects any umbrella include or bare up-layer `extern` under `src/`.
  - **Cross-layer callbacks point down, never up.** Where a lower layer must reach a higher-layer
    primitive — proto framing → the RX line sink; proto/ext/net → the loop TX primitives; render's
    `flush_line` → ext hooks; tui → the net input-notify — it calls through a function pointer on
    `c->core` (`rx_sink`, `tx_direct`, `tx_trickle`, `line_hook`, `input_notify`) that the loop layer
    wires once via `loop_wire_sinks()`. No lower module names a higher-layer symbol.

- **Only `loop/` translation units and `main.c` reach into `loop.h`.** `main.c` uses the umbrella
  `src/zt_internal.h` (which includes only `loop.h`); the loop-layer files include `loop.h` directly
  (it is their own module header). No lower-layer module includes it. Orchestrators that span layers
  live in `loop/` for this reason — `runtime.c`'s `rx_ingest`, `reconnect.c`, `autobaud.c`.
  - `where`: `src/zt_internal.h` (umbrella), `src/main.c`, `src/loop/*.c`.

- **There is exactly one `zt_ctx` per process and it holds all per-process state.** Fields are
  grouped by feature tier (0–4). State is not duplicated into module-file statics where it would
  escape `framing_reset()` / embed reset (see [§5](#5-framing--protocol-decoder-bounds)).
  - `where`: `src/zt_ctx.h:169-427` (the struct), with the "owned by the process; most mutated only
    by the main thread" contract at `:165-168`.

- **Opaque `void *` ctx fields are owned solely by their defining module.** `spsc_impl`,
  `http_impl`, and `hooks` are private handles; only `rx_thread.c`, `http.c`, and `hooks.c`
  respectively may allocate, interpret, or free them.
  - `where`: `src/zt_ctx.h:210` (`spsc_impl` "defined in rx_thread.c"), `:337` (`http_impl`
    "defined in http.c"), `:413` (`hooks` "managed entirely by ext/hooks.c").

- **Embedded reuse must reset all sticky state to first-call baseline.** `zt_embed_reset()`
  uninstalls signal handlers, zeroes `zt_g_quit` / `zt_g_winch` / `zt_g_ui_active` /
  `zt_g_stdin_saved`, discards the output buffer, and runs **every module's registered reset hook**.
  A module with per-run file-static state self-registers a reset via a constructor calling
  `zt_register_embed_reset()`, so core never has to name it (which would be an up-call). Any new
  file-static a feature adds must either live in `zt_ctx` or register a reset hook.
  - `where`: `src/core/core.c` (`zt_embed_reset` → `run_embed_resets`, and the
    `zt_register_embed_reset` registry); `net/session.c` and `loop/rx_thread.c` register via
    `__attribute__((constructor))`.

- **The embedding surface is exactly 7 exported symbols.** `zyterm_main`, `zt_g_embedded`,
  `zt_g_embed_jmp`, `zt_g_embed_jmp_armed`, `zt_embed_disarm`, `zt_embed_reset`, `zt_trace`. Adding
  to or removing from this set is an API change and must be reflected in
  [`reference/EMBEDDING.md`](../reference/EMBEDDING.md).
  - `where`: `src/zt_ctx.h:150-159` and `src/core/core.c:39-127`.

---

## 9. Build & release

The build is a plain Makefile that auto-discovers `src/**/*.c`; the release is a tag-gated `.deb`
pipeline. See [`ops/RELEASE.md`](../ops/RELEASE.md) and
[`plans/RELIABILITY_HARDENING.md`](../plans/RELIABILITY_HARDENING.md).

- **Calls that differ between systems go through `compat.h`.** `zt_poll`, `zt_socket`, `zt_socketpair`,
  `zt_accept`, `zt_pipe2`, `zt_peer_is_self`, `zt_rename_noreplace`, `zt_malloc_size`. The macOS job in CI
  fails on most others; `poll` compiles there but may refuse a serial port.
  - `where`: `src/core/compat.c`, `tests/unit/test_compat.c`.
    See [ADR-0014](../decisions/0014-macos-beta.md).

- **Never wait for a terminal's output with `TCSAFLUSH` or `TCSADRAIN`.** On macOS that blocks until a
  frozen window reads. `set_stdin()` in `src/core/core.c` switches at once and drops the input.

- **The version is single-sourced in `ZT_VERSION`.** No build script, doc, or CI step hard-codes the
  version string; everything derives from this one macro. The release workflow verifies the git tag
  equals `ZT_VERSION` and fails the release otherwise.
  - `where`: `src/zt_ctx.h:74` (`#define ZT_VERSION "1.8.0"`); tag check in
    `.github/workflows/release.yml`.

- **Runtime dependency is libc only.** No new hard link-time dependency may be added. The X11
  clipboard is loaded at runtime via `dlopen("libxcb.so.1")`, never linked; the release is
  built on Ubuntu 22.04 and fails if the binary needs a glibc newer than 2.35. The `.symver` pins for
  `strtol`/`strtoul` cover `main.c` only and are no substitute for that (ZT-091).
  - `where`: `.github/workflows/release.yml`; `src/zt_internal.h`; clipboard `dlopen` in
    `src/proto/clipboard.c`.

- **The default sanitizer-clean and asan/ubsan build matrices stay green.** CI runs gcc+clang ×
  {none, asan-ubsan}, format-check, smoke, and the full test suite (`make test`: unit + pty +
  integration under `zyterm_embed.a`). A change must not regress any matrix cell.
  - `where`: `.github/workflows/ci.yml`; `make test` target in the `Makefile`.

- **Our own builds are hardened, and no build is tuned for one CPU.** `HARDEN` and `LDFLAGS` in the `Makefile` ask for
  PIE, full RELRO, stack protector and fortify; `make hardening-check` looks for them in the binary, in CI and before a
  release is packaged. A distribution's own `CFLAGS` replace ours. `-march=native` is not used.
  - `where`: `Makefile`; `.github/workflows/release.yml`.

- **`make soak` passes.** Nothing the device sent may be missing from the log, whatever happens around it.
  - `where`: `tests/soak/soak.py`; CI runs a minute of it, `.github/workflows/soak.yml` 30 minutes weekly.

---

_Last updated: 2026-12-31._
