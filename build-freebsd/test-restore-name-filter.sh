#!/bin/sh
# Tests for the positional name filter in build-freebsd/restore-submodule-snapshot.sh:
# names on the command line restrict the walk to the matching lock records; an
# unselected record is never unpacked, reset or reported.
# Test names + rc in the commit message:
#   test_name_filter_restores_selected : rc=0, RESTORED line for the selected record
#   test_name_filter_keeps_unselected  : rc=0, git status of the unselected record unchanged, nothing printed for it
#   test_name_filter_no_args_walks_all : rc=0, both records walked without names
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
. "$SRC/build-freebsd/restore-submodule-snapshot.sh"

T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT INT TERM
fail() { echo "FAIL $*"; exit 1; }

root="$T/root"
mkdir -p "$root/src/external" "$root/build-freebsd/patches" "$root/submodule-snapshots"
: > "$root/.gitmodules"
: > "$root/build-freebsd/patches/series"
: > "$root/build-freebsd/submodule-snapshots.lock"

# Two throwaway submodule repos, each with one committed file and a matching
# snapshot tar + manifest + lock record.
for name in alpha beta; do
	d="$root/src/external/$name"
	mkdir -p "$d"
	git -C "$d" init -q
	git -C "$d" config user.email t@example.invalid
	git -C "$d" config user.name t
	printf 'base %s\n' "$name" > "$d/tracked.txt"
	git -C "$d" add tracked.txt
	git -C "$d" commit -qm base
	snap="$T/snap-$name"
	mkdir -p "$snap"
	cp "$d/tracked.txt" "$snap/tracked.txt"
	tar -cf "$root/submodule-snapshots/$name.tar" -C "$snap" .
	{
		printf '%s %s\n' "$(sha "$snap/tracked.txt")" tracked.txt
	} > "$root/build-freebsd/$name.files.sha256"
	printf '%s %s %s 1\n' "$name" "$(git -C "$d" rev-parse HEAD)" "$(sha "$root/submodule-snapshots/$name.tar")" \
		>> "$root/build-freebsd/submodule-snapshots.lock"
done

# Point the sourced script's globals at the throwaway tree.
SRC="$root"
BF="$root/build-freebsd"
EXT="$root/src/external"
LOCK="$root/build-freebsd/submodule-snapshots.lock"
SUBMODULE_SNAPSHOT_DIR="$root/submodule-snapshots"
QUIET=

# alpha is stale: an uncommitted edit of its tracked file (the manifest no longer matches).
printf 'wip alpha\n' >> "$root/src/external/alpha/tracked.txt"
# beta is dirty: an uncommitted edit of its tracked file.
printf 'wip\n' >> "$root/src/external/beta/tracked.txt"
beta_before=$(git -C "$root/src/external/beta" status --porcelain)

# test_name_filter_restores_selected: only the named record is restored.
out=$(restore_snapshots alpha 2>&1)
rc=$?
[ "$rc" -eq 0 ] || fail test_name_filter_restores_selected "rc=$rc out=$out"
case "$out" in
*"RESTORED alpha"*) ;;
*) fail test_name_filter_restores_selected "no RESTORED alpha, got: $out" ;;
esac
printf 'base alpha\n' > "$T/want-alpha"
cmp -s "$root/src/external/alpha/tracked.txt" "$T/want-alpha" || fail test_name_filter_restores_selected "alpha content not restored"
echo "test_name_filter_restores_selected rc=0"

# test_name_filter_keeps_unselected: the dirty record outside the filter is untouched and silent.
beta_after=$(git -C "$root/src/external/beta" status --porcelain)
[ "$beta_before" = "$beta_after" ] || fail test_name_filter_keeps_unselected "git status changed: [$beta_before] -> [$beta_after]"
case "$out" in
*"beta"*) fail test_name_filter_keeps_unselected "unselected record reported: $out" ;;
esac
echo "test_name_filter_keeps_unselected rc=0"

# test_name_filter_no_args_walks_all: no names = every record, as before.
out=$(restore_snapshots 2>&1)
rc=$?
[ "$rc" -eq 0 ] || fail test_name_filter_no_args_walks_all "rc=$rc out=$out"
case "$out" in
*"OK alpha"*) ;;
*) fail test_name_filter_no_args_walks_all "alpha not walked, got: $out" ;;
esac
case "$out" in
*"RESTORED beta"*) ;;
*) fail test_name_filter_no_args_walks_all "beta not restored, got: $out" ;;
esac
echo "test_name_filter_no_args_walks_all rc=0"
