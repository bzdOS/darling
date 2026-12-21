#!/bin/sh
# gen-submodule-snapshots.sh - regenerate the snapshot data of submodule-snapshots.lock
# from the series, so a gitlink shift is one command and not hand edits.
#
# The locked data is the content restore materializes: the submodule at its gitlink
# WITH THE PATCH SERIES APPLIED (measured: xnu sums carry exactly the patched files,
# libxpc carries the stub.c of libsystem-stub-files.patch). So for each lock entry this
# script builds that tree in a scratch dir (git archive <gitlink> + the series' patches
# for that submodule, in series order) and derives:
#   - <name>.files.sha256 in $SRC/build-freebsd: "<sha256> <path>" per file/symlink
#     (same walk and sha as restore-submodule-snapshot.sh's tree_sums)
#   - <name>.tar in $SUBMODULE_SNAPSHOT_DIR: deterministic archive (fixed mtime/owner)
#   - the lock line: gitlink kept, archive sha256 and file count rewritten
# Nothing comes from the live worktree, so local dirt cannot leak into the data.
# A submodule whose gitlink objects are missing, whose archive cannot be built, or
# whose patches do not apply is reported and its lock line is kept unchanged.
# The .tar archives live outside the repo in $SUBMODULE_SNAPSHOT_DIR (required in write
# mode); only the lock and the <name>.files.sha256 sums are committed.
# Usage: DARLING_SRC_DIR=... SUBMODULE_SNAPSHOT_DIR=... sh build-freebsd/gen-submodule-snapshots.sh [--check] [name...]
#   --check: write nothing; per entry OK (built sums == committed sums) or DIFF/FAIL.
# Env: SUBMODULE_SNAPSHOT_DIR (archives <name>.tar; required to write),
#      PATCH_EXT_DIR (submodules, default $SRC/src/external).
set -u
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
BF="$SRC/build-freebsd"
PDIR="$BF/patches"
EXT="${PATCH_EXT_DIR:-$SRC/src/external}"
LOCK="$BF/submodule-snapshots.lock"
SNAP="${SUBMODULE_SNAPSHOT_DIR:-}"

# non-interactive git/ssh: gate runs must never block on tty prompts or network auth
export GIT_TERMINAL_PROMPT=0
GIT_SSH_COMMAND="${GIT_SSH_COMMAND:-ssh -o BatchMode=yes -o ConnectTimeout=15 -o StrictHostKeyChecking=yes}"
export GIT_SSH_COMMAND
[ -f "$LOCK" ] || { echo "FATAL: no lock at $LOCK" >&2; exit 1; }

CHECK=0
NAMES=""
for a in "$@"; do
	case "$a" in
	--check) CHECK=1 ;;
	-*) echo "FATAL: unknown option $a" >&2; exit 2 ;;
	*) NAMES="$NAMES $a" ;;
	esac
done

sha256_file() { if command -v sha256 >/dev/null 2>&1; then sha256 -q "$1" | tr -d '\n'; else sha256sum "$1" | awk '{print $1}'; fi; }
sha256_stdin() { if command -v sha256 >/dev/null 2>&1; then sha256 -q | tr -d '\n'; else sha256sum | awk '{print $1}'; fi; }
sha() { if [ -L "$1" ]; then printf 'L:%s' "$(readlink "$1")" | sha256_stdin; else sha256_file "$1"; fi; }

# START_TREE_SUMS
# Contract: prints "<sha256> <path>" sorted for every file/symlink under $1, .git excluded;
# the same walk and sha as restore-submodule-snapshot.sh's tree_sums, so a generated sum
# file compares byte-for-byte against what the restore side computes.
# input:  $1 - a directory
# output: the sorted sum lines on stdout
tree_sums() {
	( cd "$1" && find . -path ./.git -prune -o \( -type f -o -type l \) -print | LC_ALL=C sort | sed 's|^\./||' | while IFS= read -r f; do
		printf '%s %s\n' "$(sha "$f")" "$f"; done )
}
# END_TREE_SUMS

