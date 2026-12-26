grep -qw excon_test /proc/cmdline || exit 1
echo "Stock login tty$1"
exec >/run/result/log$1 2>&1
if [ "$1" = 2 ]; then
    touch /run/result/second
    read -r line && [ "$line" = ok ] && touch /run/result/typed
    sleep 400
    exit
fi
export HOME=/home/guest
cd "$HOME" || exit 1
while [ ! -f /run/result/second ]; do sleep 0.02; done
excon --check || exit 1
excon
echo "exit $?"
excon --check || exit 1
stty -a | grep -Eq '(^|[[:space:]])echo([ ;]|$)' || exit 1
touch /run/result/restored
while [ ! -f /run/result/relaunch ]; do sleep 0.02; done
excon
echo "kill_exit $?"
sleep 0.2
excon --check || exit 1
stty -a | grep -Eq '(^|[[:space:]])echo([ ;]|$)' || exit 1
touch /run/result/killed_restored
sleep 400
