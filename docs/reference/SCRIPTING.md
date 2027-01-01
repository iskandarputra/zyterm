# Scripts

_Last updated: 2027-01-01._

A script sends, waits for an answer and decides what to do next. It is a text file with one command
per line; `#` starts a comment. Why it is its own language:
[ADR-0013](../decisions/0013-own-script-language.md).

```
timeout 10s
send "\r"
expect {
    /login: /       goto login
    "=> "           goto uboot
    timeout         fail "the board is silent"
}

label login
send "root\r"
expect /version ([0-9.]+)/
log "firmware $1"
exit

label uboot
send "boot\r"
```

Ready-made ones are in [`contrib/scripts/`](../../contrib/scripts/): logging in, stopping U-Boot,
restarting an ESP32, and a test run for CI. The login script is tested against Linux in QEMU. The
U-Boot and ESP32 scripts have not been tried on a board yet.

## Starting one

| How | What happens |
|---|---|
| `--script FILE` | Starts with zyterm. When it ends, you go on by hand. |
| `Ctrl+A z` | Asks for a file. Again stops the running script. |
| `--dump SEC --script FILE` | No interface. zyterm ends with the script and returns its status; `SEC` is the limit, 0 for none. Device output goes to stdout. |
| `--script-check FILE` | Lists mistakes as `file:line: message`, without a device. Status 0 or 1. |

The status bar shows the line it is at. Keys, log, hooks and the web view work as usual meanwhile. If
the device goes away, `send` and the other commands that need it wait for it, up to `timeout`.

The status is 0 at the end of the file, the number given to `exit`, or 1 after `fail`, an unanswered
`expect` or any other error. That includes the `--dump` time running out.

## Commands

| Command | What it does |
|---|---|
| `send "text"` | Send it. Nothing is added: write `\r` for Enter. |
| `expect /pattern/` `[timeout 5s]` | Wait until it arrives. Without an answer the script fails. |
| `expect {` … `}` | Wait for one of several, see below. |
| `timeout 10s` | Limit for every following `expect`. Starts at 10 s. |
| `sleep 500ms` | Wait. |
| `set name "text"` | Set a variable. Names have a–z, 0–9 and `_`. |
| `if $a == "text" command` | Also `!=`, `<`, `<=`, `>`, `>=`, and `~ /pattern/`. Two numbers compare as numbers. |
| `label name`, `goto name` | Continue somewhere else. |
| `call name`, `return` | The same, and come back. |
| `dtr on`, `rts off`, `dtr pulse 100ms` | Switch a control line. |
| `break` | Send a break. |
| `baud 921600` | Change the speed. |
| `sendfile "fw.bin" ymodem` | Send a file; also `xmodem`, `zmodem`, `text`. Relative to where zyterm was started. |
| `print "text"`, `log "text"` | Show a message; `log` also writes it to the log file (text and JSON). |
| `run "command"` | Run a shell command and wait for it, see below. |
| `include "other.zs"` | Insert another file, relative to this one. |
| `exit 2`, `fail "why"` | End the script. |

Durations are `500ms`, `10s`, `1.5s` or `2m`; a plain number is seconds.

## Texts and variables

- `"double quotes"` know `\r \n \t \e \a \0 \\ \" \$ \xNN` and put in variables: `$name`, `${name}`.
- `'single quotes'` are taken as they are. One word needs no quotes.
- `$0` is what the last `expect` matched, `$1` to `$9` its groups.
- A variable without a value is an error, not an empty text.

## Waiting for an answer

```
expect {
    /login: /           goto login
    "=> "               send "boot\r"
    /error (\d+)/i      fail "error $1"
    timeout 30s         goto retry
}
```

- `/…/` is a POSIX extended regular expression, with `\d \w \s \t \n` added and `i` to ignore case.
  `"…"` is searched as it is.
- The match that comes first in the output wins. Then its command runs, if it has one, and the script
  goes on after `}`. A `timeout` line replaces the failure.
- **A match is used up,** with everything before it. What arrived earlier and was not used is still
  seen by the next `expect`.
- Colours and `\r` are removed before the search, so a line ends with `\n`.
- `$` in a pattern is the end of a **finished** line. For a prompt leave it out: `/# /`, not `/# $/`.
- `expect` sees the last 64 KB. A match that arrives in pieces can be 4 KB long.

## Shell commands

```
expect /serial=(\w+)/
set serial "$1"
run "./register.sh \"$serial\""
if $status != 0 fail "register.sh: $output"
```

`run` passes your variables as environment variables and the groups as `$1` to `$9`, and **the shell**
fills them in. So text from the device is never part of the command; put `"…"` around it, as in any
shell script. Afterwards `$status` has the exit status and `$output` up to 4 KB of its output. The
command has no input, and stops when the script is stopped.
