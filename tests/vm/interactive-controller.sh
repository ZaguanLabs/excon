grep -qw excon_test /proc/cmdline && [ -d /run/result ] || exit 1
cd /run/result || exit 1
set -eu
failed() {
    echo "M3 FAIL"
    cat log* stage /run/sshd.log || true
    ps | grep -E 'excon|reader|bash|sleep 120' || true
    poweroff -f
}
trap failed EXIT
wait_for() {
    retries=0
    until "$@" 2>/dev/null; do
        retries=$((retries+1))
        [ "$retries" -le 400 ] || return 1
        sleep 0.02
    done
}
if [ -f /loopback.sh ]; then
    /bin/sh /loopback.sh
    echo "M3 guest loopback SSH ready"
fi
excon_master_pid() {
    found=""
    for p in $(pidof excon 2>/dev/null || true); do
        if [ -r "/proc/$p/comm" ] && [ "$(cat "/proc/$p/comm")" = "excon" ]; then
            found="$found $p"
        fi
    done
    set -- $found
    [ "$#" -eq 1 ] || return 1
    printf '%s' "$1"
}
wait_for test -f shell
pid=$(excon_master_pid)
fds_before=$(ls "/proc/$pid/fd" | wc -l)
# Verify strict unprivileged runtime posture on both excon and child bash.
grep -q '^Uid:[[:space:]]*1000[[:space:]]*1000[[:space:]]*1000[[:space:]]*1000$' "/proc/$pid/status"
grep -q '^NoNewPrivs:[[:space:]]*1$' "/proc/$pid/status"
grep -q '^CapEff:[[:space:]]*0000000000000000$' "/proc/$pid/status"
grep -q '^CapPrm:[[:space:]]*0000000000000000$' "/proc/$pid/status"
grep -q '^CapInh:[[:space:]]*0000000000000000$' "/proc/$pid/status"
grep -q '^CapAmb:[[:space:]]*0000000000000000$' "/proc/$pid/status"
bpid=$(pidof bash)
grep -q '^Uid:[[:space:]]*1000[[:space:]]*1000[[:space:]]*1000[[:space:]]*1000$' "/proc/$bpid/status"
grep -q '^CapEff:[[:space:]]*0000000000000000$' "/proc/$bpid/status"
echo "M3 PRIV_CHECK ok"
echo "M3 START $(cat size)"
wait_for grep -q navigate stage
sleep 0.1
echo "M3 NAV"
if [ -d /sys/firmware/efi ]; then
    wait_for grep -q marker010 /dev/vcs1
    echo "M3 HISTORY visible on EFI"
fi
wait_for grep -q shiftenter stage
echo "M3 ENTER"
wait_for grep -q pass stage
echo "M3 VT"
wait_for test -f typed
wait_for grep -q tty1 /sys/class/tty/tty0/active
sleep 0.3
fds_after=$(ls "/proc/$pid/fd" | wc -l)
[ "$fds_before" -eq "$fds_after" ]
smaps=$(awk '/^(Rss|Pss|Private_Clean|Private_Dirty):/ {printf "%s%s ", $1, $2}' "/proc/$pid/smaps_rollup" 2>/dev/null || true)
echo "M3 METRICS fds=$fds_after $smaps"
echo "M3 LESS"
wait_for test -f less
echo "M3 VIM"
wait_for test -f vim
echo "M3 JOB"
wait_for test -f job
echo "M3 TAB_PREP"
wait_for test -f tab1_ready
rm -f shell
echo "M3 TAB_OPEN"
wait_for test -f shell
echo "M3 TAB_RUN"
wait_for test -f tab2_out
[ "$(cat tab2_out)" = "excon:1:0:/tmp/tabcwd" ]
[ "$(excon_master_pid)" = "$pid" ]
echo "M3 TAB_SWITCH"
wait_for test -f tab1_back
echo "M3 TAB_CLOSE"
wait_for sh -c '[ "$(pidof bash | wc -w)" -eq 1 ]'
[ "$(excon_master_pid)" = "$pid" ]
echo "M3 TABS ok"
echo "M3 EXIT"
wait_for test -f restored
# Second launch: verify forced SIGKILL restores VT and reaps child bash + helper cleanly.
rm -f shell
touch relaunch
wait_for test -f shell
pid2=$(excon_master_pid)
kill -KILL "$pid2"
wait_for test -f killed_restored
# Confirm no orphan interactive bash or excon helper survives SIGKILL of excon.
wait_for sh -c '! pidof bash >/dev/null 2>&1 && ! pidof excon >/dev/null 2>&1'
echo "M3 KILL_RECOVERY ok"
wait_for test -f run_done
[ "$(cat run_out)" = "excon:1:--hello:world" ]
echo "M3 RUN_CMD ok"
cat log1
grep -q 'exit 0' log1
grep -q 'kill_exit 137' log1
grep -q 'run_exit 42' log1
grep -q 'run_missing 1' log1
echo "M3 PASS"
trap - EXIT
poweroff -f
