# Recording for Wireshark

`--pcapng` records what you and the device send, as raw bytes with times, in a file Wireshark opens:

```sh
zyterm /dev/ttyUSB0 -b 19200 --pcapng bus.pcapng
```

Everything that crosses the port is in it, including file transfers and bytes the screen hides. It works
together with `-l`, `--dump` and `--detach`. Starting again with the same file adds to it.

## Watching live

```sh
tail -c +1 -f bus.pcapng | wireshark -k -i -
```

## Decoding a protocol

Right-click a packet, choose **Decode As…**, and set "RTAC Serial" to your protocol. For Modbus RTU on the
command line:

```
$ tshark -r bus.pcapng -d rtacser.data,mbrtu
1 0.000000   Modbus RTU 20    Query: Unit:   1, Func:   3: Read Holding Registers
2 0.000057   Modbus RTU 21 Response: Unit:   1, Func:   3: Read Holding Registers
```

## What the times mean

- **They show when your computer sent or received a piece, not when it was on the wire.** USB adapters
  collect bytes first; FTDI chips wait up to 16 ms. Good for "who answered and when", not for measuring
  bit timing. Use a logic analyzer for that.
- **One packet is one read.** A long message can be split into several packets, and Wireshark then can't
  decode it as one.
- **CTS, DSR and the other lines** are checked a few times a second at most, so short pulses are missing.
- Bytes read while `--autobaud` searches for the speed are not recorded.
