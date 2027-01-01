# Debug probes, Bus Pirate and logic analyzers

zyterm is a terminal: it shows text from anything that looks like a serial port or a TCP port. This page
shows how to reach the output of a debug probe, and which tool to use when a terminal is the wrong one.

**What was checked:** the SWO decoder against pyOCD's, and the OpenOCD and sigrok commands against OpenOCD
0.12 and sigrok-cli 0.7.2. None of it was tried with a real probe, chip or Bus Pirate.

## SWO: printf through the debug pin (Cortex-M3 and up)

Connect the chip's SWO pin to RX of a USB serial adapter, and GND to GND. Then:

```sh
zyterm --itm -b 2000000 /dev/ttyUSB0
```

`-b` is the SWO speed your firmware or debugger sets. The adapter has to support it: FT232H and CP2102N
do 2 Mbaud, a plain CP2102 doesn't. `--itm` shows port 0, which `ITM_SendChar()` uses; `--itm=1` shows
port 1. Everything else in the stream is skipped.

| Status bar | Meaning |
|---|---|
| `ITM 0` | Text is arriving, or nothing at all |
| `ITM 0 other ports only` | Data arrives, but not for this port |
| `ITM 0 5 lost` | The chip printed faster than the pin sends. Raise the speed or print less |

If you see garbage, the speed is wrong, or the chip's *formatter* is on. Turn it off with
`TPI->FFCR = 0x100;`.

With an ST-Link or J-Link, OpenOCD can pass the SWO data on over TCP:

```sh
openocd -f interface/stlink.cfg -f target/stm32l4x.cfg \
  -c "stm32l4x.tpiu configure -protocol uart -output :3344 -traceclk 80000000 -pin-freq 2000000 -formatter off" \
  -c "init; stm32l4x.tpiu enable; itm port 0 on"
zyterm --itm tcp://localhost:3344
```

`-traceclk` is the clock of your chip. Other chips have another name in place of `stm32l4x`.

## RTT: printf through the chip's memory (SEGGER RTT)

No option is needed, because the debugger sends plain text. With OpenOCD:

```sh
openocd -f interface/stlink.cfg -f target/stm32l4x.cfg \
  -c 'init; rtt setup 0x20000000 0x10000 "SEGGER RTT"; rtt start; rtt server start 9090 0'
zyterm tcp://localhost:9090
```

The two numbers are the start and size of the chip's RAM. Start the firmware first; `rtt start` has to find
its buffer. What you type goes to the chip.

With a J-Link, while J-Link Commander, Ozone or a GDB server is connected: `zyterm tcp://localhost:19021`.

## SPI and I2C: use a Bus Pirate

A serial port can't speak SPI or I2C. A Bus Pirate can, and you control it by typing:

```sh
zyterm -b 115200 /dev/ttyUSB0                # version 3 and 4
zyterm --fullscreen /dev/ttyACM0             # version 5 and up, which draws its own status bar
```

Press Enter, then `?` for its help and `m` to choose the bus.

## Signals and timing: use a logic analyzer

To see voltages over time, use a logic analyzer with PulseView or `sigrok-cli`. These replace nothing in
zyterm; they answer another question. For the cheap 8-channel analyzers:

```sh
# a UART line as text
sigrok-cli -d fx2lafw -c samplerate=1m --time 5s -P uart:rx=D0:baudrate=115200 -B uart=rx
# SPI
sigrok-cli -d fx2lafw -c samplerate=8m --time 1s -P spi:clk=D0:mosi=D1:miso=D2:cs=D3 -A spi=mosi-data:miso-data
# CAN, on the RX pin of the transceiver
sigrok-cli -d fx2lafw -c samplerate=8m --time 1s -P can:can_rx=D0:nominal_bitrate=500000 -A can
```

For CAN without an analyzer, see [can.md](can.md). To record serial traffic for Wireshark, see
[wireshark.md](wireshark.md).
