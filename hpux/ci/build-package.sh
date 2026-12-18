#!/usr/bin/sh
# Run in the HP-UX guest: build and self-test the agent in hpux/, then make its SD-UX depot
# (swpackage exists only there).
#
#   hpux/ci/build-package.sh <artifact-dir> [<binary>]
#
# With <binary>, that one is packaged and nothing is built (make depot). CC and CFLAGS in the
# environment go to make: CC=gcc CFLAGS="-O2 -D_FILE_OFFSET_BITS=64" for gcc instead of HP C. Writes
# <artifact-dir>/qemu-guest-agent-<version>.depot, a tape-format depot of one product,
# qemu-guest-agent, with QGA_VERSION of core/dispatch.h as its revision. Install it with
#   swinstall -s /path/qemu-guest-agent-<version>.depot qemu-guest-agent
art=$1
bin=$2
[ -n "$art" ] || { echo "usage: $0 <artifact-dir> [<binary>]"; exit 2; }
mkdir -p $art || exit 1
art=`cd $art && pwd`
cd "`dirname "$0"`/.." || exit 1
prod=qemu-guest-agent
ver=`sed -n 's/.*QGA_VERSION "\(.*\)".*/\1/p' core/dispatch.h`
tmp=/var/tmp/hpux-package-$$
trap 'cd /; rm -rf $tmp' 0

if [ -z "$bin" ]; then
    set -- ${CC:+"CC=$CC"} ${CFLAGS:+"CFLAGS=$CFLAGS"}
    make "$@" clean || exit 1
    make "$@" || exit 1
    make "$@" test || exit 1
    bin=/var/tmp/qemu-guest-agent.obj/qemu-guest-agent
fi

# The files --install writes. The rc.config.d file is the system's to change, so the depot carries it
# in /usr/newconfig, and configure copies it into place only where there is none (HP-UX's way).
root=$tmp/root
mkdir -p $root/opt/$prod/bin $root/sbin/init.d $root/sbin/rc3.d $root/sbin/rc2.d \
    $root/usr/newconfig/etc/rc.config.d $tmp/scripts || exit 1
cp $bin $root/opt/$prod/bin/$prod || exit 1
$bin --print-rc-script > $root/sbin/init.d/$prod || exit 1
$bin --print-rc-config > $root/usr/newconfig/etc/rc.config.d/$prod || exit 1
ln -s /sbin/init.d/$prod $root/sbin/rc3.d/S990$prod || exit 1
ln -s /sbin/init.d/$prod $root/sbin/rc2.d/K010$prod || exit 1

# configure runs on the system the depot is installed on, once its files are there; it starts the
# agent (again, after an update). preremove stops it before its files go.
cat > $tmp/scripts/configure <<'SCRIPT'
#!/sbin/sh
# qemu-guest-agent: put the rc.config.d file in place if there is none, and (re)start the agent.
UTILS=/usr/lbin/sw/control_utils
[ -f $UTILS ] && . $UTILS
cfg=/etc/rc.config.d/qemu-guest-agent
[ -f $cfg ] || cp /usr/newconfig$cfg $cfg || exit 1
chmod 444 $cfg
/sbin/init.d/qemu-guest-agent stop > /dev/null 2>&1
/sbin/init.d/qemu-guest-agent start
case $? in 0|2) exit 0 ;; *) exit 1 ;; esac
SCRIPT
cat > $tmp/scripts/preremove <<'SCRIPT'
#!/sbin/sh
# qemu-guest-agent: stop the agent before its files go. The rc.config.d file stays, as HP-UX's do.
/sbin/init.d/qemu-guest-agent stop > /dev/null 2>&1
exit 0
SCRIPT
chmod 555 $tmp/scripts/configure $tmp/scripts/preremove

cat > $tmp/$prod.psf <<PSF
depot
    layout_version 1.0
vendor
    tag QGA
    title "QEMU guest agent, virtualization/qemu-guest-agent"
end
product
    tag $prod
    title "QEMU guest agent $ver for HP-UX 11i v3"
    description "The QEMU guest agent protocol on the Diva card's second serial port, /dev/tty0p1."
    revision $ver
    architecture HP-UX_B.11.31_32/64
    machine_type 9000/8*
    os_name HP-UX
    os_release ?.11.31
    os_version *
    directory /
    is_locatable false
    vendor_tag QGA
    fileset
        tag agent
        title "qemu-guest-agent, started at run level 3"
        revision $ver
        architecture HP-UX_B.11.31_32/64
        machine_type 9000/8*
        os_name HP-UX
        os_release ?.11.31
        os_version *
        configure $tmp/scripts/configure
        preremove $tmp/scripts/preremove
        file -m 0555 -o bin -g bin $root/opt/$prod/bin/$prod /opt/$prod/bin/$prod
        file -m 0555 -o bin -g bin $root/sbin/init.d/$prod /sbin/init.d/$prod
        file -m 0444 -o bin -g bin $root/usr/newconfig/etc/rc.config.d/$prod /usr/newconfig/etc/rc.config.d/$prod
        file $root/sbin/rc3.d/S990$prod /sbin/rc3.d/S990$prod
        file $root/sbin/rc2.d/K010$prod /sbin/rc2.d/K010$prod
    end
end
PSF

out=$art/$prod-$ver.depot
rm -f $out
/usr/sbin/swpackage -s $tmp/$prod.psf -x target_type=tape -x media_type=tape \
    -x follow_symlinks=false @ $out > $tmp/swpackage.log 2>&1 || { cat $tmp/swpackage.log; exit 1; }
grep -i "error\|warning" $tmp/swpackage.log
ls -l $out
