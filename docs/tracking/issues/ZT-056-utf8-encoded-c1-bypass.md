# ZT-056: UTF-8-encoded C1 controls bypass the device escape filter

- **Severity:** 🔴 high
- **Area:** render / security
- **Status:** **fixed** (2026-12-31) — see [KNOWN_ISSUES Resolved](../KNOWN_ISSUES.md#resolved)

## Root cause

The filter neutralized raw bytes `0x80`–`0x9F` but passed any UTF-8 sequence. `C2 9B` decodes to U+009B, which is CSI, so on a terminal that honours C1 controls a device could send cursor, title or clipboard sequences. This is a variant of ZT-003 and ZT-041.

## Fix

Hold each UTF-8 character until it is complete, pass it only if it is valid and not U+0080–U+009F, and show everything else in `M-` notation.

## Verification

The old binary passed `C2 9B` to the terminal; the new one does not, and accented letters, `€` and emoji still pass, also when split across reads. `test_render`.
