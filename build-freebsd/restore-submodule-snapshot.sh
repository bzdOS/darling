#!/bin/sh
# restore-submodule-snapshot.sh - restore snapshot-only submodules (see submodule-snapshots.lock).
# For each lock entry: if the submodule directory is empty or its content differs from <name>.files.sha256,
# verify the archive sha256 against the lock and unpack it (overwriting stale content, preserving .git);
# if content already matches, only report OK. Env: SUBMODULE_SNAPSHOT_DIR (directory holding
# <name>.tar, needed only when a submodule is empty), QUIET=1 (no OK lines), DARLING_SRC_DIR, PATCH_EXT_DIR.
# Positional arguments are submodule names: with none every lock record is walked, with names only
# the matching records (and nested paths under them) are repaired/unpacked/reset. Exit 1 on any mismatch/error.
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
BF="$SRC/build-freebsd"
EXT="${PATCH_EXT_DIR:-$SRC/src/external}"
LOCK="$BF/submodule-snapshots.lock"
# positional filter: empty = every lock record, otherwise only the named records
FILTER_NAMES=""
# local mirror source for gitdir repair (file transport); override for tests
SUBMODULE_MIRROR_SRC="${SUBMODULE_MIRROR_SRC:-}"

# non-interactive git/ssh: gate runs must never block on tty prompts or network auth
export GIT_TERMINAL_PROMPT=0
GIT_SSH_COMMAND="${GIT_SSH_COMMAND:-ssh -o BatchMode=yes -o ConnectTimeout=15 -o StrictHostKeyChecking=yes}"
export GIT_SSH_COMMAND
sha256_file() { if command -v sha256 >/dev/null 2>&1; then sha256 -q "$1"; else sha256sum "$1" | awk '{print $1}'; fi; }
sha256_stdin() { if command -v sha256 >/dev/null 2>&1; then sha256 -q; else sha256sum | awk '{print $1}'; fi; }
sha() { if [ -L "$1" ]; then printf 'L:%s' "$(readlink "$1")" | sha256_stdin; else sha256_file "$1"; fi; }

