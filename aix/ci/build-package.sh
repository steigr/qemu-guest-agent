#!/bin/ksh
# Run on AIX: build and self-test the agent in aix/, then make its installp fileset with mkinstallp
# (bos.adt.insttools).
#
#   aix/ci/build-package.sh <artifact-dir>
#
# Writes <artifact-dir>/qemu_guest_agent-<version>.bff, with QGA_VERSION of core/dispatch.h as
# <version>; installp's level of it is that version with a fourth part, 0: 0.1.0 is 0.1.0.0.
#
# The fileset, qemu_guest_agent.rte, has one file, /usr/sbin/qemu-guest-agent. Its configuration
# script runs `qemu-guest-agent --install`, which puts the agent into /etc/inittab and starts it;
# its unconfiguration script runs --uninstall, which takes it out and stops it. So the fileset and
# a hand-made --install leave the same system.
#
# CC and CFLAGS are passed to make: gcc from the AIX Toolbox by default (Makefile).
set -e
art=${1:?usage: build-package.sh <artifact-dir>}
mkdir -p "$art"
art=$(cd "$art" && pwd)
cd "$(dirname "$0")/.."
pkg=qemu_guest_agent
fileset=$pkg.rte
ver=$(sed -n 's/.*QGA_VERSION "\(.*\)".*/\1/p' core/dispatch.h)
[ -n "$ver" ] || { echo "no QGA_VERSION in core/dispatch.h"; exit 1; }
vrmf=$ver.0
tmp=/var/tmp/aix-package-$$
trap 'cd /; rm -rf $tmp' EXIT

command -v mkinstallp >/dev/null || { echo "no mkinstallp: installp -agXd <media> bos.adt.insttools"; exit 1; }

make clean
make ${CC:+CC="$CC"} ${CFLAGS:+CFLAGS="$CFLAGS"} ${LDFLAGS:+LDFLAGS="$LDFLAGS"}
make test

mkdir -p $tmp/root/usr/sbin $tmp/scripts
cp qemu-guest-agent $tmp/root/usr/sbin/qemu-guest-agent
chmod 755 $tmp/root/usr/sbin/qemu-guest-agent
chown root:system $tmp/root/usr/sbin/qemu-guest-agent

# installp's configuration scripts: after the files are in place, and before they go. Only on the
# running system (INUROOT is set for an alternate root, as nim and alt_disk_install use).
cat > $tmp/scripts/config <<'SH'
#!/bin/ksh
[ -z "$INUROOT" ] || [ "$INUROOT" = / ] || exit 0
/usr/sbin/qemu-guest-agent --install
SH
cat > $tmp/scripts/unconfig <<'SH'
#!/bin/ksh
[ -z "$INUROOT" ] || [ "$INUROOT" = / ] || exit 0
/usr/sbin/qemu-guest-agent --uninstall
exit 0
SH
chmod 755 $tmp/scripts/config $tmp/scripts/unconfig

cat > $tmp/template <<TEMPLATE
Package Name: $pkg
Package VRMF: $vrmf
Update: N
Fileset
  Fileset Name: $fileset
  Fileset VRMF: $vrmf
  Fileset Description: QEMU guest agent $ver, on /dev/vty1
  USRLIBLPPFiles
  Configuration Script: $tmp/scripts/config
  Unconfiguration Script: $tmp/scripts/unconfig
  EOUSRLIBLPPFiles
  Bosboot required: N
  License agreement acceptance required: N
  Include license files in this package: N
  Requisites:
  USRFiles
    /usr/sbin/qemu-guest-agent
  EOUSRFiles
  ROOT Part: N
  ROOTFiles
  EOROOTFiles
  Relocatable: N
EOFileset
TEMPLATE

mkinstallp -d $tmp/root -T $tmp/template
cp "$tmp/root/tmp/$pkg.$vrmf.bff" "$art/$pkg-$ver.bff"
ls -l "$art/$pkg-$ver.bff"
installp -ld "$art/$pkg-$ver.bff"
