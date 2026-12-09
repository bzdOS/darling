#!/bin/sh
# restore-submodule-snapshot.sh - restore snapshot-only submodules (see submodule-snapshots.lock).
# For each lock entry: if the submodule directory is empty or its content differs from <name>.files.sha256,
# verify the archive sha256 against the lock and unpack it (overwriting stale content, preserving .git);
# if content already matches, only report OK. Env: SUBMODULE_SNAPSHOT_DIR (directory holding
# <name>.tar, needed only when a submodule is empty), QUIET=1 (no OK lines), DARLING_SRC_DIR, PATCH_EXT_DIR. Exit 1 on any mismatch/error.
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
BF="$SRC/build-freebsd"
EXT="${PATCH_EXT_DIR:-$SRC/src/external}"
LOCK="$BF/submodule-snapshots.lock"
# local mirror source for gitdir repair (file transport); override for tests
SUBMODULE_MIRROR_SRC="${SUBMODULE_MIRROR_SRC:-${DARLING_MIRROR_SRC:-}}"
sha256_file() { if command -v sha256 >/dev/null 2>&1; then sha256 -q "$1"; else sha256sum "$1" | awk '{print $1}'; fi; }
sha256_stdin() { if command -v sha256 >/dev/null 2>&1; then sha256 -q; else sha256sum | awk '{print $1}'; fi; }
sha() { if [ -L "$1" ]; then printf 'L:%s' "$(readlink "$1")" | sha256_stdin; else sha256_file "$1"; fi; }

