# ADR-0016: History can be saved, if you ask for it

- **Status:** accepted
- **Date:** 2027-01-01
- **Supersedes:** [ADR-0006](0006-in-memory-history-and-bookmarks.md) for command history. Bookmarks stay
  in memory: they point into the scrollback of one session.

## Context

ADR-0006 kept history in memory because of three open questions: which device does it belong to, which
session, and what about passwords typed at a login prompt. Since then zyterm recognises adapters
(`devices/<id>.conf`), which answers the first. People who work with the same board for weeks type the same
commands every day.

## Decision

1. **Off by default.** `--history`, or `history = true` in `config.conf` or a profile, turns it on.
2. **One file per adapter,** `~/.local/state/zyterm/<id>.history` (`$XDG_STATE_HOME`), with the id of the
   saved settings. Ports that can't be told apart share `other.history`.
3. **Only for its owner:** mode 0600, also if it was created by hand.
4. **At most 1,000 lines.** Each line is appended on its own, so several zyterms can use one file.
5. **Secrets:** a line that starts with a space is not saved, as in a shell. A line typed while the device
   shows a password prompt is not kept at all, not even in memory and not even without `--history`.
6. **Snippets are a file you write,** `~/.config/zyterm/snippets`. zyterm only reads it.

## Alternatives

- **On by default, like a shell.** A serial console is often where a password is first set. Nobody expects a
  terminal program to write that down.
- **One file for all ports.** Simpler, but commands for one board are noise, or a mistake, on another.

## Consequences

- Recognising a password prompt is a guess: it looks for words such as "password", "passphrase" and "PIN" on
  the unfinished line. A prompt in another wording or language is missed. The guide says so.
- Commands that contain a secret, such as `setenv key …`, are saved unless they start with a space.
