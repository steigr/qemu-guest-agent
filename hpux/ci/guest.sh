#!/bin/sh
# Runner side: runs a command in the HP-UX guest over ssh, stdin and stdout passed through.
#
#   HPUX_GUEST_SSH=user@host[:port] hpux/ci/guest.sh '<command>'
#
# HP-UX 11i v3's sshd offers ssh-rsa alone, which a current OpenSSH has to be allowed to take.
set -eu
dest=${HPUX_GUEST_SSH:?HPUX_GUEST_SSH (user@host[:port] of the HP-UX guest) is not set}
port=22
case $dest in
*:*) port=${dest##*:}; dest=${dest%:*} ;;
esac
exec ssh -p "$port" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o BatchMode=yes \
    -o LogLevel=ERROR -o ConnectTimeout=20 -o PubkeyAcceptedAlgorithms=+ssh-rsa -o HostKeyAlgorithms=+ssh-rsa \
    "$dest" "$1"
