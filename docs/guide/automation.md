# Automation: profiles, macros, and hooks

This guide covers the three ways to make zyterm do work for you without typing the same
things over and over: **profiles** (saved configurations you can reload and hot-edit),
**F-key macros** (canned byte sequences), and **event hooks** (run a command or inject
bytes when something happens on the wire).

All three are configured from the command line. None of them require a config file to
exist up front — profiles create one for you with `--profile-save`.

See also: [CLI reference](../reference/CLI.md) · [Keybindings](../reference/KEYBINDINGS.md) ·
[Recipes](recipes.md) · [Troubleshooting](troubleshooting.md).

---

## Profiles

A profile is a tiny INI file holding the connection and protocol settings you reach for
on a given board. You load one with `--profile <name>` and snapshot the current flags
into one with `--profile-save <name>`.

### Where profiles live

Profiles are stored at:

```
$XDG_CONFIG_HOME/zyterm/<name>.conf      # if XDG_CONFIG_HOME is set
~/.config/zyterm/<name>.conf             # otherwise
```

(`src/ext/profile.c:39` resolves the path; parent directories are created with mode
`0700` on save.) There is no separate "profiles directory" registry — a profile is just
its `.conf` file, named after the profile.

### Saving a profile

Pass `--profile-save <name>` alongside the flags you want to capture. zyterm snapshots
**every CLI-supplied setting** (the save happens after the whole argument list is parsed,
so flags written after `--profile-save` are captured too) and then exits before opening
the device:

```sh
zyterm --baud 921600 --parity n --frame slip --crc ccitt \
       --map-out crlf --profile-save myboard
```

That writes `~/.config/zyterm/myboard.conf`:

```ini
# zyterm profile: myboard
device = /dev/ttyUSB0
baud = 921600
data_bits = 8
parity = n
stop_bits = 1
reconnect = true
osc52 = true
frame = slip
crc = ccitt
log_format = text
map_out = crlf
map_in = none
```

### Recognized keys

zyterm understands these keys. Others are ignored, and a save keeps them, like your comments, at the
top of the file:

| Key          | Values                                  | Maps to            |
|--------------|-----------------------------------------|--------------------|
| `device`     | a path or URL                           | the connect target |
| `baud`       | integer                                 | `--baud`           |
| `data_bits`  | `5`–`8`                                  | `--data`           |
| `parity`     | `n` / `e` / `o`                          | `--parity`         |
| `stop_bits`  | `1` / `2`                                | `--stop`           |
| `reconnect`  | `true` / `false`                         | `--reconnect`      |
| `osc52`      | `true` / `false`                         | `--osc52`          |
| `frame`      | `raw`/`cobs`/`slip`/`hdlc`/`lenpfx`      | `--frame`          |
| `crc`        | `none`/`ccitt`/`ibm`/`crc32`             | `--crc`            |
| `flow`       | `none`/`rtscts`/`xonxoff`                | `--flow`           |
| `log_format` | `text`/`json`/`raw`/`candump`            | `--log-format`     |
| `map_out`    | `none`/`cr`/`lf`/`crlf`/`cr-crlf`/`lf-crlf` | `--map-out`     |
| `map_in`     | same as `map_out`                       | `--map-in`         |
| `history`    | `true` / `false`                         | `--history`        |
| `pace`       | `20ms` or `20ms,2ms`                     | `--pace`           |
| `theme`      | `dark`/`light`/`mono`                    | `--theme`          |
| `echo`       | `true` / `false`                         | `--echo`           |
| `hex`        | `true` / `false`                         | `--hex`            |
| `timestamps` | `true` / `false`                         | `--ts`             |
| `tx_timestamps` | `true` / `false`                      | `--tx-ts`          |
| `level_colors` | `true` / `false`                       | `--no-color`       |
| `device_colors` | `true` / `false`                      | `--no-sgr`         |
| `hide_dbg`, `hide_inf` | `true` / `false`               | `--mute-dbg`, `--mute-inf` |
| `mouse`      | `true` / `false`                         | `Ctrl+A m`         |
| `watch_beep` | `true` / `false`                         | `--watch-beep`     |
| `watch`      | a regex, may be repeated                 | `--watch`          |
| `macro1` … `macro12` | text                             | `--macro`          |

