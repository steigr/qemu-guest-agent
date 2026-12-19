#!/bin/sh
# The agent binary over stdin/stdout (--tty -): framing, a request in parts, requests that arrive
# while a long reply is going out, and the stat applet. Plain sh, cmp and awk: it runs on AIX
# (`make test`) as well as on the host (tests/Makefile).
#
#   tests/stdio.sh BINARY
agent=${1:-./qemu-guest-agent}
tmp=${TMPDIR:-/tmp}/qemu-guest-agent-stdio.$$
trap 'rm -f "$tmp".got "$tmp".want "$tmp".file "$tmp".req' 0
fail() { echo "FAIL $*"; exit 1; }

# Partial garbage, then 0xFF resync, then a real request: only the request is answered.
printf '{"execute":"guest-p\377{"execute":"guest-sync-delimited","arguments":{"id":42}}\n{"execute":"guest-ping"}\n' \
    | "$agent" --tty - 2>/dev/null > "$tmp".got
printf '\377{"return":42}\n{"return":{}}\n' > "$tmp".want
cmp -s "$tmp".got "$tmp".want || fail "stdio framing"
echo "stdio framing ok"

# guest-sync with id 5, in three parts (dompteur's guest-request-part), then a ping.
printf '%s\n' \
    '{"execute":"guest-request-part","arguments":{"data":"eyJleGVjdXRlIjoi","first":true,"last":false}}' \
    '{"execute":"guest-request-part","arguments":{"data":"Z3Vlc3Qtc3luYyIsImFyZ3VtZW50cyI6","first":false,"last":false}}' \
    '{"execute":"guest-request-part","arguments":{"data":"eyJpZCI6NX19","first":false,"last":true}}' \
    '{"execute":"guest-ping"}' | "$agent" --tty - 2>/dev/null > "$tmp".got
printf '{"return":{}}\n{"return":{}}\n{"return":5}\n{"return":{}}\n' > "$tmp".want
cmp -s "$tmp".got "$tmp".want || fail "a request in parts"
echo "request in parts ok"

# Requests that arrive while the agent writes: guest-info's reply is long, and the 200 pings behind
# it are read while it goes out (transport/serve.c). Every one is answered, in order.
{
    echo '{"execute":"guest-info"}'
    k=0
    while [ "$k" -lt 200 ]; do echo '{"execute":"guest-sync","arguments":{"id":'"$k"'}}'; k=$((k + 1)); done
} > "$tmp".req
"$agent" --tty - < "$tmp".req 2>/dev/null > "$tmp".got
[ "$(grep -c supported_commands "$tmp".got)" = 1 ] || fail "guest-info before the syncs"
awk 'NR > 1 { if ($0 != "{\"return\":" NR - 2 "}") { print "line " NR ": " $0; bad = 1 } }
     END { if (NR != 201) { print NR " lines"; bad = 1 } exit bad }' "$tmp".got || fail "syncs in order"
echo "replies in order ok"

# stat applet: both spellings the host uses, and a missing path.
f="$tmp".file
printf 'hello' > "$f"
chmod 644 "$f"
bsd=$("$agent" --applet stat -f "%z %p %m" "$f") || fail "stat -f"
gnu=$("$agent" --applet stat -c "%s %f %Y" "$f") || fail "stat -c"
# shellcheck disable=SC2086 # split on purpose
set -- $bsd; [ "$1" = 5 ] && [ "$2" = 100644 ] || fail "stat -f output: $bsd"
# shellcheck disable=SC2086 # split on purpose
set -- $gnu; [ "$1" = 5 ] && [ "$2" = 81a4 ] || fail "stat -c output: $gnu"
if "$agent" --applet stat -f "%z" "$tmp".missing 2>/dev/null; then fail "stat missing"; fi
echo "stat applet ok"

# --print-inittab is the entry --install makes.
"$agent" --print-inittab | grep '^qemuga:2:respawn:/usr/sbin/qemu-guest-agent ' >/dev/null || fail "--print-inittab"
echo "inittab entry ok"
