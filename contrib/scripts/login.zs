# Log in to a Linux board that may still be booting.
# Change the name and password below.
#
#   zyterm --script login.zs /dev/ttyUSB0

set user "root"
set password ""

send "\r"
expect {
    /login: /           goto name
    /[#$] /             goto ready
    timeout 90s         fail "no login prompt"
}

label name
timeout 10s
send "$user\r"
expect {
    /[Pp]assword: /     send "$password\r"
    /[#$] /             goto ready
}
expect {
    /[#$] /             goto ready
    /incorrect/         fail "wrong name or password"
}

label ready
log "logged in as $user"