Lines beginning with `#` or `;` are comments.

### Loading a profile

```sh
zyterm --profile myboard /dev/ttyUSB0
```

A flag on the command line wins over the profile, wherever it stands. `--watch` adds to the profile's
patterns. A device on the command line wins over the profile's `device` key.

### Settings that come back

You don't need a profile for the usual case, one board on one adapter:

1. Connect and set things up in `Ctrl+A o`.
2. Press `s` there. That saves the settings for this adapter.
3. Next time you connect to it, they load by themselves. The status bar names the file, and so
   does page 1 of the settings menu.

The file is `~/.config/zyterm/devices/<id>.conf`, with the same keys as a profile. An adapter is known by
its USB vendor, product and serial number, so it can move to another socket or another `ttyUSB` number.
Many cheap adapters, such as the CH340, have no serial number. Those are known by the USB socket they
are plugged into, and zyterm says so when you save. Some makers give every adapter the same serial
number (often `0001`); those share one file.

Theme and clipboard are saved there only if you changed them while connected. For settings you want on
every port, write `~/.config/zyterm/config.conf`:

```ini
theme = light
timestamps = true
```

The order is `config.conf`, then the adapter's file or `--profile`, then flags; the last one wins. Saved
settings also apply to `--dump` and transfers. `--no-config` skips both files, which is what you want in a
script that must behave the same on every computer. To forget an adapter, delete its file.

With `--profile`, the adapter's file is not used, and `s` saves in the profile.

### History and snippets

**History.** `Up` and `Ctrl+A .` recall what you sent in this session. To keep it for the next one, start with
`--history`, or write `history = true` in `~/.config/zyterm/config.conf`. Each adapter has its own file in
`~/.local/state/zyterm/`, which only you can read, with at most 1,000 lines.

Passwords:

- What you type while the board shows a password prompt is not kept, not even for `Up`.
- zyterm recognises a prompt by words such as "password", "passphrase" or "PIN". **It can miss an unusual
  one.** Start the line with a space if in doubt: such a line is never saved.
- A command that contains a secret is saved like any other. A space in front helps here too.
- Delete the file to forget everything.

**Snippets** are commands with a name. Write them in `~/.config/zyterm/snippets`:

```ini
# name = text
net up = setenv ipaddr 10.0.0.2; ping 10.0.0.1
flash  = run update
```

`Ctrl+A .` lists snippets first, then history. Type to narrow the list, choose with the arrow keys, and
`Enter` puts the text in the input line. Nothing is sent before you press `Enter` again. To send something
with a single key, use a macro.

### Hot-reload

When you start with `--profile <name>`, zyterm watches the profile file and reloads it
automatically when you save an edit — no restart needed
(`src/ext/profile_watch.c`). You'll see a `config reloaded:` notice in the scrollback.

A few details worth knowing (on macOS the file is checked twice a second instead):

- The watch is on the *parent directory*, filtered by filename, so it survives the
  atomic-rename save that vim, neovim, helix, VS Code, `sed -i`, and friends use
  (`src/ext/profile_watch.c:9`).
- Bursts of events from a single save are coalesced: the file is loaded once it has been quiet for
  200 ms, so one `:w` triggers one reload of the finished file.
- **Runtime-safe keys take effect immediately** (line-ending maps, log format, framing
  enum, CRC enum, reconnect/osc52 toggles). **`baud`, `device`, `parity`, and the other
  serial-line settings are loaded into memory but do not reach the live serial fd until
  you reconnect** (`Ctrl+A r`, or a hang-up if `--reconnect` is on). zyterm prints a
  notice reminding you of this (`src/ext/profile_watch.c:146`).

---

## F-key macros

A macro binds one of the function keys **F1–F12** to a byte string that is sent to the
device when you press the key. Define them with `--macro F<n>=<string>`:

```sh
zyterm --macro F1='version\r' \
       --macro F2='reboot\r' \
       --macro F5='\x03' \
       /dev/ttyUSB0
```

