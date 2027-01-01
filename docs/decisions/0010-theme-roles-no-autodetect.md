# ADR-0010: Colours are roles, and the theme is chosen, not detected

- **Status:** accepted
- **Date:** 2027-01-01

## Context

zyterm's colours were escape codes typed by hand in nine files. They clashed, painted backgrounds
over transparent terminals, could not be switched off in one place, and were unreadable on a light
background.

Three questions had to be settled: where colours live, which themes exist, and whether zyterm
should work out by itself if the terminal is light or dark.

## Decision

1. **Drawing code names a role, never a colour.** Roles are text, strong, muted, faint, accent, ok,
   warn and err. `src/core/theme.c` is the only file that turns a role into an escape, for truecolor,
   256, 16 or no colours. `make theme-check` enforces this in CI.
2. **No backgrounds,** except for `--watch` highlights. The operator's own background shows through.
3. **Three themes:** `dark` (default), `light` and `mono`. Mono sends bold, dim and reverse only.
4. **The operator picks the theme** with `--theme`, `theme =` in a profile, or the settings menu.
   A non-empty `NO_COLOR` selects mono unless one of those says otherwise.
5. **A state is never shown by colour alone.** It also has a word or a symbol.

## Why no automatic detection

A terminal can be asked for its background colour (OSC 11), but:

- the answer arrives on stdin, mixed with what the operator types, so zyterm would have to wait at
  start-up or risk sending the reply to the device;
- inside `tmux` or `screen` the answer may be missing or belong to another terminal;
- `COLORFGBG` is set by few terminals and goes stale when the theme changes.

A wrong guess looks worse than a fixed default, and a serial console must never send stray bytes to
the board.

## Consequences

- People with a light terminal set the theme once, in a profile.
- Device colours are not affected by any theme ([ADR-0009](0009-device-rx-sgr-only-filter.md));
  `--no-sgr` is the switch for those.
- A new theme is one more table in `theme.c`.
