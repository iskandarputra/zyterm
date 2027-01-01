# ADR-0015: CAN frames become lines of text

- **Status:** accepted
- **Date:** 2027-01-01

## Context

Many boards have CAN next to their serial console, and cheap adapters such as CANable appear as a serial
port that speaks "slcan", a text protocol from LAWICEL. In zyterm they showed as `t1232DEAD`.

## Decision

1. **Decode slcan in zyterm** (`--can`, `src/proto/can.c`), not through the Linux kernel. It needs no
   root and no `slcand`, and works on macOS and over `tcp://`.
2. **Frames become lines as `candump` prints them, before anything else sees them.** History, search,
   log, hooks, scripts and the web view work without knowing about CAN.
3. **Listening only, unless `tx` is given.** Even a harmless node on a car or machine bus acknowledges
   frames, and a wrong bit rate disturbs everyone.
4. **Two dialects.** LAWICEL is the default. `canable` is the CANable 2 firmware: no confirmation, its own
   command for listening only, and FD.
5. **Say what is not known.** Firmware that confirms nothing leaves a `?` behind the bit rate. A refused
   command is named.

## Alternatives

- **SocketCAN (`can0`)** reaches more adapters, and the kernel handles timing. It is Linux only and a
  second kind of port next to serial and TCP. Possible later; the frame format and views stay the same.
- **Decoding with DBC files:** `cantools` does it from our log (`--log-format candump`).

## Consequences

- `--frame`, `--map-in` and `--map-out` don't apply with `--can`.
- Time stamps are taken when the frame arrives here, not on the bus. USB adds milliseconds.
- 800 kbit/s is refused for `canable`, because that firmware runs at 750 under the same command.
