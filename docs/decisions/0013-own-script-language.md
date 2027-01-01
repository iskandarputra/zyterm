# ADR-0013: A small script language of our own

- **Status:** accepted
- **Date:** 2027-01-01

## Context

Hooks react to single lines. Logging in, stopping U-Boot or running a test needs more: send, wait for
one of several answers, then decide. `minicom` has `runscript`, `tio` embeds Lua.

## Decision

1. **Our own line-based language** (`src/ext/script.c`), with few commands. New ones need a case that
   `run` can't cover.
2. **The whole script is parsed before the port is opened.** A mistake never leaves a board half-way,
   and `--script-check` finds it without a board.
3. **The script is a state machine in the main loop,** with a limit on steps per turn. It never
   blocks, so the screen, the log and the keys work during a script.
4. **`expect` reads the received bytes, not lines,** because a prompt has no line end. Colours and
   carriage returns are removed first. It keeps the last 64 KB.
5. **Text from the device stays data.** `run` takes its command literally, and passes variables in the
   environment.

## Alternatives

- **Lua,** as in `tio`: a full language, and known to many. But it is a library to ship or depend on,
  against ADR-0001, and its blocking style needs coroutines to fit one poll loop.
- **`expect` or Python from outside:** works with `--http` or a pty, but can't share the port with the
  interface, and needs installing on the lab machine.
- **`runscript` compatibility:** it is a separate program that owns the port while it runs, and its
  language has no patterns.

## Consequences

- No arithmetic, lists or functions with arguments. `run` covers what is missing.
- Patterns are POSIX extended, from libc, with a few additions such as `\d`. A match can be at most
  4 KB long if it arrives in pieces.
- The language is an interface now: changing a command breaks people's files.
