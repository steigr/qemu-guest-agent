#!/bin/sh
# Run in the IRIX guest: install the package with inst, check the installed agent, remove it, check
# that nothing of it is left, and install it again.
#
# It stays installed, as the drivers' packages do (virtio-drivers' irix/ci/test-package.sh): the build
# guests are run by dompteur, which asks their agent whether they are alive, how they are shut down,
# and for the sshd these steps come in through. A guest left without one does not come back from its
# next start.
#
#   irix/ci/test-package.sh <tardist>
tardist=$1
prod=qemu_guest_agent
bin=/usr/local/libexec/qemu-guest-agent
pidfile=/var/run/qemu-guest-agent.pid
log=/tmp/qga-inst.log
fail() { echo "PACKAGE TEST FAILED: $*"; exit 1; }
remove() { /usr/sbin/inst -a -R $prod > $log 2>&1; }
install() {
    /usr/sbin/inst -a -f $tardist -I $prod > $log 2>&1
    tail -3 $log
    grep 'Installations and removals were successful' $log > /dev/null || fail "inst: `grep -i error $log | head -3`"
}
running() {
    sleep 2
    pid=`cat $pidfile 2>/dev/null`
    [ -n "$pid" ] && kill -0 $pid 2>/dev/null
}
cd / || exit 1
trap 'rm -f $log' 0

install
/usr/sbin/versions -n $prod | cat

$bin --version || fail "the installed agent does not run"
$bin --self-test > $log 2>&1 || { tail -20 $log; fail "the installed agent's self-test"; }
/etc/chkconfig qemu-guest-agent || fail "not on in chkconfig"
for f in /etc/rc2.d/S99qemu-guest-agent /etc/rc0.d/K01qemu-guest-agent; do
    [ -x $f ] || fail "no $f"
done
running || fail "inst did not start the agent"

remove
grep 'Installations and removals were successful' $log > /dev/null || { tail -5 $log; fail "removing it"; }
sleep 1
kill -0 $pid 2>/dev/null && fail "removing it left the agent running"
for f in $bin /etc/init.d/qemu-guest-agent /etc/config/qemu-guest-agent /etc/rc2.d/S99qemu-guest-agent /etc/rc0.d/K01qemu-guest-agent; do
    [ -f $f ] || [ -h $f ] && fail "removing it left $f"
done

install
running || fail "inst did not start the agent the second time"
echo "PACKAGE TEST OK (kept installed)"
