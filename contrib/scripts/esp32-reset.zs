# Restart an ESP32 and wait for its boot message. For boards with the usual
# two-transistor circuit: RTS holds the chip in reset, DTR selects the boot mode.
#
#   zyterm --script esp32-reset.zs /dev/ttyUSB0

dtr off                 # start the program, not the bootloader
rts on                  # reset
sleep 100ms
rts off                 # run

expect {
    /boot:0x[0-9a-f]+ \(([A-Z_]+)/   log "boot mode $1"
    timeout 3s                       fail "no boot message: is this an ESP32?"
}
