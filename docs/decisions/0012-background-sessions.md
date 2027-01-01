# ADR-0012: A session is a background process that borrows the terminal

- **Status:** accepted
- **Date:** 2027-01-01

## Context

`--detach NAME` shared a running zyterm, but the session ended with its window: closing it or losing
SSH stopped the log, the hooks and the reconnecting. `--attach` showed plain bytes, without status
bar, history or search.

## Decision

1. **`--detach NAME` splits zyterm into a session and a viewer.** The session forks into the
   background, outside the terminal's process group, and owns the port. The viewer stays in the
   foreground and only waits.
2. **The session draws on the viewer's terminal itself.** It inherits the terminal at the start, and
   `--attach` passes one over the private socket (`SCM_RIGHTS`). There is one interface, one history
   and one set of state, and the drawing code did not change.
3. **Without a viewer, file descriptors 0 to 2 are `/dev/null`** and zyterm runs on as usual.
4. **One full view at a time.** Another window gets the plain byte stream, or takes the view over
   with `--take`.
5. **The split comes after the device and the socket are open, and before any thread or child process
   starts.** Errors still appear in the terminal with a failing exit status.
6. **Only this mode ignores a lost terminal.** Without `--detach`, and when embedded, zyterm ends with
   its terminal as before.

## Alternatives

- **A protocol between session and viewer,** as `tmux` has: a second drawing path, and the largest
  part of zyterm duplicated for little gain.
- **Telling people to use `tmux`:** works, and still does. But its `Ctrl+A` or `Ctrl+B`, mouse and
  clipboard handling get in the way, and a serial log should not depend on it.

## Consequences

- `--detach` means something different from before: closing the window no longer ends the session.
  `Ctrl+A q` does.
- The session writes to a terminal it does not control. It uses non-blocking writes and drops a
  viewer that takes no output for two seconds, so a dead network connection can't hold up the port.
- Any process of the same user can open the session, as it could before. The socket stays `0600` and
  checks the peer's uid (INVARIANTS §7).
- Some systems end a user's background processes at logout (`KillUserProcesses=yes` in systemd).
  `tmux` and `screen` have the same problem; `loginctl enable-linger` solves it.
- Colours are chosen for the terminal the session was started in.