`n` must be `1`–`12` (`src/main.c:533`). Pressing `F1` then sends `version\r` over the
wire. Macros are sent with the same trickle/flow-aware path as typed input
(`macro_fire`, `src/proto/macros.c:126`).

### Escape sequences

The string is expanded by `expand_escapes` (`src/proto/macros.c:87`). Supported escapes:

| Escape | Meaning                          |
|--------|----------------------------------|
| `\r`   | carriage return (0x0D)           |
| `\n`   | line feed (0x0A)                 |
| `\t`   | tab (0x09)                       |
| `\\`   | a literal backslash              |
| `\xNN` | one byte from **exactly two** hex digits (e.g. `\x1b` = ESC) |

Any other `\X` emits the literal character `X`. Note that `\xNN` consumes precisely two
hex digits; there is no octal `\NNN` escape. To send a control byte, use its hex form —
e.g. `\x03` for Ctrl-C/ETX, `\x04` for EOT, `\x1a` for the XMODEM/CP-M EOF.

The expanded macro is capped at 1 KiB (`exp[1024]`).

> Tip: `--macro` accepts the key with a lowercase `f` too (`F1` or `f1`). The argument
> form is strict: it must contain `=`, e.g. `--macro F3=AT\r`.

---

## Event hooks

Hooks let zyterm react to the device. There are three event kinds, all registered from
the command line and implemented in `src/ext/hooks.c`:

| Flag                          | Fires when…                                         |
|-------------------------------|-----------------------------------------------------|
| `--on-match '/REGEX/=ACTION'` | a received line matches the POSIX extended regex     |
| `--on-connect '<ACTION>'`     | the device opens                                     |
| `--on-disconnect '<ACTION>'`  | the device closes / hangs up                         |

Up to 16 hooks may be registered total (`ZT_HOOK_MAX`, `src/ext/hooks.c:51`). Each `--on-match` hook
is rate-limited to fire at most once per 100 ms, so a device spewing the same line cannot
fork thousands of children (`src/ext/hooks.c:52`).

### The `--on-match` spec

The argument is `/PATTERN/=ACTION`. The pattern is everything between the leading `/`
and the `/=` delimiter; backslash escapes inside the pattern are honoured, so `\/`
matches a literal slash (`rule_split`, `src/ext/hooks.c:155`). The regex is
compiled with `REG_EXTENDED | REG_NEWLINE`. A bad regex or a malformed spec logs a notice
and the hook is skipped — zyterm still starts.

```sh
# Beep and log when the firmware panics:
zyterm --on-match '/PANIC|Oops|Kernel panic/=notify-send "device panic"' /dev/ttyUSB0
```

### Two action kinds

An ACTION is dispatched one of two ways (`fire_hook`, `src/ext/hooks.c:138`):

1. **`send:` prefix — inject bytes onto the wire.** Everything after `send:` is run
   through the *same* escape expander as F-key macros (`\r \n \t \\ \xNN`). This is the
   way to auto-respond to a prompt:

   ```sh
   # When the bootloader prints "login:", send the username:
   zyterm --on-match '/login:/=send:root\r' /dev/ttyUSB0

   # Send an init string as soon as we connect:
   zyterm --on-connect 'send:AT+INIT\r' /dev/ttyUSB0
   ```

