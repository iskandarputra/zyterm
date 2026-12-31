# ZT-054: `--metrics PATH` deletes the file at PATH

- **Severity:** 🔴 high
- **Area:** net / data loss
- **Status:** **fixed** (2026-12-31) — see [KNOWN_ISSUES Resolved](../KNOWN_ISSUES.md#resolved)

## Root cause

`metrics_start` called `unlink(path)` unconditionally to clear a stale socket. A mistyped path deleted a user's file. Paths longer than `sun_path` were bound truncated, while the full name was unlinked.

## Fix

`zt_unix_path_prepare` removes only sockets, returns `EEXIST` for anything else and `ENAMETOOLONG` for long paths. The session socket uses it too.

## Verification

The old binary deleted a test file; the new one leaves it alone and prints the reason. `test_socket_path`.
