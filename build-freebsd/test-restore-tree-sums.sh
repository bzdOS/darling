#!/bin/sh
# Tests for tree_sums_ok in build-freebsd/restore-submodule-snapshot.sh
# Test names + rc in the commit message:
#   test_tree_sums_ok_missing_manifest_file : rc=1, output names the missing file
#   test_tree_sums_ok_retry_passes          : rc=0 (first measurement truncated, second passes)
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
. "$SRC/build-freebsd/restore-submodule-snapshot.sh"

T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT INT TERM

# test_tree_sums_ok_missing_manifest_file: manifest lists a file that is not in the tree
tdir="$T/negtree"
mkdir -p "$tdir"
printf 'hello\n' > "$tdir/keep.txt"
m="$T/neg.manifest"
{
	printf '%s %s\n' "$(sha "$tdir/keep.txt")" keep.txt
	printf '%s %s\n' 0000000000000000000000000000000000000000000000000000000000000000 missing.txt
} > "$m"
out=$(tree_sums_ok "$tdir" "$m" 2>&1)
rc=$?
if [ "$rc" -ne 1 ]; then
	echo "FAIL test_tree_sums_ok_missing_manifest_file rc=$rc (want 1)"
	echo "$out"
	exit 1
fi
case "$out" in
*missing.txt*) ;;
*) echo "FAIL test_tree_sums_ok_missing_manifest_file (missing.txt not named)"; echo "$out"; exit 1;;
esac
echo "test_tree_sums_ok_missing_manifest_file rc=1"

# test_tree_sums_ok_retry_passes: first measurement truncated, second passes
tdir="$T/returntree"
mkdir -p "$tdir"
printf 'a\n' > "$tdir/a.txt"
printf 'b\n' > "$tdir/b.txt"
m="$T/return.manifest"
{
	printf '%s %s\n' "$(sha "$tdir/a.txt")" a.txt
	printf '%s %s\n' "$(sha "$tdir/b.txt")" b.txt
} > "$m"
full=$(tree_sums "$tdir")
trunc="$T/truncated"
# START_TEST_TREE_SUMS_TRUNCATE
tree_sums() {
	if [ -f "$trunc" ]; then
		printf '%s\n' "$full"
	else
		touch "$trunc"
		printf '%s\n' "$full" | sed -n '1p'
	fi
}
# END_TEST_TREE_SUMS_TRUNCATE
rc=0
tree_sums_ok "$tdir" "$m" || rc=$?
if [ "$rc" -ne 0 ]; then
	echo "FAIL test_tree_sums_ok_retry_passes rc=$rc (want 0)"
	exit 1
fi
echo "test_tree_sums_ok_retry_passes rc=0"
