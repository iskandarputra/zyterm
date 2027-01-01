# fish completion for zyterm
# Install:  cp zyterm.fish ~/.config/fish/completions/zyterm.fish

complete -c zyterm -f

# File transfer
complete -c zyterm -l send -d 'send a file, then exit' -r -F
complete -c zyterm -l receive -d 'receive into a directory, then exit' -r -F
complete -c zyterm -l protocol -d 'transfer protocol' -x -a 'ymodem xmodem zmodem text'
complete -c zyterm -l pace -d 'pause after each line, and character' -x

# Connection
complete -c zyterm -s b -l baud -d 'baud rate' -x -a '9600 19200 38400 57600 115200 230400 460800 921600 1500000 3000000'
complete -c zyterm -l data -d 'data bits' -x -a '5 6 7 8'
complete -c zyterm -l parity -d 'parity' -x -a 'n e o'
complete -c zyterm -l stop -d 'stop bits' -x -a '1 2'
complete -c zyterm -l flow -d 'flow control' -x -a 'n r x'
complete -c zyterm -l dtr -d 'set DTR after opening the port' -x -a 'on off'
complete -c zyterm -l rts -d 'set RTS after opening the port' -x -a 'on off'
complete -c zyterm -l rs485 -d 'RS-485 mode'
complete -c zyterm -l reconnect -d 'reopen on hang-up (default)'
complete -c zyterm -l no-reconnect -d 'exit on hang-up'
complete -c zyterm -l history -d 'keep what you send, per adapter'
complete -c zyterm -l no-history -d 'do not keep it'
complete -c zyterm -l extract -d 'values from matching lines into a CSV file' -x
complete -c zyterm -l no-config -d 'ignore config.conf and saved settings'
complete -c zyterm -l list -d 'print the serial ports and exit'
complete -c zyterm -l no-lock -d 'open a port another program has locked'
complete -c zyterm -l port-glob -d 'find the device by pattern on each reconnect' -x -a '/dev/ttyUSB* /dev/ttyACM* /dev/serial/by-id/*'
complete -c zyterm -l match-vid-pid -d 'find the device by USB id' -x -a '0403:6001 0403:6014 067b:2303 10c4:ea60 1a86:7523 2341:0043'
complete -c zyterm -l map-out -d 'rewrite outgoing line endings' -x -a 'none cr lf crlf cr-crlf lf-crlf'
complete -c zyterm -l map-in -d 'rewrite incoming line endings' -x -a 'none cr lf crlf cr-crlf lf-crlf'
complete -c zyterm -l threaded -d 'read the port on its own thread'
complete -c zyterm -l autobaud -d 'find the baud rate'

# Logging
complete -c zyterm -s l -l log -d 'append to a log file' -r -F
complete -c zyterm -l log-max-kb -d 'start a new log at N KB' -x
complete -c zyterm -l log-format -d 'log format' -x -a 'text json raw candump'
complete -c zyterm -l tx-ts -d 'log sent lines too'
complete -c zyterm -l mute-dbg -d 'hide <dbg> lines'
complete -c zyterm -l mute-inf -d 'hide <inf> lines'
complete -c zyterm -l dump -d 'capture to stdout for N seconds' -x
complete -c zyterm -l replay -d 'replay a capture' -r -F
complete -c zyterm -l replay-speed -d 'replay speed' -x
complete -c zyterm -l pcapng -d 'record for Wireshark' -r -F
complete -c zyterm -l rec -d 'record an asciinema cast' -r -F
complete -c zyterm -l diff -d 'compare two captures' -r -F
complete -c zyterm -l script -d 'run a script' -r -F
complete -c zyterm -l script-check -d 'check a script and exit' -r -F

# Protocol
complete -c zyterm -l frame -d 'frame decoder' -x -a 'raw cobs slip hdlc lenpfx'
complete -c zyterm -l crc -d 'frame checksum' -x -a 'none ccitt ibm crc32'
complete -c zyterm -l itm -d 'text from a Cortex-M SWO pin'
complete -c zyterm -l can -d 'CAN bus through an slcan adapter' -x -a '125k 250k 500k 1M 500k,tx 500k,canable'

# Network
complete -c zyterm -l http -d 'start the web view on a port' -x
complete -c zyterm -l webroot -d 'serve files from a directory' -r -F
complete -c zyterm -l http-cors -d 'allow cross-origin reads'
complete -c zyterm -l http-token -d 'require a token to send' -x
complete -c zyterm -l metrics -d 'Prometheus socket path' -r -F

# Sessions and automation
complete -c zyterm -l detach -d 'run the session in the background' -x
complete -c zyterm -l headless -d 'with --detach: do not open it'
complete -c zyterm -l attach -d 'open a running session' -x
complete -c zyterm -l take -d 'with --attach: take it from another window'
complete -c zyterm -l sessions -d 'list running sessions'
complete -c zyterm -l filter -d 'pipe output through a command' -x
complete -c zyterm -l profile -d 'load a profile' -x
complete -c zyterm -l profile-save -d 'save the options as a profile' -x
complete -c zyterm -l watch -d 'highlight lines with this text' -x
complete -c zyterm -l watch-beep -d 'beep on a watch match'
complete -c zyterm -l macro -d 'bind F1..F12, e.g. F1=text' -x
complete -c zyterm -l on-match -d 'run a command when a line matches' -x
complete -c zyterm -l on-connect -d 'run a command on connect' -x
complete -c zyterm -l on-disconnect -d 'run a command on disconnect' -x

# Display
complete -c zyterm -l fullscreen -d 'let the device draw the whole screen'
complete -c zyterm -l theme -d 'interface colours' -x -a 'dark light mono'
complete -c zyterm -s x -l hex -d 'hex view'
complete -c zyterm -s e -l echo -d 'local echo'
complete -c zyterm -l ts -d 'show timestamps'
complete -c zyterm -l no-color -d 'no log-level colours'
complete -c zyterm -l no-sgr -d 'block device colours too'
complete -c zyterm -l osc52 -d 'copy through the terminal (default)'
complete -c zyterm -l no-osc52 -d 'do not copy through the terminal'
complete -c zyterm -s h -l help -d 'show help'
complete -c zyterm -s V -l version -d 'print the version'

# Positional <device>: tty nodes and URL schemes
complete -c zyterm -a 'tcp:// telnet://' -d 'network URL'
complete -c zyterm -a '(__fish_complete_path /dev/tty)' -d 'serial device'
