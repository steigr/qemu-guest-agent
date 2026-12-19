#!/bin/ksh
# Run on AIX, as root: install the fileset with installp, check the installed agent, remove it,
# check that nothing of it is left, and install it again.
#
# It stays installed, as the IRIX package does: a guest dompteur runs is asked through its agent
# whether it is alive, how it is shut down, and for the sshd these steps come in through.
#
#   aix/ci/test-package.sh <bff>
bff=${1:?"usage: test-package.sh BFF"}
fileset=qemu_guest_agent.rte
bin=/usr/sbin/qemu-guest-agent
pidfile=/etc/qemu-guest-agent.pid
log=/tmp/qga-installp.log
fail() { echo "PACKAGE TEST FAILED: $*"; tail -20 $log 2>/dev/null; exit 1; }
install() {
    installp -acgXYd "$bff" $fileset > $log 2>&1 || fail "installp -a"
    lslpp -L $fileset | grep "^ *$fileset "
}
remove() { installp -u $fileset > $log 2>&1 || fail "installp -u"; }
# init starts the entry within a few seconds of `init q`; the agent writes its pid file.
running() {
    i=0
    while [ $i -lt 15 ]; do
        pid=$(cat $pidfile 2>/dev/null)
        [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null && return 0
        sleep 1
        i=$((i + 1))
    done
    return 1
}
cd / || exit 1
trap 'rm -f $log' EXIT

install
$bin --version || fail "the installed agent does not run"
$bin --self-test > $log 2>&1 || fail "the installed agent's self-test"
lsitab qemuga | grep "^qemuga:2:respawn:$bin " > /dev/null || fail "no inittab entry qemuga"
running || fail "init did not start the agent"
echo "running as $pid"

remove
sleep 2
lsitab qemuga > /dev/null 2>&1 && fail "removing it left the inittab entry"
kill -0 "$pid" 2>/dev/null && fail "removing it left the agent running"
[ -f $bin ] && fail "removing it left $bin"
lslpp -L $fileset > /dev/null 2>&1 && fail "removing it left the fileset"

install
running || fail "init did not start the agent the second time"
echo "PACKAGE TEST OK (kept installed)"