2. **Anything else — shell out.** The action is run as `/bin/sh -c <action>` in a forked
   child. stdin is redirected to `/dev/null` (so the hook can't steal your keystrokes);
   stdout/stderr stay attached to your terminal, so the command's output appears inline.
   zyterm does **not** wait on the child — it is reaped opportunistically by the main
   loop's `hooks_reap` (`src/ext/hooks.c:255`). Up to 32 outstanding children are tracked.

### Scripts

For anything with more than one step, write a script:

```
send "\r"
expect /login: / timeout 90s
send "root\r"
expect "# "
log "logged in"
```

```sh
zyterm --script login.zs /dev/ttyUSB0                      # then go on by hand
zyterm --dump 300 --script test-run.zs /dev/ttyUSB0; echo $?   # for CI
```

`Ctrl+A z` starts or stops one in a running zyterm. All commands are in
[SCRIPTING.md](../reference/SCRIPTING.md), examples in [`contrib/scripts/`](../../contrib/scripts/).

## Sessions that outlive the window

```sh
zyterm --detach bench -l bench.log /dev/ttyUSB0   # start, and open it here
# Ctrl+A d leaves it running, and so does closing the window or losing SSH
zyterm --sessions                                 # what is running
zyterm --attach bench                             # back, with the whole history
zyterm --attach bench --take                      # also if another window has it
```

`Ctrl+A q` inside ends the session. Logging, hooks, the web view and reconnecting work all the time.

Start one from a script or at boot with `--headless`; it returns as soon as the session runs:

```sh
zyterm --detach bench --headless -l /var/log/bench.log /dev/ttyUSB0
```

In a systemd unit that is `Type=forking`. To type something into a session from a script, pipe it:
`printf 'reset\r' | zyterm --attach bench`; it keeps showing output until you stop it.

If sessions end when you log out, the system is set to end your background processes
(`KillUserProcesses=yes` in systemd). `loginctl enable-linger` allows them to stay.

## Environment passed to shell hooks

A shelled-out hook receives these variables (`run_shell_action`, `src/ext/hooks.c:92`):

| Variable         | Value                                                      |
|------------------|------------------------------------------------------------|
| `ZYTERM_PORT`    | the device path or URL we're connected to                  |
| `ZYTERM_BAUD`    | serial baud as a decimal string (`0` for socket transports)|
| `ZYTERM_LINE`    | the matched RX line, NUL-terminated, capped at 1 KiB (match events only) |
| `ZYTERM_MATCH`   | the regex's first group, or the matched text if it has no groups |
| `ZYTERM_1` … `ZYTERM_9` | the groups of the regex; unset for a group that took no part |
| `ZYTERM_PATTERN` | the original regex source text (match events only)         |

```sh
# Tell me when it gets hot:
zyterm --on-match '/temp=([0-9]+)/=[ "$ZYTERM_1" -gt 80 ] && notify-send "$ZYTERM_1 degrees"' /dev/ttyACM0
```

Always put the variables in double quotes: their text comes from the device. To collect values in a file, use
`--extract` below, which doesn't start a program for every line and misses none.

## Values into a table

```sh
zyterm --extract '/temp=([-0-9.]+) hum=([0-9.]+)/=climate.csv,temp,hum' /dev/ttyACM0
```

Each line that matches adds a row with the time, then one column per group:

```
time,temp,hum
2027-01-01 20:31:05.123,21.5,40
2027-01-01 20:31:06.124,21.6,40
```

- The names are optional (`value1`, `value2`, …). A regex without groups gives one column, the matched text.
- A file name that ends in `.jsonl` gets one JSON object per line, with the time in UTC.
- An existing file is continued, without a second header. If its columns are different, zyterm refuses to start.
- It can be given up to 8 times. It also works with `--dump`, in background sessions and in a replay, where
  the time is that of the replay.
- Text that a spreadsheet would run as a formula, such as `=1+1`, gets a `'` in front. Numbers such as `-3.5` stay
  numbers.
- If the disk is full, zyterm says so once and goes on. Rows are written whole or not at all.
- Colour codes are removed before matching. A file name can't contain a comma.

### Hooks and the trust boundary

Hooks run arbitrary shell commands. Only register hooks whose actions you control. The
related concern for the HTTP bridge — that anyone who can reach the loopback port can
inject TX — is covered in the [recipes security note](recipes.md#the-http-browser-view)
and [SECURITY.md](../../SECURITY.md).

---

## Putting it together

A typical board profile combines all three. Save it once:

```sh
zyterm --baud 115200 --map-out crlf \
       --macro F1='\x03' --macro F2='reboot\r' \
       --on-connect 'send:\r' \
       --on-match '/PANIC/=notify-send "panic on $ZYTERM_PORT"' \
       --port-glob '/dev/ttyUSB*' \
       --profile-save lab
```

Then every session is just:

```sh
zyterm --profile lab
```

…and you can tweak the macros or line-ending maps live by editing
`~/.config/zyterm/lab.conf` while it's running.

For hardware-oriented end-to-end workflows, continue to [Recipes](recipes.md).