# gitdir_repair: ensure each gitlink submodule has a working gitdir (idempotent).
# A slot clone can leave .git files pointing at non-existent .git/modules/* or empty dirs.
# Uses local mirrors under SUBMODULE_MIRROR_SRC when available; falls back to normal init.
gitdir_repair() {
	[ -f "$SRC/.gitmodules" ] || return 0
	git -C "$SRC" config --file .gitmodules --get-regexp path 2>/dev/null | awk '{print $2}' | while IFS= read -r p; do
		[ -n "$p" ] || continue
		gitfile="$SRC/$p/.git"
		need=0
		if [ ! -e "$gitfile" ]; then
			need=1
		elif [ -f "$gitfile" ]; then
			gd=$(sed -n 's/^gitdir: //p' "$gitfile" | head -1)
			case "$gd" in
				/*) abs="$gd" ;;
				*) abs="$SRC/$p/$gd" ;;
				esac
			if [ ! -d "$abs" ]; then
				need=1
			elif [ ! -e "$abs/HEAD" ]; then
				need=1
			fi
		fi
		# also broken when gitdir exists but checkout cannot resolve its HEAD/objects
		if [ "$need" = "0" ] && [ -e "$gitfile" ]; then
			if ! git -C "$SRC/$p" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
				need=1
			fi
		fi
		[ "$need" = "1" ] || continue
		# prefer local mirror objects (file transport) to avoid network / broken relative urls
		if [ -d "$SUBMODULE_MIRROR_SRC/.git/modules/$p" ]; then
			mkdir -p "$(dirname "$SRC/.git/modules/$p")"
			# replace missing/empty/broken gitdir from mirror
			if [ ! -d "$SRC/.git/modules/$p" ] || [ ! -e "$SRC/.git/modules/$p/HEAD" ]; then
				rm -rf "$SRC/.git/modules/$p" 2>/dev/null || true
				cp -R "$SUBMODULE_MIRROR_SRC/.git/modules/$p" "$SRC/.git/modules/$p" 2>/dev/null || true
			fi
			git -C "$SRC" -c protocol.file.allow=always submodule update --init -- "$p" >/dev/null 2>&1 || true
		fi
		# fallback: plain init (may use configured url; file proto allowed for local mirrors)
		if [ -f "$gitfile" ]; then
			gd=$(sed -n 's/^gitdir: //p' "$gitfile" | head -1)
			case "$gd" in /*) abs="$gd" ;; *) abs="$SRC/$p/$gd" ;; esac
			if [ ! -d "$abs" ] || [ ! -e "$abs/HEAD" ] || ! git -C "$SRC/$p" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
				git -C "$SRC" -c protocol.file.allow=always submodule update --init -- "$p" >/dev/null 2>&1 || true
			fi
		else
			git -C "$SRC" -c protocol.file.allow=always submodule update --init -- "$p" >/dev/null 2>&1 || true
		fi
		# report but do not hard-fail: some submodules may be intentionally absent in minimal slots
		if [ -f "$gitfile" ]; then
			gd=$(sed -n 's/^gitdir: //p' "$gitfile" | head -1)
			case "$gd" in /*) abs="$gd" ;; *) abs="$SRC/$p/$gd" ;; esac
			if [ -d "$abs" ] && { [ -f "$abs/HEAD" ] || [ -f "$abs/.git/HEAD" ]; }; then
				[ -n "$QUIET" ] || echo "OK gitdir $p"
			else
				echo "WARN gitdir $p (missing/empty after init)"
			fi
		else
			echo "WARN gitdir $p (no .git file)"
		fi
	done
}

# guard: fail early when gitlinks point to missing/empty gitdirs (prevents silent build rot)
submodule_gitdir_guard() {
	[ -f "$SRC/.gitmodules" ] || return 0
	bad=0
	paths=$(git -C "$SRC" config --file .gitmodules --get-regexp path 2>/dev/null | awk '{print $2}')
	for p in $paths; do
		[ -n "$p" ] || continue
		gitfile="$SRC/$p/.git"
		[ -f "$gitfile" ] || continue
		gd=$(sed -n 's/^gitdir: //p' "$gitfile" | head -1)
		case "$gd" in /*) abs="$gd" ;; *) abs="$SRC/$p/$gd" ;; esac
		if [ ! -d "$abs" ] || [ ! -e "$abs/HEAD" ] || ! git -C "$SRC/$p" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
			echo "FAIL gitdir $p (missing/empty/broken)"
			bad=1
		fi
	done
	return $bad
}

# run gitdir repair before snapshot restore (idempotent)
gitdir_repair
submodule_gitdir_guard || rc=1

tree_sums() { # prints "<sha256> <path>" sorted for all files of dir $1 (without .git)
	( cd "$1" && find . -path ./.git -prune -o \( -type f -o -type l \) -print | LC_ALL=C sort | sed 's|^\./||' | while IFS= read -r f; do
		printf '%s %s\n' "$(sha "$f")" "$f"; done )
}
rc=0
while read -r name gitlink asha nfiles; do
	case "$name" in ''|'#'*) continue ;; esac
	d="$EXT/$name"
	[ -d "$d" ] || mkdir -p "$d" || { echo "FAIL $name (cannot create $d)"; rc=1; continue; }
	# freshness: restore when empty OR when existing content differs from the lock's expected sums
	needs_restore=0
	if [ -z "$(find "$d" -mindepth 1 -maxdepth 1 ! -name .git | head -1)" ]; then
		needs_restore=1
	elif ! tree_sums "$d" | cmp -s - "$BF/$name.files.sha256"; then
		needs_restore=1
	fi
	if [ "$needs_restore" = "1" ]; then
		[ -n "$SUBMODULE_SNAPSHOT_DIR" ] || { echo "FAIL $name (submodule is empty/stale: set SUBMODULE_SNAPSHOT_DIR to the snapshot directory)"; rc=1; continue; }
		a="$SUBMODULE_SNAPSHOT_DIR/$name.tar"
		[ -f "$a" ] || { echo "FAIL $name (no $a)"; rc=1; continue; }
		[ "$(sha "$a")" = "$asha" ] || { echo "FAIL $name (archive sha256 differs from lock)"; rc=1; continue; }
		# overwrite stale content, preserving .git
		find "$d" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
		tar -xf "$a" -C "$d" || { echo "FAIL $name (unpack)"; rc=1; continue; }
		echo "RESTORED $name ($nfiles files, gitlink $gitlink)"
	fi
	if tree_sums "$d" | cmp -s - "$BF/$name.files.sha256"; then [ -n "$QUIET" ] || echo "OK $name"; else echo "DIFF $name (tree differs from $name.files.sha256; nothing touched)"; rc=1; fi
done < "$LOCK"
exit $rc
