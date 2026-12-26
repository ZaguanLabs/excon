# Only copied into the disposable initramfs by run.py.
grep -qw excon_test /proc/cmdline || exit 1
echo "Stock login on tty$1"
exec >/run/result/log$1 2>&1
if [ "$1" = 2 ]; then
    excon-display --check && exit 1
    touch /run/result/second
    read -r line && [ "$line" = ok ] && touch /run/result/typed
    sleep 400
    exit
fi
excon-display --check || exit 1
while [ ! -f /run/result/go ]; do sleep 0.02; done
mode=--run
runs="15 15 15 1 15 15 15 30 300"
if [ -d /sys/firmware/efi ]; then
    mode=--text
    runs="15 15 15 1 15 15 30 300"
fi
for duration in $runs; do
    excon-display "$mode" "$duration"
    status=$?
    echo "exit $status"
    if [ "$duration" = 30 ]; then
        touch /run/result/inactive_exit
        while [ ! -f /run/result/validate ]; do sleep 0.02; done
    fi
    # Allow for asynchronous logind cleanup after SIGKILL.
    sleep 0.2
    excon-display --check || exit 1
    stty -a | grep -Eq '(^|[[:space:]])echo([ ;]|$)' || exit 1
    echo "text mode" >>/run/result/restored
    if [ "$status" = 137 ]; then
        read -r line && [ "$line" = ok ] && touch /run/result/recovered
    fi
    if [ "$duration" = 300 ]; then break; fi
    read -r line </run/result/next
done
sleep 400
