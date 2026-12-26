# Single-use OpenSSH fixture. The guest has no NIC, shared files or host keys.
grep -qw excon_test /proc/cmdline && [ -d /run/result ] || exit 1
set -eu
ip link set lo up
ssh-keygen -q -t ed25519 -N '' -f /run/host
ssh-keygen -q -t ed25519 -N '' -f /run/guest
chown guest:guest /run/guest
echo "127.0.0.1 $(cat /run/host.pub)" >/run/known_hosts
/usr/sbin/sshd -f /etc/ssh/sshd_config -E /run/sshd.log
touch /run/result/ssh
