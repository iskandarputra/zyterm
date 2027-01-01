# zyterm

[![CI](https://github.com/iskandarputra/zyterm/actions/workflows/ci.yml/badge.svg)](https://github.com/iskandarputra/zyterm/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Version](https://img.shields.io/badge/version-1.8.0-green.svg)](https://github.com/iskandarputra/zyterm/releases)

> A simple serial terminal for people who work with hardware every day.

<div align="center">
  <img src="docs/assets/zyterm-demo.gif" alt="zyterm listing the serial ports, then a board's boot log, a snippet found while typing, a lost link and the reconnect, a search, and a file being sent" width="100%">
</div>

```sh
make
./zyterm      # choose your board from a list
```

That's pretty much it. You get a live HUD, scrollback, and search out of the box. No config files to write, no dependencies to chase down.

---

## Why zyterm?

`screen`, `minicom`, `picocom` and `tio` already cover the basics well. If you want the safe choice,
use `tio` for everyday serial work, or `screen` for sessions that must outlive your terminal.

zyterm puts a few things in one place: scrollback you can search, an input line the device can't
print over, file transfer, scripts, sessions that keep running, protocol decoders, a browser view, and
a render path that treats device bytes as untrusted.

What you get:

- **An input bar the device can't scroll over** — ANSI scroll regions split HUD, output and prompt into three zones. `--threaded` adds an optional reader draining into a lock-free ring, for rates the main loop can't keep up with.
- **Port list** — Plain `zyterm` lists the serial ports with the name of each adapter. Plug one in and it appears.
- **Settings that come back** — `Ctrl+A o`, then `s`, saves them for the adapter. Next time they load by themselves.
- **Values into a table** — `--extract '/temp=([0-9.]+)/=log.csv,temp'` adds a row for every line that matches.
- **Text at the board's speed** — `--pace 20ms` waits after each line of a paste or a text file, for boards that drop characters.
- **Snippets and history** — `Ctrl+A .` finds both as you type. History is saved only if you ask, and not what you type at a password prompt.
- **Scrollback search** — `Ctrl+A` then `/`. Plain text, not regex. Ignores case unless you type a capital.
- **Live status bar** — Device, speed, throughput and a sparkline. On a narrow terminal the least important items make room.
- **Calm colours** — One accent colour, and amber or red only when something needs attention. `--theme light` and `--theme mono` are there too, and `NO_COLOR` is respected.
- **Survives USB unplug** — Scrollback, search and copy keep working while the link is down. Reconnect restores the live tail without moving your view.
- **Sessions that keep running** — Start with `--detach NAME`, close the window or lose SSH, and come back with `--attach NAME`, history included.
- **Files and scripts** — XMODEM and YMODEM are built in, ZMODEM uses `lrzsz`. [Scripts](docs/reference/SCRIPTING.md) send, wait for an answer and decide, also in CI.
- **Full-screen programs** — `Ctrl+A v` gives `vi`, `top` or a boot menu the whole window.
- **More than a UART** — [CAN](docs/guide/can.md) through slcan adapters, text from a chip's [SWO pin](docs/guide/debug-probes.md), and [recording for Wireshark](docs/guide/wireshark.md). CAN, SWO and RS-485 are tested with simulated devices only, not yet on hardware.
- **Single C binary** — libc is the only runtime dependency. Linux is the supported target. macOS is a [beta](docs/decisions/0014-macos-beta.md): built and tested in CI, not yet with real adapters.

### How it compares

Checked against each tool's manual and source at the version named. Doubtful cells
were tested by running the Ubuntu packages on simulated ports (2027-01-02).

|                                                 | minicom 2.10 | picocom 3.1  | screen 4.9.1 |   tio 3.9    | zyterm 1.8.0 |
| ----------------------------------------------- | :----------: | :----------: | :----------: | :----------: | :----------: |
| Full-screen programs on the board (`vi`, menus) |      ✓       |      ✓       |      ✓       |      ✓       |      ✓       |
| In your distro's repositories                   |      ✓       |      ✓       |      ✓       |      ✓       |      —       |
| Packaged for macOS (Homebrew)                   |      ✓       |      ✓       |      ✓       |      ✓       |    own tap   |
| Scripting, to automate a session                |      ✓       |      ·       |      ·       |      ✓       |      ✓       |
| Sending and receiving files                     |      ·       |      ·       |      ·       |      ✓       |      ✓       |
| Setting DTR and RTS by hand                     |      ·       |      ✓       |      —       |      ✓       |      ✓       |
| RS-485 mode                                     |      ✓       |      —       |      —       |      ✓       |      ✓       |
| Session survives closing the terminal           |      —       |      —       |      ✓       |      —       |      ✓       |
| Lists the serial ports of the computer          |      —       |      —       |      —       |      ✓       |      ✓       |
| Pauses while sending text, for slow boards      |      ✓       |      ·       |      ✓       |      ✓       |      ✓       |
| Search back through the output                  |      ✓       |      —       |      ✓       |      —       |      ✓       |
| Search that ignores upper and lower case        |      ✓       |      —       |      ✓       |      —       |      ✓       |
| Reconnects when the device drops                |      ✓       |      —       |      —       |      ✓       |      ✓       |
| A second terminal can join the session          |      —       |      —       |      ✓       |      ✓       |      ✓       |
| Timestamp on each line of the log               |      ✓       |      —       |      ·       |      ✓       |      ✓       |
| Hex view of the output                          |      ✓       |      ·       |      —       |      ✓       |      ✓       |
| Connects out over the network                   |      ·       |      —       |      ·       |      —       |      ✓       |
| Live data rate on screen                        |      —       |      —       |      —       |      ·       |      ✓       |
| Packet decoders (COBS / SLIP / HDLC) + CRC      |      —       |      —       |      —       |      —       |      ✓       |
| JSON logs                                       |      —       |      —       |      —       |      —       |      ✓       |
| CAN bus view, through an slcan adapter          |      —       |      —       |      —       |      —       |      ✓       |
| Text from a chip's SWO debug pin                |      —       |      —       |      —       |      —       |      ✓       |
| Recording for Wireshark, both directions        |      —       |      —       |      —       |      —       |      ✓       |
| View in a web browser                           |      —       |      —       |      —       |      —       |      ✓       |

✓ yes · partly, or via an external tool — no

Notes on the close calls:

- **Full-screen programs** — zyterm does this on request (`Ctrl+A v`), like the others but with clipboard,
  title and window codes blocked. In the normal view it shows such codes as text.
- **Closing the terminal** — `screen` always keeps the session, zyterm when started with `--detach NAME`.
  `tio --socket` lets others join, but ends with its window.
- **Reconnect** — on by default in `minicom` and `tio` too. `minicom` waits for the same device
  name; `tio --auto-connect` and zyterm's `--port-glob` / `--match-vid-pid` can find a new one.
- **Search** — `screen` is best (`/`, `?`, incremental, `ignorecase`). `minicom` has `s` and `S`.
  zyterm's is plain text, and ignores case until you type a capital letter.
- **RS-485** — zyterm sets the same kernel options as the others and reports the ones a driver
  ignores. It is tested against a simulated driver only, not yet on RS-485 hardware.
- **Scripting** — `minicom` ships `runscript`, `tio` embeds Lua, which is a full language; zyterm has
  a [small one of its own](docs/reference/SCRIPTING.md). `picocom` has `--initstring` and external
  commands, `screen` has `-X stuff`.
- **File transfer** — `tio` has XMODEM and YMODEM built in; `minicom`, `picocom` and `screen` call
  tools such as `lrzsz`. zyterm has both built in too, and runs `lrzsz` for ZMODEM.
- **Pauses** — `minicom`, `tio` and zyterm can wait after each character and each line, `screen` after each
  character of a paste (`slowpaste`). `picocom` can use `ascii-xfr`.
- **Network** — `minicom` opens raw `tcp:` (undocumented), `screen` opens telnet, zyterm does both.
  `tio --socket` listens instead of connecting out.
- **Partial cells** — `screen` stamps its log only after inactivity; `picocom` maps characters to
  hex; `minicom` can drop DTR to hang up; `tio` prints byte totals on request.

## Quick Start

```sh
git clone https://github.com/iskandarputra/zyterm.git
cd zyterm
make
./zyterm /dev/ttyUSB0 -b 115200
```

Don't know your port? Run `./zyterm` without one and choose it from a list.

To quit, press `Ctrl+A` then `q` (or `x`).

## The Essentials

Most things are behind `Ctrl+A`. Press it to open the command menu, or use these shortcuts directly:

| Shortcut                | Action                         |
| :---------------------- | :----------------------------- |
| `Ctrl+A` then `q` / `x` | Quit                           |
| `Ctrl+A`                | Open the command menu          |
| `Ctrl+A` then `?` / `k` | Show all keybindings           |
| `Ctrl+A` then `/`       | Search through scrollback      |
| `Ctrl+A` then `l`       | Toggle logging to a file       |
| `Ctrl+A` then `o`       | Open the settings dialog       |
| `Ctrl+A` then `r`       | Force reconnect                |
| `PgUp` / `PgDn`         | Scroll through history         |
| `Ctrl+A` then `c`       | Clear the screen               |
| `Ctrl+A` then `u` / `U` | Send / receive a file          |
| `Ctrl+A` then `v`       | Full-screen mode, on and off   |
| `Ctrl+A` then `w`       | Set or pulse DTR and RTS       |
| `Ctrl+A` then `z`       | Run or stop a script           |
| `Ctrl+A` then `d`       | Leave a background session     |

There's more — F-key macros, hex view, bookmarks, framing decoders — and you can discover those at your own pace via `Ctrl+A ?` or in the [getting-started guide](docs/guide/getting-started.md). The full key catalogue lives in [docs/reference/KEYBINDINGS.md](docs/reference/KEYBINDINGS.md).

## A Few Handy Recipes

Capture boot output for 30 seconds, then exit:

```sh
./zyterm /dev/ttyUSB0 --dump 30 -l boot_capture.log
```

Highlight error lines so they stand out:

```sh
./zyterm /dev/ttyUSB0 --watch ERROR --watch panic
```

Keep a session running in the background, and come back to it later:

```sh
./zyterm --detach myboard /dev/ttyUSB0
./zyterm --attach myboard
```

Send a file, or run a script and get its exit status:

```sh
./zyterm /dev/ttyUSB0 --send firmware.bin
./zyterm /dev/ttyUSB0 --script test.zs --dump 60
```

Show a CAN bus, or record both directions for Wireshark:

```sh
./zyterm --can 500k /dev/ttyACM0
./zyterm /dev/ttyUSB0 --pcapng bus.pcapng
```

Replay a saved log:

```sh
./zyterm --replay boot_capture.log
```

Watch the session live in a browser (loopback only; the write routes are origin-pinned, and `--http-token` adds a bearer-token gate before you tunnel the port anywhere):

```sh
./zyterm /dev/ttyUSB0 --http 8080 --http-token "$(openssl rand -hex 16)"
```

## Installation

### Ubuntu / Debian (.deb)

Grab the latest `.deb` (amd64 or arm64) from the [Releases page](https://github.com/iskandarputra/zyterm/releases) and install:

```sh
sudo dpkg -i zyterm_*.deb
```

To check where a download comes from (releases after 1.7.0): `gh attestation verify zyterm_*.deb --repo iskandarputra/zyterm`.
Without the GitHub tool, `sha256sum -c --ignore-missing SHA256SUMS` finds a damaged file.

### Homebrew (macOS beta, Linux)

```sh
brew install iskandarputra/zyterm/zyterm
```

Homebrew builds it from source, from zyterm's [own tap](https://github.com/iskandarputra/homebrew-zyterm).

### Build from source

You need a C compiler and `make`. That's the whole list.

```sh
make
sudo make install
```

Or use the convenience script, which also handles formatting, linting, and packaging:

```sh
./build.sh install
```

### What about dependencies?

zyterm doesn't link against any external libraries at build time. The only runtime dependency is your system's libc.

For clipboard support on X11 desktops, zyterm quietly tries to load `libxcb.so.1` at runtime using `dlopen`. This library is already present on virtually every graphical Linux system (it ships as a runtime dependency of GTK, Qt, Mesa, etc.), so in practice clipboard "just works" without you installing anything extra. If it's not there — say, on a headless server or over SSH — zyterm falls back to OSC 52 terminal escapes or helper tools like `xclip` / `wl-copy`.

## Documentation

The docs live under [`docs/`](docs/README.md) and are organized by kind — reference (how it works now), guides (task-oriented learning), design notes, and decisions. Start at the [documentation map](docs/README.md) to find your way around.

| Resource                                             | What's in it                                    |
| :--------------------------------------------------- | :---------------------------------------------- |
| [Documentation map](docs/README.md)                  | Router for everything below                     |
| [Getting started](docs/guide/getting-started.md)     | Your first session, step by step                |
| [CLI reference](docs/reference/CLI.md)               | Every command-line flag, verified against `src` |
| [Keybindings](docs/reference/KEYBINDINGS.md)         | The full in-app key catalogue                   |
| [Scripting](docs/reference/SCRIPTING.md)             | Commands and examples for scripts               |
| [Guides](docs/guide/README.md)                       | CAN, Wireshark, debug probes, logging and more  |
| [Architecture](docs/reference/ARCHITECTURE.md)       | How the codebase is organized                   |
| [Contributing](CONTRIBUTING.md)                      | How to send patches, style rules, testing       |
| [Security](SECURITY.md)                              | Trust boundaries and how to report issues       |

## What's Inside

Plain C11, split into nine modules under `src/` — core, serial, log, proto, render, tui, net, ext, loop — plus `main.c`. Run `make modules` if you're curious about the breakdown. The code is meant to be readable — if you want to see how something works, have a look around `src/`, and [docs/reference/ARCHITECTURE.md](docs/reference/ARCHITECTURE.md) maps the layout.

## License

MIT. See [LICENSE](LICENSE).

---

_zyterm builds on ideas from every serial terminal that came before it. If it's useful to you, that makes us happy. Stars, bug reports, and patches are always welcome._