# gitdir_repair: ensure each gitlink submodule has a working gitdir (idempotent).
# A slot clone can leave .git files pointing at non-existent .git/modules/* or empty dirs.
# Uses local mirrors under SUBMODULE_MIRROR_SRC when available; falls back to normal init.
# Recursively repairs nested submodules by reading .gitmodules in each submodule.
gitdir_repair() {
	repair_recursive() {
		local root="$1" modules_file="$2" prefix="$3"
		[ -f "$modules_file" ] || return 0
		git -C "$root" config --file "$modules_file" --get-regexp path 2>/dev/null | awk '{print $2}' | while IFS= read -r p; do
			[ -n "$p" ] || continue
			local full_path="$prefix$p"
			name_selected "${full_path%%/*}" || continue
			local gitfile="$root/$p/.git"
			local need=0
			if [ ! -e "$gitfile" ]; then
				need=1
			elif [ -f "$gitfile" ]; then
				local gd=$(sed -n 's/^gitdir: //p' "$gitfile" | head -1)
				local abs
				case "$gd" in
					/*) abs="$gd" ;;
					*) abs="$root/$p/$gd" ;;
				esac
				if [ ! -d "$abs" ]; then
					need=1
				elif [ ! -e "$abs/HEAD" ]; then
					need=1
				fi
			fi
			# also broken when gitdir exists but checkout cannot resolve its HEAD/objects
			if [ "$need" = "0" ] && [ -e "$gitfile" ]; then
				if ! git -C "$root/$p" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
					need=1
				fi
			fi
			[ "$need" = "1" ] || continue
			# For nested submodules, operate from the parent submodule
			if [ "$root" = "$SRC" ]; then
				# Root-level submodule: use main repo
				local rel_path="src/external/$full_path"
				if [ -d "$SUBMODULE_MIRROR_SRC/.git/modules/$rel_path" ]; then
					mkdir -p "$(dirname "$SRC/.git/modules/$rel_path")"
					if [ ! -d "$SRC/.git/modules/$rel_path" ] || [ ! -e "$SRC/.git/modules/$rel_path/HEAD" ]; then
						rm -rf "$SRC/.git/modules/$rel_path" 2>/dev/null || true
						cp -R "$SUBMODULE_MIRROR_SRC/.git/modules/$rel_path" "$SRC/.git/modules/$rel_path" 2>/dev/null || true
					fi
					git -C "$SRC" -c protocol.file.allow=always submodule update --init -- "$rel_path" >/dev/null 2>&1 || true
				fi
				if [ -f "$gitfile" ]; then
					local gd=$(sed -n 's/^gitdir: //p' "$gitfile" | head -1)
					local abs
					case "$gd" in /*) abs="$gd" ;; *) abs="$root/$p/$gd" ;; esac
					if [ ! -d "$abs" ] || [ ! -e "$abs/HEAD" ] || ! git -C "$root/$p" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
						git -C "$SRC" -c protocol.file.allow=always submodule update --init -- "$rel_path" >/dev/null 2>&1 || true
					fi
				else
					git -C "$SRC" -c protocol.file.allow=always submodule update --init -- "$rel_path" >/dev/null 2>&1 || true
				fi
			else
				# Nested submodule: operate from parent submodule
				local parent_rel=$(echo "$root" | sed "s|^$SRC/src/external/||")
				# Ensure parent is initialized
				if ! git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
					continue
				fi
				# Copy mirror gitdir for nested submodule if available
				local nested_rel_path="$parent_rel/modules/$p"
				if [ -d "$SUBMODULE_MIRROR_SRC/.git/modules/$nested_rel_path" ]; then
					mkdir -p "$(dirname "$root/.git/modules/$p")"
					if [ ! -d "$root/.git/modules/$p" ] || [ ! -e "$root/.git/modules/$p/HEAD" ]; then
						rm -rf "$root/.git/modules/$p" 2>/dev/null || true
						cp -R "$SUBMODULE_MIRROR_SRC/.git/modules/$nested_rel_path" "$root/.git/modules/$p" 2>/dev/null || true
					fi
				fi
				git -C "$root" -c protocol.file.allow=always submodule update --init -- "$p" >/dev/null 2>&1 || true
			fi
			# report but do not hard-fail: some submodules may be intentionally absent in minimal slots
			if [ -f "$gitfile" ]; then
				local gd=$(sed -n 's/^gitdir: //p' "$gitfile" | head -1)
				local abs
				case "$gd" in /*) abs="$gd" ;; *) abs="$root/$p/$gd" ;; esac
				if [ -d "$abs" ] && { [ -f "$abs/HEAD" ] || [ -f "$abs/.git/HEAD" ]; }; then
					[ -n "$QUIET" ] || echo "OK gitdir $full_path"
				else
					echo "WARN gitdir $full_path (missing/empty after init)"
				fi
			else
				echo "WARN gitdir $full_path (no .git file)"
			fi
			# recurse into nested .gitmodules
			if [ -f "$root/$p/.gitmodules" ]; then
				repair_recursive "$root/$p" "$root/$p/.gitmodules" "$full_path/"
			fi
		done
	}
	repair_recursive "$SRC" "$SRC/.gitmodules" ""
}

# guard: fail early when gitlinks point to missing/empty gitdirs (prevents silent build rot)
# Recursively checks nested submodules.
submodule_gitdir_guard() {
	guard_recursive() {
		local root="$1" modules_file="$2" prefix="$3"
		[ -f "$modules_file" ] || return 0
		local bad=0
		local paths=$(git -C "$root" config --file "$modules_file" --get-regexp path 2>/dev/null | awk '{print $2}')
		for p in $paths; do
			[ -n "$p" ] || continue
			local full_path="$prefix$p"
			local gitfile="$root/$p/.git"
			[ -f "$gitfile" ] || continue
			local gd=$(sed -n 's/^gitdir: //p' "$gitfile" | head -1)
			local abs
			case "$gd" in /*) abs="$gd" ;; *) abs="$root/$p/$gd" ;; esac
			if [ ! -d "$abs" ] || [ ! -e "$abs/HEAD" ] || ! git -C "$root/$p" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
				echo "FAIL gitdir $full_path (missing/empty/broken)"
				bad=1
			fi
			# recurse into nested .gitmodules
			if [ -f "$root/$p/.gitmodules" ]; then
				guard_recursive "$root/$p" "$root/$p/.gitmodules" "$full_path/" || bad=1
			fi
		done
		return $bad
	}
	guard_recursive "$SRC" "$SRC/.gitmodules" ""
}

tree_sums() { # prints "<sha256> <path>" sorted for all files of dir $1 (without .git)
	( cd "$1" && find . -path ./.git -prune -o \( -type f -o -type l \) -print | LC_ALL=C sort | sed 's|^\./||' | while IFS= read -r f; do
		printf '%s %s\n' "$(sha "$f")" "$f"; done )
}

# START_TREE_SUMS_CHECK
tree_sums_check() { # $1=dir, $2=manifest; one measurement: 0 if the tree matches the manifest
	local d="$1" m="$2"
	local paths tree_filtered
	paths=$(mktemp) || return 1
	tree_filtered=$(mktemp) || { rm -f "$paths"; return 1; }
	awk '{print $2}' "$m" | LC_ALL=C sort > "$paths"
	tree_sums "$d" | while IFS=' ' read -r s f; do
		grep -qxF "$f" "$paths" && printf '%s %s\n' "$s" "$f"
	done > "$tree_filtered"
	cmp -s "$tree_filtered" "$m"
	local rc=$?
	rm -f "$paths" "$tree_filtered"
	return $rc
}
# END_TREE_SUMS_CHECK

# START_TREE_SUMS_DIAG
tree_sums_diag() { # $1=dir, $2=manifest; print the first diverging pair and the first missing manifest path
	local d="$1" m="$2"
	local t
	t=$(mktemp) || return 1
	tree_sums "$d" > "$t" || { rm -f "$t"; return 1; }
	awk '
		NR==FNR { msha[$2]=$1; mpath[++n]=$2; next }
		{ tsha[$2]=$1 }
		END {
			sdiff=""
			smiss=""
			for (i=1; i<=n; i++) {
				p=mpath[i]
				if (sdiff=="" && (p in tsha) && tsha[p] != msha[p]) sdiff=p
				if (smiss=="" && !(p in tsha)) smiss=p
			}
			if (sdiff != "") print "SUM-MISMATCH " sdiff " (tree " tsha[sdiff] " != manifest " msha[sdiff] ")"
			if (smiss != "") print "MISSING " smiss
		}
	' "$m" "$t"
	local rc=$?
	rm -f "$t"
	return $rc
}
# END_TREE_SUMS_DIAG

# START_TREE_SUMS_OK
tree_sums_ok() { # $1=dir, $2=manifest file; returns 0 if every manifest path matches the tree
	local d="$1" m="$2"
	if tree_sums_check "$d" "$m"; then
		return 0
	fi
	# one repeat measurement: a skipped per-file sum under load can be transient
	if tree_sums_check "$d" "$m"; then
		return 0
	fi
	# still not matching: name the first diverging pair and the first missing path
	tree_sums_diag "$d" "$m"
	return 1
}
# END_TREE_SUMS_OK

# START_RESTORE_NAME_FILTER
# name_selected NAME: 0 when NAME is one of the positional names, or when no name was
# given. An unselected record is never unpacked, reset or reported.
name_selected() {
	[ -z "$FILTER_NAMES" ] && return 0
	case " $FILTER_NAMES " in
	*" $1 "*) return 0 ;;
	esac
	return 1
}
# END_RESTORE_NAME_FILTER

# START_RESTORE_DRIFT_GUARD
# dirty_tracked DIR: 0 when DIR has uncommitted changes to tracked files. Untracked glue
# ('??' lines) is not drift: it never enters a commit and must not block a restore.
dirty_tracked() {
	local out
	out=$(git -C "$1" status --porcelain 2>/dev/null) || return 1
	[ -n "$(printf '%s\n' "$out" | grep -v '^??')" ] || return 1
	return 0
}

# drift_signature DIR: a sha256 over the tracked edits of DIR (porcelain status without
# untracked glue, plus the full diff against HEAD). The same edits twice give the same
# signature, so the older archive still holds what a new one would hold. Glue is excluded
# on purpose, same rule as dirty_tracked above. Nonzero when git cannot report the state:
# no signature, no dedup (the caller then writes a plain archive).
drift_signature() {
	local st df
	st=$(git -C "$1" status --porcelain 2>/dev/null) || return 1
	df=$(git -C "$1" diff HEAD 2>/dev/null) || return 1
	{ printf '%s\n' "$st" | grep -v '^??'; printf '%s' "$df"; } | sha256_stdin
}

# drift_backup NAME DIR BDIR: keep the uncommitted content of DIR before a snapshot
# overwrite. The archive is read back and compared file by file before it is trusted;
# <name>.tar.drift-bak is the first name, a timestamped one when it is already taken.
# A verified archive records its tracked-edit signature in a sidecar <archive>.sig. A
# later call whose signature matches an existing sidecar prints that archive and writes
# nothing: one edit history is one archive, where every restore of an unchanged tree used
# to add another full tar until submodule-snapshots grew past the keep-one ceiling.
# After a new archive only the newest archive and its .sig are kept for the name.
# Prints the archive path and returns 0 when a verified backup is in place, 1 when the
# archive could not be written or verified (the caller must then refuse the overwrite).
drift_backup() {
	local name="$1" d="$2" bdir="$3" arc chk f prev sig
	mkdir -p "$bdir" || return 1
	sig=$(drift_signature "$d")
	for prev in "$bdir/$name.tar.drift-bak" "$bdir/$name.tar.drift-bak".*; do
		case "$prev" in *.sig) continue ;; esac
		[ -f "$prev" ] && [ -f "$prev.sig" ] || continue
		if [ -n "$sig" ] && [ "$(cat "$prev.sig" 2>/dev/null)" = "$sig" ]; then
			printf '%s\n' "$prev"
			return 0
		fi
	done
	arc="$bdir/$name.tar.drift-bak"
	[ -e "$arc" ] && arc="$arc.$(date -u +%Y%m%dT%H%M%SZ)"
	chk=$(mktemp -d) || return 1
	if ! tar -cf "$arc" -C "$d" --exclude ./.git . 2>/dev/null || ! tar -xf "$arc" -C "$chk" 2>/dev/null; then
		rm -rf "$chk"; rm -f "$arc"; return 1
	fi
	if ! ( cd "$chk" && find . -path ./.git -prune -o \( -type f -o -type l \) -print ) | while IFS= read -r f; do
		# -h compares a tracked symlink by its target string instead of following
		# it: plain cmp dereferenced e.g. duct-tape/pthread/kern -> . into a
		# directory, failed with "Is a directory" and the verified backup was
		# thrown away as DRIFT-BACKUP-MISMATCH -> RESTORE-FAIL on any tree where
		# patches are applied. Measured on FreeBSD cmp: -h present, same target 0,
		# other target 1, symlink vs regular file 2 (still a mismatch).
		cmp -sh "$chk/$f" "$d/$f" || { echo "DRIFT-BACKUP-MISMATCH $name $f" >&2; exit 1; }
	done; then
		rm -rf "$chk"; rm -f "$arc"; return 1
	fi
	rm -rf "$chk"
	if [ -n "$sig" ]; then
		# the sidecar exists only for a verified archive: a mismatch leaves no trace
		printf '%s\n' "$sig" > "$arc.sig" || { rm -f "$arc"; return 1; }
	fi
	# one archive per name: a new verified archive replaces every older one (with its .sig)
	for old in "$bdir/$name.tar.drift-bak" "$bdir/$name.tar.drift-bak".*; do
		case "$old" in *.sig) continue ;; esac
		[ "$old" = "$arc" ] && continue
		[ -e "$old" ] || continue
		rm -f "$old" "$old.sig"
	done
	printf '%s\n' "$arc"
	return 0
}
# END_RESTORE_DRIFT_GUARD

# START_RESTORE_READABLE_PRECHECK
# submodule_readable_precheck: refuse BEFORE any modification when a locked or
# patched submodule directory exists but cannot be read. The restore used to start,
# modify some images and only then hit the unreadable one (measured 15.12: objc4
# root:wheel 700 -> FAIL/RESTORE-FAIL after other work), leaving the tree half
# restored. An honest refusal changes nothing, so the tree stays as it was.
# returns 0 when every selected submodule is readable (or absent), 1 with a
# "REFUSE ..." line otherwise.
submodule_readable_precheck() {
	local names name d bad=""
	names=$(awk '!/^#/ && NF {print $1}' "$LOCK" 2>/dev/null)
	if [ -f "$BF/patches/series" ]; then
		names="$names $(grep -v '^#' "$BF/patches/series" | awk '$1 != "../.." {print $1}')"
	fi
	for name in $(printf '%s\n' $names | sort -u); do
		name_selected "$name" || continue
		d="$EXT/$name"
		[ -e "$d" ] || continue
		if [ ! -r "$d" ] || [ ! -x "$d" ]; then
			bad="$bad $name($(ls -ld "$d" 2>/dev/null | awk '{print $1" "$3":"$4}'))"
		fi
	done
	if [ -n "$bad" ]; then
		echo "REFUSE unreadable submodule:$bad -- restore not started, tree unchanged"
		return 1
	fi
	return 0
}
# END_RESTORE_READABLE_PRECHECK

# START_RESTORE_ARCHIVE_PRECHECK
# snapshot_archive_precheck: refuse BEFORE any modification when the snapshot
# archive of a record restore would unpack does not match the lock's sha256.
# The archive was checked only at the unpack point, after gitdir repair and
# after earlier records were already overwritten, and a mismatch only warned
# (then fell back to a git reset or FAILed far from the cause): a stale cache
# failed a whole layer build that was not the branch's fault. An honest
# refusal changes nothing, so the tree stays as it was. Also decides
# needs_restore once per record; restore_snapshots reuses NEEDS_RESTORE
# instead of walking every tree a second time. The gitlink is read from the
# superproject (source of truth); the lock's gitlink column is not authoritative.
# returns 0 when every selected stale record has a matching archive (or no
# archive dir/tar), 1 with a "REFUSE ..." line otherwise.
snapshot_archive_precheck() {
	local name lock_gitlink gitlink asha nfiles d a tarsha
	NEEDS_RESTORE=""
	[ -f "$LOCK" ] || return 0
	while read -r name lock_gitlink asha nfiles; do
		case "$name" in ''|'#'*) continue ;; esac
		name_selected "$name" || continue
		# source of truth for the gitlink is the superproject, not the lock record
		gitlink=$(git -C "$SRC" ls-tree HEAD -- "src/external/$name" 2>/dev/null | awk '{print $3}')
		[ -n "$gitlink" ] || gitlink="$lock_gitlink"
		d="$EXT/$name"
		if [ -d "$d" ] && [ -n "$(find "$d" -mindepth 1 -maxdepth 1 ! -name .git | head -1)" ] \
			&& tree_sums_ok "$d" "$BF/$name.files.sha256"; then
			continue
		fi
		if [ -n "${SUBMODULE_SNAPSHOT_DIR:-}" ]; then
			a="$SUBMODULE_SNAPSHOT_DIR/$name.tar"
			if [ -f "$a" ]; then
				tarsha=$(sha "$a")
				if [ "$tarsha" != "$asha" ]; then
					echo "REFUSE stale snapshot archive $name: lock $asha != $tarsha ($a) — regenerate with gen-submodule-snapshots.sh"
					return 1
				fi
			fi
		fi
		NEEDS_RESTORE="$NEEDS_RESTORE $name"
	done < "$LOCK"
	return 0
}
# END_RESTORE_ARCHIVE_PRECHECK

# restore_nested_submodules: recursively restore nested submodules (gitdir repair + reset to pinned commit)
# No snapshot archives for nested submodules - only git reset to the recorded gitlink.
restore_nested_submodules() {
	local root="$1" modules_file="$2" prefix="$3"
	[ -f "$modules_file" ] || return 0
	git -C "$root" config --file "$modules_file" --get-regexp path 2>/dev/null | awk '{print $2}' | while IFS= read -r p; do
		[ -n "$p" ] || continue
		local full_path="$prefix$p"
		name_selected "${full_path%%/*}" || continue
		local sub_dir="$root/$p"
		# Get the pinned gitlink for this submodule from the parent's git.
		# submodule status reads the child gitdir, so it prints nothing when that
		# gitdir is exactly what is broken: fall back to the parent's index/HEAD.
		local gitlink=$(git -C "$root" submodule status "$p" 2>/dev/null | awk '{print $1}' | sed 's/^[+-]//')
		if [ -z "$gitlink" ]; then
			gitlink=$(git -C "$root" ls-tree HEAD -- "$p" 2>/dev/null | awk '{print $3}')
		fi
		[ -n "$gitlink" ] || { echo "WARN nested $full_path (no gitlink found)"; continue; }
		# Ensure parent submodule is initialized
		if ! git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
			echo "WARN nested $full_path (parent not initialized)"
			continue
		fi
		# Initialize nested submodule from parent
		if [ ! -d "$sub_dir/.git" ] || ! git -C "$sub_dir" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
			# A .git file pointing at an existing but empty gitdir (no HEAD) counts as
			# initialized for submodule update, so it never repairs it: drop the gitdir first.
			if [ -f "$sub_dir/.git" ]; then
				local _gd=$(sed -n 's/^gitdir: //p' "$sub_dir/.git" | head -1)
				local _abs
				case "$_gd" in /*) _abs="$_gd" ;; *) _abs="$sub_dir/$_gd" ;; esac
				if [ -n "$_abs" ] && { [ ! -d "$_abs" ] || [ ! -e "$_abs/HEAD" ]; }; then
				# Recreate HEAD in place instead of deleting the (possibly populated) gitdir,
				# so existing objects are preserved and the submodule can be repaired.
				if [ -d "$_abs" ]; then
					git init -q "$_abs" >/dev/null 2>&1 || true
					echo "REINITED nested $full_path gitdir $_abs"
				else
					echo "DROPPED nested $full_path empty gitdir $_abs"
				fi
			fi
			fi
			# Try to copy mirror gitdir for nested submodule
			local parent_rel=$(echo "$root" | sed "s|^$SRC/src/external/||")
			local nested_rel_path="$parent_rel/modules/$p"
			if [ -d "$SUBMODULE_MIRROR_SRC/.git/modules/$nested_rel_path" ]; then
				mkdir -p "$(dirname "$root/.git/modules/$p")"
				if [ ! -e "$root/.git/modules/$p/HEAD" ]; then
					rm -rf "$root/.git/modules/$p" 2>/dev/null || true
					cp -R "$SUBMODULE_MIRROR_SRC/.git/modules/$nested_rel_path" "$root/.git/modules/$p" 2>/dev/null || true
				fi
			fi
			git -C "$root" -c protocol.file.allow=always submodule update --init --force -- "$p" >/dev/null 2>&1 || true
			# submodule update clones from the upstream URL and does nothing when the
			# parent already holds the commit: link a local gitdir to the parent store.
			if ! git -C "$sub_dir" rev-parse --is-inside-work-tree >/dev/null 2>&1 && [ -n "$gitlink" ] \
				&& git -C "$root" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1; then
				local _pbase=$(git -C "$root" rev-parse --absolute-git-dir)/modules/$p
				# Only link to an already-populated gitdir; never create an empty one.
				if [ -d "$_pbase/objects" ] && [ -n "$(ls -A "$_pbase/objects" 2>/dev/null)" ]; then
					rm -f "$sub_dir/.git" 2>/dev/null || true
					printf 'gitdir: %s\n' "$_pbase" > "$sub_dir/.git"
					git -C "$_pbase" config core.worktree "$sub_dir" 2>/dev/null || true
					echo "LINKED nested $full_path gitdir $_pbase (parent holds $gitlink)"
				fi
			fi
			if git -C "$sub_dir" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
				echo "REPAIRED nested $full_path gitdir"
			fi
		fi
		# Reset to pinned commit
		if git -C "$sub_dir" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
			if ! git -C "$sub_dir" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1; then
				git -C "$root" -c protocol.file.allow=always submodule update --init --force -- "$p" >/dev/null 2>&1 || true
				if ! git -C "$sub_dir" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1; then
					if [ -z "${SUBMODULE_MIRROR_SRC:-}" ]; then
						[ -n "${_SUBMOD_NET_SKIP_REPORTED:-}" ] || { echo "no submodule mirror set, network fetch skipped"; _SUBMOD_NET_SKIP_REPORTED=1; }
					else
						for _gsrc in "${SUBMODULE_MIRROR_SRC}/.git/modules/$nested_rel_path" "$(git -C "$sub_dir" config --get remote.origin.url 2>/dev/null)"; do
							[ -n "$_gsrc" ] || continue
							timeout 90 git -C "$sub_dir" -c protocol.file.allow=always fetch -q --no-tags "$_gsrc" "$gitlink" >/dev/null 2>&1 || continue
							git -C "$sub_dir" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1 && break
						done
					fi
				fi
			fi
			git -C "$sub_dir" reset --hard "$gitlink" >/dev/null 2>&1 || true
			git -C "$sub_dir" checkout -f "$gitlink" >/dev/null 2>&1 || true
			if git -C "$sub_dir" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1 && [ "$(git -C "$sub_dir" rev-parse HEAD 2>/dev/null)" = "$gitlink" ]; then
				[ -n "$QUIET" ] || echo "GIT-RESET nested $full_path to gitlink $gitlink (content restored from git/mirror, no valid tar)"
			fi
		fi
		# Recurse into nested .gitmodules
		if [ -f "$sub_dir/.gitmodules" ]; then
			restore_nested_submodules "$sub_dir" "$sub_dir/.gitmodules" "$full_path/"
		fi
	done
}

# Main restore function (can be called separately)
restore_snapshots() {
	FILTER_NAMES="$*"
	rc=0
	# refuse before touching anything when a submodule we would restore is unreadable
	submodule_readable_precheck || return 1
	# ... or when its snapshot archive no longer matches the lock. This also decides
	# needs_restore once, before gitdir repair; the loop below reuses the result.
	snapshot_archive_precheck || return 1
	# Run gitdir repair before snapshot restore (idempotent)
	gitdir_repair
	submodule_gitdir_guard || rc=1

	# Collect submodule names that have patches in the series (exclude ../.. which is main repo)
	PATCHED_SUBMODULES=""
	if [ -f "$BF/patches/series" ]; then
		PATCHED_SUBMODULES=$(grep -v '^#' "$BF/patches/series" | awk '$1 != "../.." {print $1}' | sort -u | tr '\n' ' ')
	fi

	while read -r name lock_gitlink asha nfiles; do
	case "$name" in ''|'#'*) continue ;; esac
	name_selected "$name" || continue
	# source of truth for the gitlink is the superproject, not the lock record
	gitlink=$(git -C "$SRC" ls-tree HEAD -- "src/external/$name" 2>/dev/null | awk '{print $3}')
	[ -n "$gitlink" ] || gitlink="$lock_gitlink"
	d="$EXT/$name"
	[ -d "$d" ] || mkdir -p "$d" || { echo "FAIL $name (cannot create $d)"; rc=1; continue; }
	# START_RESTORE_NEEDS_REUSE
	# needs_restore was decided by snapshot_archive_precheck before gitdir repair
	# (it also refused a stale archive already); reuse it instead of walking the
	# tree a second time.
	needs_restore=0
	case " $NEEDS_RESTORE " in *" $name "*) needs_restore=1 ;; esac
	# END_RESTORE_NEEDS_REUSE
	if [ "$needs_restore" = "1" ]; then
		restored=0
		# 1) Preferred: verified offline snapshot tar (original restore path)
		if [ -n "$SUBMODULE_SNAPSHOT_DIR" ]; then
			a="$SUBMODULE_SNAPSHOT_DIR/$name.tar"
			if [ -f "$a" ] && [ "$(sha "$a")" = "$asha" ]; then
				# Drift guard: never overwrite uncommitted tracked work silently. A dirty
				# lock submodule gets a verified drift backup first; no backup, no overwrite.
				if dirty_tracked "$d"; then
					dbak=$(drift_backup "$name" "$d" "${SUBMODULE_DRIFT_BAK_DIR:-$SUBMODULE_SNAPSHOT_DIR}")
					if [ -n "$dbak" ]; then
						echo "WARN $name (dirty tracked work; backed up to $dbak before snapshot restore)"
					else
						echo "RESTORE-FAIL $name (dirty tracked work; drift backup failed, snapshot NOT unpacked)"
						rc=1
						continue
					fi
				fi
				# Overwrite stale content, preserving .git
				find "$d" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
				if tar -xf "$a" -C "$d" 2>/dev/null; then
					echo "RESTORED $name ($nfiles files, gitlink $gitlink)"
					restored=1
				else
					echo "WARN $name (tar unpack failed; falling back to git reset)"
				fi
			else
				[ -f "$a" ] && echo "WARN $name (archive sha256 differs from lock; falling back to git reset)"
			fi
		fi
		# 2) No usable tar: reset stale/patched worktree content from git to the recorded
		#    gitlink, using local objects or the file-transport mirror (same sources as gitdir_repair)
		#    Skip git reset for submodules that have patches - they need the tar archive
		#    because the manifest expects patched content, not the bare gitlink.
		if [ "$restored" = "0" ]; then
			case " $PATCHED_SUBMODULES " in *" $name "*)
				echo "WARN $name (has patches, requires valid snapshot tar; skipping git reset fallback)"
				;;
			*)
				gr_relp="src/external/$name"
				if ! git -C "$d" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
					if [ -n "$SUBMODULE_MIRROR_SRC" ] && [ -d "$SUBMODULE_MIRROR_SRC/.git/modules/$gr_relp" ]; then
						mkdir -p "$(dirname "$SRC/.git/modules/$gr_relp")"
						if [ ! -e "$SRC/.git/modules/$gr_relp/HEAD" ]; then
							rm -rf "$SRC/.git/modules/$gr_relp" 2>/dev/null || true
							cp -R "$SUBMODULE_MIRROR_SRC/.git/modules/$gr_relp" "$SRC/.git/modules/$gr_relp" 2>/dev/null || true
						fi
					fi
					git -C "$SRC" -c protocol.file.allow=always submodule update --init --force -- "$gr_relp" >/dev/null 2>&1 || true
				fi
				if git -C "$d" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
					if ! git -C "$d" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1; then
						git -C "$SRC" -c protocol.file.allow=always submodule update --init --force -- "$gr_relp" >/dev/null 2>&1 || true
						# Still absent: fetch the pinned sha straight from the mirror (or the
						# submodule's upstream) into its own object base, so the reset below has a tree
						if ! git -C "$d" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1; then
							if [ -z "${SUBMODULE_MIRROR_SRC:-}" ]; then
								[ -n "${_SUBMOD_NET_SKIP_REPORTED:-}" ] || { echo "no submodule mirror set, network fetch skipped"; _SUBMOD_NET_SKIP_REPORTED=1; }
							else
								for _gsrc in "${SUBMODULE_MIRROR_SRC}/.git/modules/$gr_relp" "$(git -C "$d" config --get remote.origin.url 2>/dev/null)"; do
									[ -n "$_gsrc" ] || continue
									timeout 90 git -C "$d" -c protocol.file.allow=always fetch -q --no-tags "$_gsrc" "$gitlink" >/dev/null 2>&1 || continue
									git -C "$d" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1 && break
								done
							fi
						fi
					fi
					# Discard stale/patched tracked content and materialize the recorded gitlink
					# Drift guard on this path too: a reset --hard throws uncommitted work away.
					if dirty_tracked "$d"; then
						dbak=$(drift_backup "$name" "$d" "${SUBMODULE_DRIFT_BAK_DIR:-$SUBMODULE_SNAPSHOT_DIR}")
						if [ -n "$dbak" ]; then
							echo "WARN $name (dirty tracked work; backed up to $dbak before git reset)"
						else
							echo "RESTORE-FAIL $name (dirty tracked work; drift backup failed, git reset NOT run)"
							rc=1
							continue
						fi
					fi
					git -C "$d" reset --hard "$gitlink" >/dev/null 2>&1 || true
					git -C "$d" checkout -f "$gitlink" >/dev/null 2>&1 || true
					if git -C "$d" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1 && [ "$(git -C "$d" rev-parse HEAD 2>/dev/null)" = "$gitlink" ]; then
						echo "GIT-RESET $name to gitlink $gitlink (content restored from git/mirror, no valid tar)"
						restored=1
					fi
				fi
				;;
		esac
		fi
		# 3) Terminal failure only when neither a valid tar nor git objects can restore content;
		#    The original FAIL string is preserved for the empty-snapshot/unavailable-objects negative test
		if [ "$restored" = "0" ]; then
			echo "FAIL $name (submodule is empty/stale: set SUBMODULE_SNAPSHOT_DIR to the snapshot directory)"
			rc=1
			continue
		fi
	fi
	if tree_sums_ok "$d" "$BF/$name.files.sha256"; then [ -n "$QUIET" ] || echo "OK $name"; else echo "DIFF $name (tree differs from $name.files.sha256; nothing touched)"; rc=1; fi
	done < "$LOCK"

	# Restore nested submodules (third-party, no snapshot archives)
	restore_nested_submodules "$SRC" "$SRC/.gitmodules" ""

	return $rc
}

# If not sourced, run the main restore
case "${0##*/}" in
	restore-submodule-snapshot.sh)
		restore_snapshots "$@"
		exit $?
		;;
esac