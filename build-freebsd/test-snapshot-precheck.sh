#!/bin/sh
# Tests for the snapshot archive precheck in build-freebsd/restore-submodule-snapshot.sh:
# a stale <name>.tar is refused before any mutation, a matching one restores as before.
# Test names + rc in the commit message:
#   test_snapshot_precheck_refuses_stale : rc=1, exact REFUSE line, submodule state unchanged
#   test_snapshot_precheck_allows_valid  : rc=0, RESTORED line, content taken from the archive
#   test_snapshot_precheck_skips_fresh   : rc=0, no REFUSE for a record that needs no restore
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
. "$SRC/build-freebsd/restore-submodule-snapshot.sh"

T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT INT TERM
fail() { echo "FAIL $*"; exit 1; }

# Throwaway src tree: one submodule with one committed file, its manifest, its lock
# line and a private snapshot dir (never the real one).
root="$T/root"
mkdir -p "$root/src/external/sub" "$root/build-freebsd/patches"
: > "$root/.gitmodules"
: > "$root/build-freebsd/patches/series"
d="$root/src/external/sub"
git -C "$d" init -q
git -C "$d" config user.email t@example.invalid
git -C "$d" config user.name t
printf 'base\n' > "$d/tracked.txt"
git -C "$d" add tracked.txt
git -C "$d" commit -qm base

snapdir=$(mktemp -d "$T/snap.XXXXXX")
snap="$T/content"
mkdir -p "$snap"
printf 'base\n' > "$snap/tracked.txt"
tar -cf "$snapdir/sub.tar" -C "$snap" .
asha=$(sha "$snapdir/sub.tar")
printf '%s %s\n' "$(sha "$snap/tracked.txt")" tracked.txt > "$root/build-freebsd/sub.files.sha256"
printf 'sub %s %s 1\n' "$(git -C "$d" rev-parse HEAD)" "$asha" > "$root/build-freebsd/submodule-snapshots.lock"

# Point the sourced script's globals at the throwaway tree.
SRC="$root"
BF="$root/build-freebsd"
EXT="$root/src/external"
LOCK="$root/build-freebsd/submodule-snapshots.lock"
SUBMODULE_SNAPSHOT_DIR="$snapdir"
QUIET=1

# A foreign archive: same dir, different content, so its sha256 differs from the lock.
other="$T/other"
mkdir -p "$other"
printf 'other\n' > "$other/tracked.txt"
tar -cf "$snapdir/sub.tar" -C "$other" .
foreign=$(sha "$snapdir/sub.tar")
[ "$foreign" != "$asha" ] || fail setup "foreign archive has the lock's sha"

# test_snapshot_precheck_refuses_stale: stale record + archive with a foreign sha.
# The edit makes the tree differ from the manifest, so the record needs a restore.
printf 'wip\n' >> "$d/tracked.txt"
before_status=$(git -C "$d" status --porcelain)
before_sha=$(sha "$d/tracked.txt")
out=$(restore_snapshots 2>&1)
rc=$?
[ "$rc" -eq 1 ] || fail test_snapshot_precheck_refuses_stale "rc=$rc out=$out"
want="REFUSE stale snapshot archive sub: lock $asha != $foreign ($snapdir/sub.tar) — regenerate with gen-submodule-snapshots.sh"
printf '%s\n' "$out" | grep -qxF "$want" || fail test_snapshot_precheck_refuses_stale "no exact REFUSE line, want [$want], got: $out"
[ "$(git -C "$d" status --porcelain)" = "$before_status" ] || fail test_snapshot_precheck_refuses_stale "submodule status changed"
[ "$(sha "$d/tracked.txt")" = "$before_sha" ] || fail test_snapshot_precheck_refuses_stale "tracked content changed"
[ ! -e "$snapdir/sub.tar.drift-bak" ] || fail test_snapshot_precheck_refuses_stale "drift backup written before the refusal"
echo "test_snapshot_precheck_refuses_stale rc=0"

# test_snapshot_precheck_allows_valid: the matching archive restores as before.
tar -cf "$snapdir/sub.tar" -C "$snap" .
[ "$(sha "$snapdir/sub.tar")" = "$asha" ] || fail test_snapshot_precheck_allows_valid "valid archive not rebuilt"
out=$(restore_snapshots 2>&1)
rc=$?
[ "$rc" -eq 0 ] || fail test_snapshot_precheck_allows_valid "rc=$rc out=$out"
printf '%s\n' "$out" | grep -q "RESTORED sub" || fail test_snapshot_precheck_allows_valid "no RESTORED line, got: $out"
cmp -s "$d/tracked.txt" "$snap/tracked.txt" || fail test_snapshot_precheck_allows_valid "content not taken from the archive"
echo "test_snapshot_precheck_allows_valid rc=0"

# test_snapshot_precheck_skips_fresh: the tree now matches the manifest, so a stale
# archive is not consulted and must not refuse.
tar -cf "$snapdir/sub.tar" -C "$other" .
QUIET=
out=$(restore_snapshots 2>&1)
rc=$?
[ "$rc" -eq 0 ] || fail test_snapshot_precheck_skips_fresh "rc=$rc out=$out"
case "$out" in
*REFUSE*) fail test_snapshot_precheck_skips_fresh "refused a record that needs no restore: $out" ;;
esac
printf '%s\n' "$out" | grep -q "OK sub" || fail test_snapshot_precheck_skips_fresh "no OK line, got: $out"
echo "test_snapshot_precheck_skips_fresh rc=0"
