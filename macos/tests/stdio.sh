#!/bin/sh
# End-to-end framing test over stdin/stdout (--tty -). Plain sh/cmp only: od/hexdump
# differ across the OS X releases this runs on.
agent=${1:-./qemu-guest-agent}
tmp=${TMPDIR:-/tmp}/qemu-guest-agent-stdio.$$
trap 'rm -f $tmp.got $tmp.want $tmp.file $tmp.fifo $tmp.req' 0

# Partial garbage, then 0xFF resync, then a real request: only the request is answered.
printf '{"execute":"guest-p\377{"execute":"guest-sync-delimited","arguments":{"id":42}}\n{"execute":"guest-ping"}\n' \
    | "$agent" --tty - 2>/dev/null > $tmp.got
printf '\377{"return":42}\n{"return":{}}\n' > $tmp.want
if cmp -s $tmp.got $tmp.want; then
    echo "stdio framing ok"
else
    echo "FAIL stdio framing"
    exit 1
fi

# stat applet: both spellings the host uses, and a missing path.
f=$tmp.file
printf 'hello' > $f
chmod 644 $f
bsd=$("$agent" --applet stat -f "%z %p %m" $f) || { echo "FAIL stat -f"; exit 1; }
gnu=$("$agent" --applet stat -c "%s %f %Y" $f) || { echo "FAIL stat -c"; exit 1; }
set -- $bsd; [ "$1" = 5 ] && [ "$2" = 100644 ] || { echo "FAIL stat -f output: $bsd"; exit 1; }
set -- $gnu; [ "$1" = 5 ] && [ "$2" = 81a4 ] || { echo "FAIL stat -c output: $gnu"; exit 1; }
if "$agent" --applet stat -f "%z" $tmp.missing 2>/dev/null; then echo "FAIL stat missing"; exit 1; fi
rm -f $f
echo "stat applet ok"

# netstat applet: without a native table (or on a host) it is the real netstat; on PowerPC it must
# read the same listeners.
for f in inet inet6; do
    "$agent" --applet netstat -an -f $f 2>/dev/null | grep LISTEN > $tmp.got
    /usr/sbin/netstat -an -f $f 2>/dev/null | grep LISTEN > $tmp.want
    if ! cmp -s $tmp.got $tmp.want; then
        echo "FAIL netstat applet -f $f"
        cat $tmp.got $tmp.want
        exit 1
    fi
done
echo "netstat applet ok"

# A log that does not drain does not hold the agent: a FIFO that a process holds open and never
# reads, and enough --verbose traffic to fill its buffer several times over. With a blocking log the
# agent stopped answering at the first full buffer; it must answer every request.
# The holder outlasts the wait below: a blocked agent goes on once nothing holds the FIFO.
mkfifo $tmp.fifo || { echo "FAIL mkfifo"; exit 1; }
sleep 600 3<>$tmp.fifo >/dev/null 2>&1 &
holder=$!
echo '{"execute":"guest-ping"}' > $tmp.req
for k in 1 2 3 4 5 6 7 8 9 10 11; do
    cat $tmp.req $tmp.req > $tmp.want
    mv $tmp.want $tmp.req
done
sleep 1
"$agent" --tty - --verbose --log $tmp.fifo < $tmp.req > $tmp.got 2>/dev/null &
agentpid=$!
k=0
while [ $k -lt 60 ] && [ "`grep -c return $tmp.got`" -lt 2048 ]; do sleep 1; k=`expr $k + 1`; done
got=`grep -c return $tmp.got`
kill $agentpid $holder 2>/dev/null
wait 2>/dev/null
if [ "$got" -ne 2048 ]; then
    echo "FAIL undrained log: $got of 2048 answered"
    exit 1
fi
echo "undrained log ok"
