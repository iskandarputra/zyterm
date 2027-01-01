# ADR-0014: Linux is supported, macOS is a beta

- **Status:** accepted
- **Date:** 2027-01-01
- **Supersedes:** the Linux-only platform rule of [ADR-0001](0001-linux-first-single-binary.md). Its
  other decisions stand: one binary, only libc at run time, no build system besides `make`.

## Context

Much embedded work happens on Macs, where `minicom`, `picocom`, `screen` and `tio` all run. ADR-0001
allowed such builds without promising that they work. They had stopped compiling.

## Decision

1. **macOS is built and tested in CI,** with the same tests as Linux. A change that breaks it does not
   merge.
2. **It is called a beta** until people have used it with real adapters. CI has no serial hardware.
3. **Differences live in `src/core/compat.c`.** Other code calls the `zt_` names and has no `#if`.
   Exceptions are features that exist on one system: RS-485, line-error counters, inotify, speed ioctls.
4. **Linux comes first.** It may use what macOS lacks, if zyterm says so clearly there.
5. **Other systems** may compile and are not tested.

## On macOS

| Feature | |
|---|---|
| `--match-vid-pid`, `--rs485` | Not available, with a message |
| Line-error counters | Not available |
| Any other speed than the standard ones | `IOSSIOSPEED`, set again after every change of the line settings, because the driver forgets it |
| Waiting for devices | `poll()`, or `select()` where `poll()` refuses the device |
| Profile reload | The file is checked twice a second instead of watched |
| DTR, RTS | The same calls as on Linux, not tried with an adapter |

## Consequences

- Each Linux-only call needs an entry in `compat.c`, or the macOS job fails.
- The Makefile has to work with GNU make 3.81, which Apple ships.
- No binaries are published for macOS. Homebrew builds from source.
