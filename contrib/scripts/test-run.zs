# Run a test on the board and report the result, for CI.
#
#   zyterm --dump 300 --script test-run.zs -l test.log /dev/ttyUSB0
#   echo $?        0 passed, 1 failed or no answer, 2 the board crashed

timeout 60s
send "run_tests\r"

expect {
    /([0-9]+) passed, ([0-9]+) failed/    goto result
    /Kernel panic|Guru Meditation|HardFault/    goto crash
    timeout                               fail "the tests did not finish"
}

label crash
log "the board crashed: $0"
exit 2

label result
log "$1 passed, $2 failed"
if $2 > 0 exit 1
exit 0
