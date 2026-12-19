#!/bin/sh
# The host build of an agent, run as a program: the agent's own tests/stdio.sh (framing over
# stdin/stdout, the stat applet), then its options, the stat applet's formats, and the serve
# loop's framing: blank lines, a resync, a line too long, a child serviced between requests.
#
#   tests/agent/cli.sh irix|macos BINARY
set -eu

agent_dir=$1
bin=$2
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/qga-cli.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fails=0

fail() {
    echo "FAIL $*"
    fails=$((fails + 1))
}

# expect NAME WANT GOT
expect() {
    if [ "$2" != "$3" ]; then
        fail "$1"
        printf '  want: %s\n  got:  %s\n' "$2" "$3"
    fi
}

sh "$root/$agent_dir/tests/stdio.sh" "$bin"

# Options.
version=$(sed -n 's/^#define QGA_VERSION "\(.*\)"$/\1/p' "$root/$agent_dir/core/dispatch.h")
expect "--version" "$version" "$("$bin" --version)"
"$bin" --help > "$tmp/help" || fail "--help exits 0"
grep -q '^usage: qemu-guest-agent' "$tmp/help" || fail "--help prints the usage"
rc=0; "$bin" --bogus > /dev/null || rc=$?
expect "an unknown option exits 2" 2 "$rc"
# The binary found by PATH, and by a relative path.
expect "found on PATH" "$version" "$(PATH="$(dirname "$bin"):$PATH" "$(basename "$bin")" --version)"
expect "run by a relative path" "$version" "$(cd "$(dirname "$bin")" && "./$(basename "$bin")" --version)"
if [ "$agent_dir" = macos ]; then
    rc=0; "$bin" --tty off --vsock off > /dev/null || rc=$?
    expect "no channel at all exits 2" 2 "$rc"
    rc=0; "$bin" --vsock 0 > /dev/null || rc=$?
    expect "a bad vsock port exits 2" 2 "$rc"
fi

# The stat applet's formats.
f="$tmp/file"
printf 'twelve bytes' > "$f"
chmod 640 "$f"
# shellcheck disable=SC2046 # split on purpose
set -- $(ls -i "$f")
ino=$1
uid=$(id -u)
gid=$(id -g)
expect "stat -c" "640 $uid $gid $f $ino %" "$("$bin" --applet stat -L -c '%a %u %g %n %i %%' "$f")"
expect "stat -f" "12 100640 $f %q" "$("$bin" --applet stat -f '%z %p %N %q' "$f")"
expect "stat -c, BSD letters verbatim" "%z %p %m %c" "$("$bin" --applet stat -c '%z %p %m %c' "$f")"
expect "stat -f, GNU letters verbatim" "%s %f %X %Y %Z" "$("$bin" --applet stat -f '%s %f %X %Y %Z' "$f")"
expect "stat, a trailing %" "12%" "$("$bin" --applet stat -c '%s%' "$f")"
got=$("$bin" --applet stat "$f")
case $got in
    "$f: 12 bytes, mode 100640, mtime "[0-9]*) ;;
    *) fail "stat's default format: $got" ;;
esac
# shellcheck disable=SC2046 # split on purpose
set -- $("$bin" --applet stat -c '%X %Y %Z' "$f") $("$bin" --applet stat -f '%a %m %c' "$f")
if [ "$1" != "$4" ] || [ "$2" != "$5" ] || [ "$3" != "$6" ]; then fail "stat's times: $*"; fi
rc=0; "$bin" --applet stat -f '%z' "$f" "$tmp/missing" > "$tmp/out" 2> "$tmp/err" || rc=$?
expect "stat of a file and a missing one" "1 12" "$rc $(cat "$tmp/out")"
grep -q "stat: $tmp/missing: stat: " "$tmp/err" || fail "stat says which file is missing"
rc=0; "$bin" --applet stat -L 2> "$tmp/err" || rc=$?
expect "stat without a file exits 1" 1 "$rc"
grep -q '^usage: stat' "$tmp/err" || fail "stat without a file prints its usage"

# Framing: blank and whitespace-only lines are not requests; a resync drops a partial line; a
# line past 256 KiB is dropped whole, up to its newline, and the next one is answered.
{
    printf '\n  \t\r\n{"execute":"guest-ping","id":1}\r\n'
    printf '{"execute":"guest-pi\377{"execute":"guest-ping","id":2}\n'
    head -c 300000 /dev/zero | tr '\0' 'x'
    printf '\n{"execute":"guest-ping","id":3}\n'
} | "$bin" --tty - --verbose --log "$tmp/log" > "$tmp/got"
printf '{"return":{},"id":1}\n{"return":{},"id":2}\n{"return":{},"id":3}\n' > "$tmp/want"
cmp -s "$tmp/got" "$tmp/want" || { fail "framing"; cat "$tmp/got"; }
grep -q 'request line too long, discarding' "$tmp/log" || fail "a long line is logged"
grep -q '<- {"execute":"guest-ping","id":1}' "$tmp/log" || fail "--verbose logs requests"
grep -q '> {"return":{},"id":1}' "$tmp/log" || fail "--verbose logs replies"

