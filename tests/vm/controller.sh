# Run inside the disposable VM. Never run on a host.
grep -qw excon_test /proc/cmdline && [ -d /run/result ] || exit 1
cd /run/result || exit 1
set -eu
mount -t debugfs debugfs /sys/kernel/debug
state=/sys/kernel/debug/dri/0/state
failed() {
    echo "M2 FAIL at ${step:-setup}"
    cat log* || true
    poweroff -f
}
trap failed EXIT
wait_for() {
    retries=0
    until "$@"; do
        retries=$((retries+1))
        [ "$retries" -le 400 ] || return 1
        sleep 0.01
    done
}
active() { grep -q "allocated by = excon-display" "$state"; }
text() { grep -Fq 'allocated by = [fbcon]' "$state"; }
offset=0
if [ -d /sys/firmware/efi ]; then
    grep -q 'EFI VGA' /proc/fb
    [ ! -e /dev/dri/card0 ]
    echo "M2 EFI framebuffer $(cat /sys/class/graphics/fb0/virtual_size)"
    active() { grep -q tty1 /sys/class/tty/tty0/active && grep -q Excon /dev/vcs1; }
    text() { true; }
    offset=1
fi
restored() { [ -f restored ] && [ "$(wc -l <restored)" -eq "$1" ] && text; }
start() { echo go >next; wait_for active; sleep 0.08; }
fds() { ls "/proc/$pid/fd" | wc -l; }
paused() {
    links=$(ls -l "/proc/$pid/fd" 2>/dev/null) || return 1
    ! echo "$links" | grep -Eq '/dev/(dri|input)/'
}
wait_for test -f second
wait_for test -f log1
wait_for grep -q 'Local VT checks passed' log1
# Root must be refused even with stdin on the active console.
if excon-display --check </dev/tty1; then exit 1; fi
mkfifo next
step=keys
touch go
wait_for active
sleep 0.15
echo "M2 KEYS"
wait_for test -f typed
wait_for active
sleep 0.15
echo "M2 ESCAPE"
wait_for restored 1
grep -q 'Completed 2 display cycle' log1
step=kill
start
kill -KILL "$(pidof excon-display)"
wait_for restored 2
grep -q 'exit 137' log1
echo "M2 KILLED"
wait_for test -f recovered
step=term
start
kill -TERM "$(pidof excon-display)"
wait_for restored 3
step=timeout
start
wait_for restored 4
echo "M2 TERM and timeout restored"
if [ "$offset" = 0 ]; then
    step=topology
    start
    udevadm trigger --action=change /sys/class/drm/card0
    wait_for restored 5
    grep -q 'topology changed' log1
    grep -q 'exit 1$' log1
    echo "M2 topology change restored"
fi
step=keyboard
start
# This module and its replacement exist only in the diskless test image.
test -f /atkbd.ko
rmmod atkbd
wait_for restored $((6-offset))
# Retry with no keyboard. Seat control must unwind before scanout.
echo go >next
wait_for restored $((7-offset))
grep -q 'keyboard with Escape' log1
[ "$(grep -c 'exit 1$' log1)" -eq $((3-offset)) ]
insmod /atkbd.ko
wait_for test -e /dev/input/event1
udevadm settle
echo "M2 keyboard loss and failed start restored"
step=inactive
start
pid=$(pidof excon-display)
chvt 2
wait_for text
wait_for paused
kill -TERM "$pid"
wait_for test -f inactive_exit
text
chvt 1
touch validate
wait_for restored $((8-offset))
echo "M2 inactive exit restored"
step=switch
start
pid=$(pidof excon-display)
count=$(fds)
# Stock text output runs continuously on the second console.
(while true; do echo 'excon VT test 0123456789'; sleep 0.01; done) >/dev/tty2 &
writer=$!
i=0
while [ "$i" -lt "$1" ]; do
    chvt 2
    wait_for text
    wait_for paused
    chvt 1
    wait_for active
    sleep 0.03
    [ "$(fds)" -eq "$count" ]
    i=$((i+1))
    if [ $((i%100)) = 0 ]; then echo "M2 switches $i"; fi
done
kill "$writer"
kill -TERM "$pid"
wait_for restored $((9-offset))
grep -q "Completed $((i+1)) display cycle" log1
[ "$(grep -c 'exit 0' log1)" -eq 5 ]
cat log1
echo "M2 PASS $i round trips, $count client FDs"
trap - EXIT
poweroff -f
