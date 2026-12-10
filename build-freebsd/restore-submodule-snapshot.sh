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

tree_sums() { # prints "<sha256> <path>" sorted for all files of dir $1 (without .git)
	( cd "$1" && find . -path ./.git -prune -o \( -type f -o -type l \) -print | LC_ALL=C sort | sed 's|^\./||' | while IFS= read -r f; do
		printf '%s %s\n' "$(sha "$f")" "$f"; done )
}
rc=0
# run gitdir repair before snapshot restore (idempotent)
gitdir_repair
submodule_gitdir_guard || rc=1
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
		restored=0
		# 1) preferred: verified offline snapshot tar (original restore path)
		if [ -n "$SUBMODULE_SNAPSHOT_DIR" ]; then
			a="$SUBMODULE_SNAPSHOT_DIR/$name.tar"
			if [ -f "$a" ] && [ "$(sha "$a")" = "$asha" ]; then
				# overwrite stale content, preserving .git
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
		# 2) no usable tar: reset stale/patched worktree content from git to the recorded
		#    gitlink, using local objects or the file-transport mirror (same sources as gitdir_repair)
		if [ "$restored" = "0" ]; then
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
					# still absent: fetch the pinned sha straight from the mirror (or the
					# submodule's upstream) into its own object base, so the reset below has a tree
					if ! git -C "$d" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1; then
						for _gsrc in "${SUBMODULE_MIRROR_SRC:-}/.git/modules/$gr_relp" "$(git -C "$d" config --get remote.origin.url 2>/dev/null)"; do
							[ -n "$_gsrc" ] || continue
							git -C "$d" -c protocol.file.allow=always fetch -q --no-tags "$_gsrc" "$gitlink" >/dev/null 2>&1 || continue
							git -C "$d" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1 && break
						done
					fi
				fi
				# discard stale/patched tracked content and materialize the recorded gitlink
				git -C "$d" reset --hard "$gitlink" >/dev/null 2>&1 || true
				git -C "$d" checkout -f "$gitlink" >/dev/null 2>&1 || true
				if git -C "$d" cat-file -e "${gitlink}^{commit}" >/dev/null 2>&1 && [ "$(git -C "$d" rev-parse HEAD 2>/dev/null)" = "$gitlink" ]; then
					echo "GIT-RESET $name to gitlink $gitlink (content restored from git/mirror, no valid tar)"
					restored=1
				fi
			fi
		fi
		# 3) terminal failure only when neither a valid tar nor git objects can restore content;
		#    the original FAIL string is preserved for the empty-snapshot/unavailable-objects negative test
		if [ "$restored" = "0" ]; then
			echo "FAIL $name (submodule is empty/stale: set SUBMODULE_SNAPSHOT_DIR to the snapshot directory)"
			rc=1
			continue
		fi
	fi
	if tree_sums "$d" | cmp -s - "$BF/$name.files.sha256"; then [ -n "$QUIET" ] || echo "OK $name"; else echo "DIFF $name (tree differs from $name.files.sha256; nothing touched)"; rc=1; fi
done < "$LOCK"
exit $rc
