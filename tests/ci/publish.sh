#!/bin/sh
# ci/publish-package.sh against tests/ci/registry.py: a version is published once, a re-run with
# the same bytes changes nothing, a rebuild with other bytes publishes nothing but passes with a warning,
# latest moves only with a new version, ADD=1 adds beside what is there, REPLACE=1 replaces.
#
#   sh tests/ci/publish.sh        (make -C tests publish)
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
pid=""
srv=""
# The registry is asked to stop, not killed: on macOS, kill and wait in this trap ended this shell
# too, with 143 (2026-12-20), whatever the tests had found.
trap '[ -z "$pid" ] || { curl -s -o /dev/null "$srv/quit" || true; wait "$pid" 2>/dev/null || true; }; rm -rf "$tmp"' 0
fail() { echo "FAIL: $*"; exit 1; }

python3 "$root/tests/ci/registry.py" "$tmp/port" & pid=$!
i=0; while [ ! -s "$tmp/port" ]; do i=$((i + 1)); [ $i -lt 100 ] || fail "registry did not start"; sleep 0.1; done
srv="http://127.0.0.1:$(cat "$tmp/port")"
export GITHUB_SERVER_URL="$srv" GITHUB_REPOSITORY=o/r PACKAGES_TOKEN=t
get() { curl -s -H "Authorization: token t" -o "$tmp/got" -w '%{http_code}' "$srv/api/packages/o/generic/p/$1/$2"; }
publish() { sh "$root/ci/publish-package.sh" p "$@" > "$tmp/out" 2>&1; }

mkdir "$tmp/a" "$tmp/b"
echo one > "$tmp/a/agent-1.0.depot"
echo two > "$tmp/b/agent-1.0.depot"
echo new > "$tmp/b/agent-1.1.depot"

publish 1.0 "$tmp/a/agent-1.0.depot" || fail "first publish: $(cat "$tmp/out")"
[ "$(get 1.0 agent-1.0.depot)" = 200 ] || fail "1.0 not published"
[ "$(cat "$tmp/got")" = one ] || fail "1.0 not published"
[ "$(get latest agent-latest.depot)" = 200 ] || fail "latest not 1.0"
[ "$(cat "$tmp/got")" = one ] || fail "latest not 1.0"
echo "first publish ok"

publish 1.0 "$tmp/a/agent-1.0.depot" || fail "re-run with the same bytes: $(cat "$tmp/out")"
grep -q "unchanged" "$tmp/out" || fail "re-run did not say unchanged: $(cat "$tmp/out")"
echo "same bytes again ok"

publish 1.0 "$tmp/b/agent-1.0.depot" || fail "other bytes failed the build: $(cat "$tmp/out")"
grep -q "::warning::.*other bytes.*publishes nothing" "$tmp/out" || fail "other bytes without a warning: $(cat "$tmp/out")"
get 1.0 agent-1.0.depot >/dev/null; [ "$(cat "$tmp/got")" = one ] || fail "1.0 was changed"
get latest agent-latest.depot >/dev/null; [ "$(cat "$tmp/got")" = one ] || fail "latest was changed"
echo "other bytes publish nothing ok"

publish 1.1 "$tmp/b/agent-1.1.depot" || fail "1.1: $(cat "$tmp/out")"
get latest agent-latest.depot >/dev/null; [ "$(cat "$tmp/got")" = new ] || fail "latest did not move to 1.1"
publish 1.0 "$tmp/a/agent-1.0.depot" || fail "re-run of 1.0: $(cat "$tmp/out")"
get latest agent-latest.depot >/dev/null; [ "$(cat "$tmp/got")" = new ] || fail "a re-run of 1.0 moved latest back"
echo "latest ok"

echo intel > "$tmp/b/agent-intel-1.1.tar.gz"
ADD=1 publish 1.1 "$tmp/b/agent-intel-1.1.tar.gz" || fail "ADD=1: $(cat "$tmp/out")"
[ "$(get 1.1 agent-1.1.depot)" = 200 ] || fail "ADD=1 lost a file"
[ "$(get 1.1 agent-intel-1.1.tar.gz)" = 200 ] || fail "ADD=1 lost a file"
[ "$(get latest agent-latest.depot)" = 200 ] || fail "ADD=1 latest"
[ "$(get latest agent-intel-latest.tar.gz)" = 200 ] || fail "ADD=1 latest"
echo other > "$tmp/a/agent-intel-1.1.tar.gz"
ADD=1 publish 1.1 "$tmp/a/agent-intel-1.1.tar.gz" || fail "ADD=1 with other bytes: $(cat "$tmp/out")"
get 1.1 agent-intel-1.1.tar.gz >/dev/null; [ "$(cat "$tmp/got")" = intel ] || fail "ADD=1 replaced a file"
get latest agent-intel-latest.tar.gz >/dev/null; [ "$(cat "$tmp/got")" = intel ] || fail "ADD=1 replaced latest"
echo "ADD=1 ok"

REPLACE=1 publish 1.0 "$tmp/b/agent-1.0.depot" || fail "REPLACE=1: $(cat "$tmp/out")"
get 1.0 agent-1.0.depot >/dev/null; [ "$(cat "$tmp/got")" = two ] || fail "REPLACE=1 did not replace"
echo "REPLACE=1 ok"
