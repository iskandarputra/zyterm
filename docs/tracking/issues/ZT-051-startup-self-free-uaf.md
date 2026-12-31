# ZT-051: `--filter`, `--metrics` and `--detach` read freed memory at startup

- **Severity:** 🔴 high
- **Area:** ownership
- **Status:** **fixed** (2026-12-31) — see [KNOWN_ISSUES Resolved](../KNOWN_ISSUES.md#resolved)

## Root cause

`main` passes the ctx's own string to the start function (`filter_start(&c, c.ext.filter_cmd)`). The function freed that field and then called `strdup` on its argument, which was the same pointer.

## Fix

Copy the argument first, then free the old string and store the copy. All three functions had the same code and are fixed the same way.

## Verification

Each option was reported as heap-use-after-free by ASan on an ordinary start; clean after the fix. `test_startup_strings` covers all three.
