#!/bin/sh
# series-gitlink-test.sh - the patch series must apply from the PINNED gitlink of a submodule.
#   For every submodule of submodule-snapshots.lock (or the ones named on the command line) a
#   scratch copy is materialized with `git archive <gitlink>` and the submodule's patches are
#   applied in series order; the first patch that does not apply fails the test.
#   Root-targeted series entries ("../..") are not checked here: they touch the main tree.
#   Usage: sh series-gitlink-test.sh [submodule ...]
#   Prints one line per submodule, then SERIES-GITLINK-TEST pass|fail; exit 1 on fail.
#   Env: DARLING_SRC_DIR (default: repository root), PATCH_EXT_DIR (default $DARLING_SRC_DIR/src/external).
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
BF="$SRC/build-freebsd"
EXT="${PATCH_EXT_DIR:-$SRC/src/external}"
LOCK="$BF/submodule-snapshots.lock"
PDIR="$BF/patches"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/series-gitlink.XXXXXX") || exit 1
trap 'rm -rf "$TMP"' EXIT INT TERM
if [ $# -gt 0 ]; then subs="$*"; else subs=$(awk '!/^#/ && NF {print $1}' "$LOCK"); fi
fail=0
npat=0
for sub in $subs; do
	gl=$(awk -v s="$sub" '$1==s {print $2; exit}' "$LOCK")
	if [ -z "$gl" ]; then echo "FAIL $sub (not in submodule-snapshots.lock)"; fail=1; continue; fi
	pl=$(awk -v s="$sub" '!/^#/ && $1==s {print $2}' "$PDIR/series")
	if [ -z "$pl" ]; then echo "SKIP $sub (no series patches)"; continue; fi
	d="$TMP/$sub"
	mkdir -p "$d" || { echo "FAIL $sub (cannot create scratch dir)"; fail=1; continue; }
	if ! git -C "$EXT/$sub" archive "$gl" 2>"$TMP/$sub.err" | tar -xf - -C "$d"; then
		echo "FAIL $sub (cannot materialize gitlink $gl: $(head -1 "$TMP/$sub.err"))"; fail=1; continue
	fi
	bad=
	n=0
	for pt in $pl; do
		if [ ! -f "$PDIR/$pt" ]; then bad="$pt (patch missing)"; break; fi
		if ! git -C "$d" apply "$PDIR/$pt" 2>"$TMP/$sub.apply.err"; then
			bad="$pt ($(head -1 "$TMP/$sub.apply.err"))"; break
		fi
		n=$((n+1))
	done
	if [ -n "$bad" ]; then
		echo "FAIL $sub from gitlink $gl at patch $n: $bad"; fail=1
	else
		echo "OK $sub ($n patches from gitlink $gl)"; npat=$((npat+n))
	fi
done
if [ "$fail" = 0 ]; then echo "SERIES-GITLINK-TEST pass ($npat patches)"; exit 0; fi
echo "SERIES-GITLINK-TEST fail"; exit 1
