# Stop U-Boot before it starts the system, and read its settings.
# Start this, then switch the board on.
#
#   zyterm --script uboot.zs /dev/ttyUSB0

timeout 2m
expect /Hit any key|autoboot/
send " "
expect "=> " timeout 5s

send "printenv bootcmd\r"
expect /^bootcmd=(.*)\n/ timeout 5s
log "bootcmd is $1"
expect "=> " timeout 5s
