#!/bin/sh
# Runner side: publish files as one generic package version of the repository's
# owner on Forgejo, under its version and again under "latest". A "-<version>" in a
# file's name becomes "-latest" in the latest copy.
#
#   publish-package.sh <package> <version> <file>...
#
# A version once published is not replaced. Each file is looked for in the version first:
# one that is there with the same bytes is left as it is, and one that is there with other
# bytes means this build publishes nothing: it says so with a warning and ends well, since the
# build and its tests passed. Hosts pin a version's files by their SHA-256
# (virtualization/dompteur's guest/*.tsv), and a rebuild of the same version, as a push that
# changes only a README or a workflow starts, makes other bytes (the packages carry their build
# time): such a pin would break. A new build needs a new version to be published. Until
# 2026-12-21 the job failed here, and so did every push to main that did not bump the version.
# "latest" follows the version, and moves only when something of it was uploaded, so a re-run of
# an older commit does not move it back.
#
# REPLACE=1 deletes the version first and uploads it again, as this script did before
# 2026-12-20: for a version nothing pins yet, and only by hand.
#
# Authenticates with PACKAGES_JWT, an Actions ID token for an Authorized Integration
# that carries write:package (the job's own token cannot write packages), or with
# PACKAGES_TOKEN, an access token. Needs the Forgejo variables of the job.
#
# ADD=1 adds the files to the versions, beside what is there: the Intel job of a driver's
# workflow puts its files beside the PowerPC job's, in the same version, after it. The rule
# above holds for each file it adds.
set -eu
pkg=$1; ver=$2; shift 2
[ $# -gt 0 ] || { echo "usage: $0 <package> <version> <file>..."; exit 2; }
owner=${GITHUB_REPOSITORY%%/*}
repo=${GITHUB_REPOSITORY#*/}
api="${GITHUB_SERVER_URL}/api/packages/${owner}/generic/${pkg}"
if [ -n "${PACKAGES_JWT:-}" ]; then
	auth="Authorization: bearer $PACKAGES_JWT"
else
	auth="Authorization: token ${PACKAGES_TOKEN:?no PACKAGES_JWT or PACKAGES_TOKEN to publish packages with}"
fi
resp=$(mktemp)
there=$(mktemp)
trap 'rm -f "$resp" "$there"' 0

# sha256sum is coreutils', which macOS has not; shasum is perl's, which a bare Ubuntu has not.
sum() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }

if [ "${REPLACE:-}" = 1 ]; then
	echo "REPLACE=1: $pkg $ver is deleted and uploaded again"
	curl -s -m 60 -o /dev/null -X DELETE -H "$auth" "$api/$ver" || true
fi

# What of the version is to be uploaded: every file not there yet. A file there with other
# bytes ends the script with a warning, before anything is uploaded.
todo=""
for file in "$@"; do
	name=$(basename "$file")
	code=$(curl -s -m 600 -o "$there" -w '%{http_code}' -H "$auth" "$api/$ver/$name" || echo 000)
	case $code in
	404) todo="$todo $file" ;;
	200)
		if [ "$(sum "$there")" = "$(sum "$file")" ]; then
			echo "$pkg $ver: $name is there already, with the same bytes"
		else
			echo "::warning::$pkg $ver: $name is there already, with other bytes (SHA-256 $(sum "$there"); this build's is $(sum "$file")). A published version is not replaced, so this build publishes nothing: give it a new version to publish it."
			exit 0
		fi
		;;
	*)
		echo "looking for $name in $pkg $ver: HTTP $code"
		exit 1
		;;
	esac
done
if [ -z "$todo" ]; then
	echo "published $pkg $ver before, unchanged: ${GITHUB_SERVER_URL}/${owner}/-/packages/generic/${pkg}/${ver}"
	exit 0
fi

put() {
	code=$(curl -s -m 600 -o "$resp" -w '%{http_code}' -X PUT -H "$auth" --upload-file "$1" "$api/$2/$3")
	[ "$code" = 201 ] || {
		cat "$resp"; echo
		echo "publishing $3 as $pkg $2: HTTP $code"
		exit 1
	}
	echo "$pkg $2: $3"
}

# shellcheck disable=SC2086 # a list of file names, which the workflows make without spaces
for file in $todo; do
	put "$file" "$ver" "$(basename "$file")"
done
# latest is replaced, as the alias it is: all of it, or with ADD=1 the files added to it.
[ "${ADD:-}" = 1 ] || curl -s -m 60 -o /dev/null -X DELETE -H "$auth" "$api/latest" || true
for file in "$@"; do
	name=$(basename "$file" | sed "s/-$ver/-latest/")
	[ "${ADD:-}" != 1 ] || curl -s -m 60 -o /dev/null -X DELETE -H "$auth" "$api/latest/$name" || true
	put "$file" latest "$name"
done
# Attach the package to the repository (best effort: the page then lists it).
curl -s -m 60 -o /dev/null -X POST -H "$auth" \
	"${GITHUB_SERVER_URL}/api/v1/packages/${owner}/generic/${pkg}/-/link/${repo}" || true
echo "published $pkg $ver: ${GITHUB_SERVER_URL}/${owner}/-/packages/generic/${pkg}/${ver}"
