# bash completion for zyterm
# Install:  cp zyterm.bash /etc/bash_completion.d/zyterm
#       or: source contrib/completions/zyterm.bash from ~/.bashrc

_zyterm() {
    local cur prev words cword
    _init_completion || return

    local opts="
        --send --receive --protocol --pace
        -b --baud --data --parity --stop --flow --dtr --rts --rs485 --reconnect
        --no-reconnect --no-lock --list --no-config --extract --history --no-history --port-glob --match-vid-pid --map-out --map-in --threaded
        --autobaud
        -l --log --log-max-kb --log-format --tx-ts --mute-dbg --mute-inf --dump
        --replay --replay-speed --pcapng --rec --diff --script --script-check
        --frame --crc --itm --can
        --http --webroot --http-cors --http-token --metrics
        --detach --headless --attach --take --sessions --filter --profile
        --profile-save --watch --watch-beep --macro --on-match --on-connect
        --on-disconnect
        --fullscreen --theme -x --hex -e --echo --ts --no-color --no-sgr --osc52
        --no-osc52 -h --help -V --version
    "

    case "$prev" in
        --send|--receive|-l|--log|--replay|--pcapng|--rec|--diff|--script|\
            --script-check|--metrics)
            _filedir; return 0 ;;
        --protocol)
            COMPREPLY=( $(compgen -W "ymodem xmodem zmodem text" -- "$cur") ); return 0 ;;
        -b|--baud)
            COMPREPLY=( $(compgen -W "9600 19200 38400 57600 115200 230400 460800 921600 1500000 3000000" -- "$cur") ); return 0 ;;
        --data)
            COMPREPLY=( $(compgen -W "5 6 7 8" -- "$cur") ); return 0 ;;
        --parity)
            COMPREPLY=( $(compgen -W "n e o" -- "$cur") ); return 0 ;;
        --stop)
            COMPREPLY=( $(compgen -W "1 2" -- "$cur") ); return 0 ;;
        --flow)
            COMPREPLY=( $(compgen -W "n r x" -- "$cur") ); return 0 ;;
        --dtr|--rts)
            COMPREPLY=( $(compgen -W "on off" -- "$cur") ); return 0 ;;
        --port-glob)
            COMPREPLY=( $(compgen -W "/dev/ttyUSB* /dev/ttyACM* /dev/serial/by-id/*" -- "$cur") ); return 0 ;;
        --match-vid-pid)
            COMPREPLY=( $(compgen -W "0403:6001 0403:6014 067b:2303 10c4:ea60 1a86:7523 2341:0043" -- "$cur") ); return 0 ;;
        --map-out|--map-in)
            COMPREPLY=( $(compgen -W "none cr lf crlf cr-crlf lf-crlf" -- "$cur") ); return 0 ;;
        --log-max-kb|--dump|--replay-speed|--http|--http-token|--detach|\
            --attach|--filter|--profile|--profile-save|--watch|--macro|--on-match|\
            --on-connect|--on-disconnect)
            COMPREPLY=(); return 0 ;;
        --log-format)
            COMPREPLY=( $(compgen -W "text json raw candump" -- "$cur") ); return 0 ;;
        --frame)
            COMPREPLY=( $(compgen -W "raw cobs slip hdlc lenpfx" -- "$cur") ); return 0 ;;
        --crc)
            COMPREPLY=( $(compgen -W "none ccitt ibm crc32" -- "$cur") ); return 0 ;;
        --can)
            COMPREPLY=( $(compgen -W "125k 250k 500k 1M 500k,tx 500k,canable" -- "$cur") ); return 0 ;;
        --webroot)
            _filedir -d; return 0 ;;
        --theme)
            COMPREPLY=( $(compgen -W "dark light mono" -- "$cur") ); return 0 ;;
    esac

    if [[ "$cur" == -* ]]; then
        COMPREPLY=( $(compgen -W "$opts" -- "$cur") )
        return 0
    fi

    # Positional <device>: complete tty nodes and network URLs
    local devs
    devs=$(compgen -G '/dev/ttyUSB*' 2>/dev/null; compgen -G '/dev/ttyACM*' 2>/dev/null; compgen -G '/dev/serial/by-id/*' 2>/dev/null)
    COMPREPLY=( $(compgen -W "$devs tcp:// telnet://" -- "$cur") )
}
complete -F _zyterm zyterm