# A child runs between requests: the serve loop reaps it while it waits for the host.
mkfifo "$tmp/in"
"$bin" --tty - < "$tmp/in" > "$tmp/got" &
agent=$!
exec 3> "$tmp/in"
printf '{"execute":"guest-exec","arguments":{"path":"/bin/sh","arg":["-c","echo hi; exit 7"],"capture-output":true}}\n' >&3
i=0
while [ $i -lt 50 ] && ! grep -q '"pid"' "$tmp/got"; do sleep 0.1; i=$((i + 1)); done
pid=$(sed -n 's/.*"pid":\([0-9]*\).*/\1/p' "$tmp/got")
sleep 1
printf '{"execute":"guest-exec-status","arguments":{"pid":%s}}\n' "$pid" >&3
exec 3>&-
wait $agent
tail -n 1 "$tmp/got" > "$tmp/status"
if ! grep -q '"exited":true' "$tmp/status" || ! grep -q '"exitcode":7' "$tmp/status" ||
    ! grep -q '"out-data":"aGkK"' "$tmp/status"; then
    fail "guest-exec over stdio"
    cat "$tmp/got"
fi

# The same from a launcher that ignores SIGCHLD, which exec hands on: main() takes it back, so
# the command's status is there to be told. perl, because a shell will not ignore it for others.
mkfifo "$tmp/in2"
perl -e '$SIG{CHLD} = "IGNORE"; exec @ARGV or die "$!\n"' "$bin" --tty - < "$tmp/in2" > "$tmp/got" &
agent=$!
exec 3> "$tmp/in2"
printf '{"execute":"guest-exec","arguments":{"path":"/bin/sh","arg":["-c","exit 7"]}}\n' >&3
i=0
while [ $i -lt 50 ] && ! grep -q '"pid"' "$tmp/got"; do sleep 0.1; i=$((i + 1)); done
pid=$(sed -n 's/.*"pid":\([0-9]*\).*/\1/p' "$tmp/got")
sleep 1
printf '{"execute":"guest-exec-status","arguments":{"pid":%s}}\n' "$pid" >&3
exec 3>&-
wait $agent
tail -n 1 "$tmp/got" | grep -q '"exited":true.*"exitcode":7' ||
    { fail "guest-exec started with SIGCHLD ignored"; cat "$tmp/got"; }

# A log that filled up says how much it dropped once it drains.
{
    mkfifo "$tmp/slow"
    exec 4<> "$tmp/slow"
    { i=0; while [ $i -lt 2000 ]; do echo '{"execute":"guest-ping"}'; i=$((i + 1)); done; } > "$tmp/pings"
    mkfifo "$tmp/in3"
    "$bin" --tty - --verbose --log "$tmp/slow" < "$tmp/in3" > "$tmp/got" &
    agent=$!
    exec 3> "$tmp/in3"
    cat "$tmp/pings" >&3
    i=0
    while [ $i -lt 100 ] && [ "$(grep -c return "$tmp/got")" -lt 2000 ]; do sleep 0.1; i=$((i + 1)); done
    # Without this shell's ends of the two FIFOs: a reader that kept them would hold the agent's
    # input open, and its own.
    cat "$tmp/slow" > "$tmp/drained" 3>&- 4>&- &
    reader=$!
    sleep 1
    echo '{"execute":"guest-ping"}' >&3
    sleep 1
    exec 3>&- 4>&-
    wait $agent
    wait $reader
    grep -q 'bytes of log dropped: the log did not drain' "$tmp/drained" ||
        { fail "dropped log bytes are said"; tail -n 3 "$tmp/drained"; }
}

if [ "$agent_dir" = irix ]; then
    # A request answered later holds up the ones after it, though they came in the same read:
    # guest-network-get-listeners runs a netstat the host does not have, and its error comes after
    # netstat's end, before the ping's reply. stdin's end does not end the agent before that.
    printf '{"execute":"guest-network-get-listeners","id":1}\n{"execute":"guest-ping","id":2}\n' |
        "$bin" --tty - --verbose --log "$tmp/llog" > "$tmp/got"
    sed -n 1p "$tmp/got" | grep -q '^{"error":{"class":"GenericError","desc":"/usr/etc/netstat failed (status 0x7f00)"},"id":1}$' ||
        { fail "a request answered later"; cat "$tmp/got"; }
    expect "the request after one answered later" '{"return":{},"id":2}' "$(sed -n 2p "$tmp/got")"
    grep -q -- '-> (answered later)' "$tmp/llog" || fail "--verbose says a reply comes later"
fi

if [ "$agent_dir" = macos ]; then
    # vsock asked for, and no device: said in the log, and stdin/stdout still served.
    got=$(printf '{"execute":"guest-ping"}\n' | "$bin" --tty - --vsock 7700 --log "$tmp/vlog")
    expect "stdin/stdout beside a vsock port that fails" '{"return":{}}' "$got"
    grep -q 'vsock port 7700: ' "$tmp/vlog" || { fail "a vsock failure is logged"; cat "$tmp/vlog"; }
fi

if [ "$fails" -ne 0 ]; then
    echo "cli: $fails failures"
    exit 1
fi
echo "cli: ok"
