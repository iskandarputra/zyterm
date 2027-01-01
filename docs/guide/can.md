# CAN bus

zyterm reads a CAN bus through a USB adapter that speaks **slcan**, such as the CANable, CANtact or
LAWICEL CANUSB. **This has been checked against simulated adapters only.** If yours behaves differently,
please open an issue with a `--log-format raw` log.

```sh
zyterm --can 500k /dev/ttyACM0
```

```
123       [2]  00 3C
18DAF110  [8]  02 10 03 CC CC CC CC CC
```

Ask for the bit rate of your bus; a wrong one shows nothing. zyterm **only listens**: it sends nothing and
does not acknowledge frames. If it is the only other device on the bus, the sender gets no acknowledgement
and repeats its frame; use `tx` then.

| Adapter | Use |
|---|---|
| LAWICEL and compatible | `--can 500k` |
| CANable, with its usual slcan firmware | `--can 500k,canable` |
| CANable 2, CAN FD | `--can 500k,fd=2M` or `fd=5M` |

The status bar shows `CAN 500k listen`. A `?` means the adapter never confirmed the bit rate. CANable
firmware confirms nothing, so there the `?` is normal.

`Ctrl+A i` lists every ID with its latest data, the time between frames and a count.

## Sending

```sh
zyterm --can 500k,tx /dev/ttyACM0
```

Type a frame and press Enter: `123#DEADBEEF`, `18DAF110#0210`, `123#R` for a remote request, or
`123##1AABB` for CAN FD at the higher speed. Scripts, hooks and macros send the same way, with `\r` at the
end. This asks a car for its engine speed:

```
send "7DF#02010C\r"
expect /7E8 +\[8\]  04 41 0C (\w\w) (\w\w)/
log "raw value $1 $2"
```

## Logs for other tools

```sh
zyterm --can 500k --log-format candump -l bus.log /dev/ttyACM0
```

`canplayer`, SavvyCAN, python-can and `cantools` read this file:
`cantools decode my.dbc < bus.log`. Times are when a frame reached your computer; USB adds some
milliseconds.

## Not supported

Linux network interfaces such as `can0`, and adapters without slcan (PEAK, Kvaser, `gs_usb` firmware).
Use `candump` from can-utils for those.