want() { [ -z "$NAMES" ] && return 0; for n in $NAMES; do [ "$n" = "$1" ] && return 0; done; return 1; }

# write mode needs the archive dir (the sums are only half the data); check mode does not
if [ "$CHECK" = 0 ] && [ -z "$SNAP" ]; then
	echo "FATAL: SUBMODULE_SNAPSHOT_DIR is not set (the dir holding <name>.tar)" >&2
	exit 2
fi

# START_GITLINK_FETCH
# Contract: makes the gitlink commit $2 of submodule $1 readable by setting GITLINK_OBJDIR
# (exported: git archive below runs with it as GIT_OBJECT_DIRECTORY). Looks in the submodule's
# own object base first; when the commit is absent there, fetches it from the local mirror
# ($SUBMODULE_MIRROR_SRC/.git/modules/src/external/<name>, file transport) or from the submodule's
# own upstream URL, into a temporary object repository shared with the submodule's base
# (GIT_ALTERNATE_OBJECT_DIRECTORIES). FAIL is reserved for "no source has the object".
# input:  $1 submodule name, $2 gitlink sha
# output: 0 when readable (GITLINK_OBJDIR set), 1 with a FAIL line otherwise
# sideEffects: writes only under a mktemp dir in $TMPDIR
gitlink_objects() {
	_gn=$1; _gs=$2
	GITLINK_OBJDIR=""
	_gd="$EXT/$_gn"
	# Commit present in the submodule's own object base: record its objdir
	# (an empty GITLINK_OBJDIR here is the defect this guards against).
	if git -C "$_gd" cat-file -e "${_gs}^{commit}" 2>/dev/null; then
		GITLINK_OBJDIR="$(git -C "$_gd" rev-parse --git-path objects 2>/dev/null)"
		case "$GITLINK_OBJDIR" in /*) ;; *) GITLINK_OBJDIR="$_gd/$GITLINK_OBJDIR" ;; esac
		if [ -z "$GITLINK_OBJDIR" ] || [ ! -d "$GITLINK_OBJDIR" ]; then
			echo "FAIL $_gn (objdir)"; return 1
		fi
		export GITLINK_OBJDIR
		return 0
	fi
	_gtmp=$(mktemp -d "${TMPDIR:-/tmp}/gitlink-obj.XXXXXX") || { echo "FAIL $_gn (mktemp)"; return 1; }
	git init -q --bare "$_gtmp/repo" >/dev/null 2>&1 || { rm -rf "$_gtmp"; echo "FAIL $_gn (git init)"; return 1; }
	_galt="$(git --git-dir="$_gd/.git" rev-parse --git-path objects 2>/dev/null)"
	if [ -z "${SUBMODULE_MIRROR_SRC:-}" ]; then
		[ -n "${_SUBMOD_NET_SKIP_REPORTED:-}" ] || { echo "no submodule mirror set, network fetch skipped" >&2; _SUBMOD_NET_SKIP_REPORTED=1; }
	else
		for _gsrc in "${SUBMODULE_MIRROR_SRC}/.git/modules/src/external/$_gn" "$(git -C "$_gd" config --get remote.origin.url 2>/dev/null)"; do
			[ -n "$_gsrc" ] || continue
			if GIT_OBJECT_DIRECTORY="$_gtmp/repo/objects" GIT_ALTERNATE_OBJECT_DIRECTORIES="$_galt" \
			   timeout 90 git -C "$_gtmp/repo" -c protocol.file.allow=always fetch -q --no-tags "$_gsrc" "$_gs" 2>/dev/null; then
				if GIT_OBJECT_DIRECTORY="$_gtmp/repo/objects" GIT_ALTERNATE_OBJECT_DIRECTORIES="$_galt" git cat-file -e "${_gs}^{commit}" 2>/dev/null; then
					GITLINK_OBJDIR="$_gtmp/repo/objects"
					export GITLINK_OBJDIR
					return 0
				fi
			fi
		done
	fi
	rm -rf "$_gtmp"
	echo "FAIL $_gn (gitlink $_gs not in objects and no mirror/upstream source has it)"
	return 1
}
# END_GITLINK_FETCH

# START_BUILD_LOCKED_TREE
# Contract: materializes the locked tree of submodule $1 at gitlink $2 into $3:
# git archive of the commit (from its own objects or the fetched gitlink objects), then every
# series patch for that submodule in series order.
# input:  $1 submodule name, $2 gitlink, $3 empty scratch dir
# output: 0 when the tree is complete, 1 (with a reason on stdout) otherwise
# sideEffects: writes only inside $3 (object fetch: see gitlink_objects)
build_locked_tree() {
	_n=$1; _gl=$2; _w=$3
	gitlink_objects "$_n" "$_gl" || return 1
	if [ -z "$GITLINK_OBJDIR" ]; then echo "FAIL $_n (objdir)"; return 1; fi
	if [ -n "$GITLINK_OBJDIR" ]; then
		GIT_OBJECT_DIRECTORY="$GITLINK_OBJDIR" git -C "$EXT/$_n" archive "$_gl" | tar -x -C "$_w" || { echo "FAIL $_n (git archive extract)"; return 1; }
	else
		git -C "$EXT/$_n" archive "$_gl" | tar -x -C "$_w" || { echo "FAIL $_n (git archive extract)"; return 1; }
	fi
	while read -r _sub _pt; do
		case "$_sub" in ''|'#'*|'../..') continue ;; esac
		[ "$_sub" = "$_n" ] || continue
		[ -f "$PDIR/$_pt" ] || { echo "FAIL $_n (missing patch $_pt)"; return 1; }
		git -C "$_w" apply "$PDIR/$_pt" >/dev/null 2>&1 || { echo "FAIL $_n (patch $_pt does not apply)"; return 1; }
	done < "$PDIR/series"
	return 0
}
# END_BUILD_LOCKED_TREE

rc=0
newlock="$(mktemp "${TMPDIR:-/tmp}/gen-snap.XXXXXX")" || exit 1
trap 'rm -f "$newlock"' EXIT INT TERM
while IFS= read -r line; do
	case "$line" in
	''|'#'*) printf '%s\n' "$line" >> "$newlock"; continue ;;
	esac
	name=$(printf '%s\n' "$line" | awk '{print $1}')
	lock_gitlink=$(printf '%s\n' "$line" | awk '{print $2}')
	oldsha=$(printf '%s\n' "$line" | awk '{print $3}')
	oldcount=$(printf '%s\n' "$line" | awk '{print $4}')
	if ! want "$name"; then printf '%s\n' "$line" >> "$newlock"; continue; fi
	# source of truth for the gitlink is the superproject record, not the lock line
	gitlink=$(git -C "$SRC" ls-tree HEAD -- "src/external/$name" 2>/dev/null | awk '{print $3}')
	[ -n "$gitlink" ] || gitlink="$lock_gitlink"
	if [ "$gitlink" != "$lock_gitlink" ]; then
		echo "INFO $name gitlink lock=$lock_gitlink superproject=$gitlink (using superproject)"
	fi
	work=$(mktemp -d "${TMPDIR:-/tmp}/gen-snap-w.XXXXXX") || { echo "FAIL $name (mktemp)"; rc=1; printf '%s\n' "$line" >> "$newlock"; continue; }
	if ! why=$(build_locked_tree "$name" "$gitlink" "$work"); then
		echo "$why"; rc=1; rm -rf "$work"; printf '%s\n' "$line" >> "$newlock"; continue
	fi
	sums="$BF/$name.files.sha256"
	tarball="$SNAP/$name.tar"
	tree_sums "$work" > "$work.sums" || { echo "FAIL $name (tree_sums)"; rc=1; rm -rf "$work" "$work.sums"; printf '%s\n' "$line" >> "$newlock"; continue; }
	count=$(wc -l < "$work.sums" | tr -d ' ')
	if [ "$CHECK" = 1 ]; then
		# START_LOCK_ARCHIVE_CHECK
		# Contract: in check mode, when the archive dir holds <name>.tar, the lock line's archive
		# sha256 and file count must match it. A series/gitlink change regenerates the sums but
		# leaves the lock line stale, and restore then dies on a sha mismatch far from the cause.
		# input:  $name, $oldsha, $oldcount, $count, $SNAP (archive dir)
		# output: 0 when the lock line matches (or no archive to compare), 1 with a FAIL line otherwise
		if [ -n "$SNAP" ] && [ -f "$SNAP/$name.tar" ]; then
			tarsha=$(sha "$SNAP/$name.tar")
			if [ "$tarsha" != "$oldsha" ] || [ "$count" != "$oldcount" ]; then
				echo "FAIL $name (lock archive $oldsha/$oldcount != $SNAP/$name.tar $tarsha/$count; regenerate the snapshot)"
				rc=1
				rm -rf "$work" "$work.sums"
				printf '%s\n' "$line" >> "$newlock"
				continue
			fi
		fi
		# END_LOCK_ARCHIVE_CHECK
		if cmp -s "$work.sums" "$sums"; then
			echo "OK $name ($count files)"
		else
			sort "$work.sums" > "$work.sorted"; sort "$sums" > "$work.committed"
			oc=$(comm -13 "$work.sorted" "$work.committed" | wc -l)
			ob=$(comm -23 "$work.sorted" "$work.committed" | wc -l)
			echo "DIFF $name (built $count files vs committed $(wc -l < "$sums" | tr -d ' '); $oc only committed, $ob only built)"
		fi
		rm -rf "$work" "$work.sums" "$work.sorted" "$work.committed"
		printf '%s\n' "$line" >> "$newlock"
		continue
	fi
	mv "$work.sums" "$sums" || { echo "FAIL $name (cannot write $sums)"; rc=1; rm -rf "$work"; printf '%s\n' "$line" >> "$newlock"; continue; }
	mkdir -p "$SNAP" || { echo "FAIL $name (cannot create $SNAP)"; rc=1; rm -rf "$work"; printf '%s\n' "$line" >> "$newlock"; continue; }
	( cd "$work" && tar --format=ustar --mtime='@0' --uid 0 --gid 0 --uname '' --gname '' -cf "$tarball" . ) || { echo "FAIL $name (tar)"; rc=1; rm -rf "$work"; printf '%s\n' "$line" >> "$newlock"; continue; }
	rm -rf "$work"
	newsha=$(sha "$tarball")
	printf '%s %s %s %s\n' "$name" "$gitlink" "$newsha" "$count" >> "$newlock"
	if [ "$newsha" = "$oldsha" ] && [ "$count" = "$oldcount" ]; then
		echo "OK $name ($count files)"
	else
		echo "REGEN $name ($oldcount -> $count files, archive $oldsha -> $newsha)"
	fi
done < "$LOCK"

if [ "$CHECK" = 0 ] && ! cmp -s "$newlock" "$LOCK"; then
	cp "$newlock" "$LOCK" && echo "lock updated: $LOCK"
	# keep the archive dir's own checksum list in step with the lock
	: > "$SNAP/SHA256SUMS"
	grep -v '^#' "$LOCK" | awk 'NF{print $1" "$3}' | while read -r n s; do
		[ -f "$SNAP/$n.tar" ] && printf 'SHA256 (%s.tar) = %s\n' "$n" "$s" >> "$SNAP/SHA256SUMS"
	done
	echo "checksums updated: $SNAP/SHA256SUMS"
fi
exit $rc
