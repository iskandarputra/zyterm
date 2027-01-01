# Architecture Decision Records (ADRs)

This directory records the **why** behind zyterm's foundational design choices. Each ADR
captures one decision, the context that forced it, and the consequences we accepted — including
the rules it later imposed on the code (the [invariants](../invariants/INVARIANTS.md)).

## What an ADR is here

- **Immutable.** An ADR is a dated snapshot of a decision at a point in time. We never rewrite
  history. If a decision changes, we add a **new** ADR that supersedes the old one and update the
  index below; the original stays as written.
- **Narrow.** One decision per record. Cross-cutting context lives in
  [`reference/ARCHITECTURE.md`](../reference/ARCHITECTURE.md); open future work lives in
  [`plans/`](../plans/ROADMAP.md).
- **Grounded.** Every claim is checkable against `src/`. ADRs cite `file.c:line` where it helps.

## Format

Each record follows a fixed shape:

```
# ADR-NNNN: <title>
- **Status:** accepted
- **Date:** <ISO date>
## Context        — the forces and constraints in play
## Decision       — what we chose
## Consequences    — what that buys and costs us (links the resulting INVARIANTS §N)
```

## Index

| ADR | Title | Status | Summary |
| --- | --- | --- | --- |
| [0001](0001-linux-first-single-binary.md) | Linux-first, single self-contained binary | accepted | Linux is the supported/CI target; ship one libc-only C binary. |
| [0002](0002-single-ctx-poll-driven-loop.md) | One `zt_ctx`, single-threaded poll-driven loop | accepted | All state in one context; one `poll(2)` loop; opt-in `--threaded` reader. |
| [0003](0003-epoll-splice-fastpath-deferred.md) | epoll+splice fast path deferred | accepted | `fastio.c` scaffolding kept but unwired; `poll(2)` ships. |
| [0004](0004-reconnect-on-by-default.md) | Auto-reconnect on by default | accepted | Hardware gets unplugged; reconnect defaults ON, `--no-reconnect` opts out. |
| [0005](0005-rfc2217-deferred.md) | `rfc2217://` deferred to a stub | accepted | `rfc2217://` is a deliberate NYI stub; use ser2net raw + `tcp://`. |
| [0006](0006-in-memory-history-and-bookmarks.md) | History & bookmarks in memory only | superseded in part by 0016 | Line-edit history and bookmarks are session-scoped; profiles persist. |
| [0007](0007-http-bridge-auth-model.md) | HTTP bridge auth model | accepted | Origin/Host-pinned by default; `--http-token` adds an optional bearer token on write routes. |
| [0008](0008-device-rx-escape-default-deny.md) | Device RX escapes default-denied | superseded in part by 0009 | Untrusted device escapes are neutralized to inert caret notation; raw passthrough is opt-in. |
| [0009](0009-device-rx-sgr-only-filter.md) | Device RX SGR-only filter, on by default | accepted | A bounded SGR-only parser lets device colour render by default; OSC/cursor/title still neutralized; `--no-sgr` restores deny-all. |
| [0010](0010-theme-roles-no-autodetect.md) | Colours are roles; the theme is chosen, not detected | accepted | `dark`, `light` and `mono`, set by flag, profile or menu; `NO_COLOR` selects mono. |
| [0011](0011-full-screen-mode.md) | Full-screen mode lends the terminal to the device | accepted | `Ctrl+A v`: zyterm stops drawing, an allow-list filter stays; no built-in terminal emulator. |
| [0012](0012-background-sessions.md) | A session is a background process that borrows the terminal | accepted | `--detach` forks; `--attach` passes the terminal over the private socket and gets the whole interface. |
| [0013](0013-own-script-language.md) | A small script language of our own | accepted | `--script`, `src/ext/script.c`; not Lua. |
| [0014](0014-macos-beta.md) | Linux is supported, macOS is a beta | accepted | Built and tested in CI; differences live in `src/core/compat.c`. Replaces the Linux-only rule of 0001. |
| [0015](0015-can-as-text.md) | CAN frames become lines of text | accepted | `--can` decodes slcan adapters; listens only unless told otherwise. |
| [0016](0016-history-on-disk-opt-in.md) | History can be saved, if you ask for it | accepted | `--history`, one private file per adapter; nothing typed at a password prompt is kept. |

## Related

- [`reference/ARCHITECTURE.md`](../reference/ARCHITECTURE.md) — how the system is shaped now.
- [`invariants/INVARIANTS.md`](../invariants/INVARIANTS.md) — the don't-regress rules these
  decisions produced.
- [`plans/ROADMAP.md`](../plans/ROADMAP.md) — what a future ADR might revisit.
