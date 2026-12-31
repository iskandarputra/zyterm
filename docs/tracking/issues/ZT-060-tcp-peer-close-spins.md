# ZT-060: A closed TCP peer causes 100% CPU and no reconnect

- **Severity:** 🔴 high
- **Area:** loop / reconnect
- **Status:** **fixed** (2026-12-31) — see [KNOWN_ISSUES Resolved](../KNOWN_ISSUES.md#resolved)

## Root cause

The read loop treated `read() == 0` as "no data", which is right for a `VMIN=0` tty but means end-of-stream on a socket. The socket stayed readable, so `poll()` returned at once forever. With `--threaded` the worker slept and retried, and main was never told. Connection errors such as `ECONNRESET` were not in the reconnect list, and `transport_open` exited the program on a DNS failure.

## Fix

`serial_drain` and the worker treat 0 as end-of-stream on sockets, network errors count as a lost link, and `transport_open` returns errors instead of exiting.

## Verification

Old binary: 99% CPU and no reconnect. New binary: 0% CPU, reconnects, and data flows, with and without `--threaded`. `tests/integration/test_reconnect_tcp.c`.
