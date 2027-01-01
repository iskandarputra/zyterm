# ADR-0011: Full-screen mode lends the terminal to the device

- **Status:** accepted
- **Date:** 2027-01-01

## Context

Programs such as `vi`, `top`, `menuconfig` or a boot menu draw the whole screen with cursor moves.
zyterm shows those as inert text ([ADR-0009](0009-device-rx-sgr-only-filter.md)), and its bars take
two or three rows, so such programs could not be used. The raw mode (`Ctrl+A G`) lets every escape
through, but line by line and under the bars.

Two ways were considered: a terminal emulator inside zyterm that draws the device's screen between
the bars, or stepping aside as `picocom` and `tio` do.

## Decision

1. **zyterm steps aside.** `Ctrl+A v` or `--fullscreen` releases the alternate screen, the mouse and
   the scroll region, and zyterm draws nothing until the mode ends. The operator's terminal draws the
   device's output.
2. **An allow-list filter stays in between** (`screen_filter`). Cursor moves, erasing, colours,
   character sets and screen modes pass. These are dropped: all strings (OSC, DCS, APC, PM, SOS and
   `ESC k`, so clipboard, title and links), window operations, printing, erasing the terminal's
   history, and keyboard modes that would change how `Ctrl+A` is encoded.
3. **Ctrl+A stays zyterm's.** `Ctrl+A v` returns, `Ctrl+A Ctrl+A` sends one, and any other command
   returns first and then runs.
4. **Leaving undoes everything** the device may have switched on. Crash clean-up sends the same codes.
5. **The window size is typed only on request** (`Ctrl+A V` sends `stty rows R cols C`). At a login or
   boot prompt it would be garbage.

## Why not an emulator

It would be the largest and most exposed part of zyterm, and would still draw worse than the terminal
the operator already has.

## Consequences

- Logs, the web view and attached sessions keep getting the output. The history, `--watch`,
  `--on-match`, `--filter` and `--frame` rest in this mode, because there are no lines to work on.
- Terminal queries (`CSI 6n`, `CSI c`) pass, and the terminal's answer goes to the device. Programs
  use them to find the screen size.
- After returning, the device's screen is not redrawn by entering again. `Ctrl+L` does that in most
  programs.
- A device can still draw a misleading screen while the mode is on. That is what the operator asked
  for, and why it is never switched on by the device.
