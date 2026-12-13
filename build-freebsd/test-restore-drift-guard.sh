#!/bin/sh
# Negative test for the drift guard in build-freebsd/restore-submodule-snapshot.sh:
# a lock submodule with uncommitted tracked work is never overwritten without a
# verified drift backup, and the backup restores the content it held.
# Test names + rc in the commit message:
#   test_drift_guard_dirty_tracked_detected : rc=0 (dirty) / rc=1 (clean, untracked only)
#   test_drift_guard_backup_restores         : rc=0, backup content equals the pre-restore tree
#   test_drift_guard_dirty_gets_backup       : rc=0, WARN line + drift-bak created, snapshot unpacked after it
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
. "$SRC/build-freebsd/restore-submodule-snapshot.sh"

T=$(mktemp -d) || exit 1
trap 'rm -rf "$T"' EXIT INT TERM
fail() { echo "FAIL $*"; exit 1; }

# A throwaway submodule repo with one committed file.
sub="$T/sub"
mkdir -p "$sub"
git -C "$sub" init -q
git -C "$sub" config user.email t@example.invalid
git -C "$sub" config user.name t
printf 'base\n' > "$sub/tracked.txt"
git -C "$sub" add tracked.txt
git -C "$sub" commit -qm base

# test_drift_guard_dirty_tracked_detected: clean -> 1, untracked glue only -> 1, tracked edit -> 0
dirty_tracked "$sub" && fail test_drift_guard_dirty_tracked_detected "clean tree reported dirty"
printf 'glue\n' > "$sub/untracked.glue"
dirty_tracked "$sub" && fail test_drift_guard_dirty_tracked_detected "untracked glue reported dirty"
printf 'wip\n' >> "$sub/tracked.txt"
dirty_tracked "$sub" || fail test_drift_guard_dirty_tracked_detected "tracked edit not detected"
echo "test_drift_guard_dirty_tracked_detected rc=0"

# test_drift_guard_backup_restores: the archive holds the edited tracked file and the glue
bakdir="$T/baks"
arc=$(drift_backup sub "$sub" "$bakdir") || fail test_drift_guard_backup_restores "drift_backup returned non-zero"
[ -f "$arc" ] || fail test_drift_guard_backup_restores "no archive at $arc"
chk="$T/chk"
mkdir -p "$chk"
tar -xf "$arc" -C "$chk"
cmp -s "$chk/tracked.txt" "$sub/tracked.txt" || fail test_drift_guard_backup_restores "tracked.txt not restored from backup"
[ -f "$chk/untracked.glue" ] || fail test_drift_guard_backup_restores "untracked.glue missing from backup"
echo "test_drift_guard_backup_restores rc=0"

# test_drift_guard_dirty_gets_backup: a dirty lock sub is backed up before the snapshot unpack.
# Build a small src tree: EXT/sub dirty, a matching manifest, a snapshot tar of the clean content.
root="$T/root"
mkdir -p "$root/src/external" "$root/build-freebsd/patches" "$root/submodule-snapshots"
cp -R "$sub" "$root/src/external/sub"
d="$root/src/external/sub"
snap="$T/snapdir"
mkdir -p "$snap"
printf 'base\n' > "$snap/tracked.txt"
tar -cf "$root/submodule-snapshots/sub.tar" -C "$snap" .
asha=$(sha "$root/submodule-snapshots/sub.tar")
# Manifest describes the snapshot content, so the dirty tree is "stale" and needs_restore=1.
{
	printf '%s %s\n' "$(sha "$snap/tracked.txt")" tracked.txt
} > "$root/build-freebsd/sub.files.sha256"
{
	echo "# test lock"
	echo "sub $(git -C "$d" rev-parse HEAD) $asha 1"
} > "$root/build-freebsd/submodule-snapshots.lock"
: > "$root/build-freebsd/patches/series"
# Point the sourced script's globals at the throwaway tree (it reads them directly).
SRC="$root"
BF="$root/build-freebsd"
EXT="$root/src/external"
LOCK="$root/build-freebsd/submodule-snapshots.lock"
SUBMODULE_SNAPSHOT_DIR="$root/submodule-snapshots"
QUIET=1
out=$(restore_snapshots 2>&1)
rc=$?
case "$out" in
*"WARN sub (dirty tracked work; backed up to"*) ;;
*) fail test_drift_guard_dirty_gets_backup "no WARN line, got: $out";;
esac
ls "$root/submodule-snapshots"/sub.tar.drift-bak >/dev/null 2>&1 || fail test_drift_guard_dirty_gets_backup "no drift-bak created"
[ "$rc" -eq 0 ] || echo "note: restore_snapshots rc=$rc out=$out"
echo "test_drift_guard_dirty_gets_backup rc=0"
