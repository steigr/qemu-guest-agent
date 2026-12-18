#!/usr/bin/sh
# Run in the HP-UX guest: install the depot with swinstall, check the installed agent, remove it with
# swremove, check that nothing of it is left, and install it again.
#
# It stays installed, as IRIX's does (irix/ci/test-package.sh): a guest that dompteur runs is asked by
# its agent whether it is alive and how it is shut down.
#
#   hpux/ci/test-package.sh <depot>
depot=$1
prod=qemu-guest-agent
bin=/opt/$prod/bin/$prod
pidfile=/var/run/$prod.pid
log=/var/tmp/qga-sd.log
fail() { echo "PACKAGE TEST FAILED: $*"; exit 1; }
install() {
    /usr/sbin/swinstall -s $depot -x mount_all_filesystems=false -x reinstall=true $prod > $log 2>&1 ||
        { tail -20 $log; fail "swinstall"; }
}
running() {
    sleep 2
    pid=`cat $pidfile 2>/dev/null`
    [ -n "$pid" ] && kill -0 $pid 2>/dev/null
}
[ -f "$depot" ] || fail "no depot $depot"
case $depot in /*) ;; *) depot=`pwd`/$depot ;; esac
cd / || exit 1
trap 'rm -f $log' 0

install
/usr/sbin/swlist -l fileset $prod | grep $prod
/usr/sbin/swverify $prod > $log 2>&1 || { tail -20 $log; fail "swverify"; }

$bin --version || fail "the installed agent does not run"
$bin --self-test > $log 2>&1 || { tail -20 $log; fail "the installed agent's self-test"; }
grep '^QEMU_GUEST_AGENT=1' /etc/rc.config.d/$prod > /dev/null || fail "not on in /etc/rc.config.d/$prod"
for f in /sbin/rc3.d/S990$prod /sbin/rc2.d/K010$prod; do
    [ -x $f ] || fail "no $f"
done
running || fail "swinstall did not start the agent"

/usr/sbin/swremove -x mount_all_filesystems=false $prod > $log 2>&1 || { tail -20 $log; fail "swremove"; }
sleep 1
kill -0 $pid 2>/dev/null && fail "removing it left the agent running"
for f in $bin /sbin/init.d/$prod /sbin/rc3.d/S990$prod /sbin/rc2.d/K010$prod; do
    [ -f $f ] || [ -h $f ] && fail "removing it left $f"
done

install
running || fail "swinstall did not start the agent the second time"
echo "PACKAGE TEST OK (kept installed)"
