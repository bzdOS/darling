#!/bin/sh
# tree-guard.sh - refuse to build or commit from a worktree that does not match HEAD.
#
# A slot clone can lag HEAD: when a ref is pushed while receive.denyCurrentBranch=ignore
# the worktree and the index stay behind (measured on a slot: index tree 981ac8283 vs
# HEAD 8b61be72e, 14 files). A commit made by path from such a tree puts STALE content
# into the branch. Submodules are the other half of the same class: a directory that
# exists but cannot be read (objc4 root:wheel 700) makes the build fail half-way.
#
# usage: tree-guard.sh [<repo-root>] [--submodules]
#   <repo-root> defaults to $DARLING_SRC_DIR, then to the parent of this script.
#   --submodules also checks every submodule of .gitmodules is readable and its
#   gitdir resolves (the build restores them; this only measures).
# prints "TREE-GUARD ok (<sha>)" or "TREE-GUARD fail: <reason>"; exit 1 on fail.
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
WANT_SUBS=0
for a in "$@"; do
	case "$a" in
		--submodules) WANT_SUBS=1 ;;
		*) SRC="$a" ;;
	esac
done
tg_fail() { echo "TREE-GUARD fail: $*"; exit 1; }
ROOT=$(git -C "$SRC" rev-parse --show-toplevel 2>/dev/null) || tg_fail "not a git worktree: $SRC"
SHA=$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null) || tg_fail "cannot read HEAD in $ROOT"
# START_TREE_GUARD
# contract:
#   in:  ROOT a git worktree, WANT_SUBS 0|1
#   out: TREE-GUARD ok (<sha>) and 0 when the index and the tracked worktree match
#        HEAD (submodule gitlinks ignored: they are checked separately), else
#        TREE-GUARD fail: <reason> and 1
#   why: a stale worktree/index silently commits old content under a new branch
#        name; the check is one measurement, not a repair.
# index against HEAD (a path staged from the old tree)
if ! git -C "$ROOT" diff --cached --quiet HEAD --ignore-submodules=all -- 2>/dev/null; then
	tg_fail "index differs from HEAD $SHA: $(git -C "$ROOT" diff --cached --stat HEAD --ignore-submodules=all | tail -1)"
fi
# tracked worktree content against HEAD
if ! git -C "$ROOT" diff --quiet HEAD --ignore-submodules=all -- 2>/dev/null; then
	tg_fail "worktree differs from HEAD $SHA: $(git -C "$ROOT" diff --stat HEAD --ignore-submodules=all | tail -1)"
fi
# submodules: an existing directory must be readable, and an existing gitdir must resolve
if [ "$WANT_SUBS" = 1 ] && [ -f "$ROOT/.gitmodules" ]; then
	BAD=""
	for P in $(git -C "$ROOT" config --file "$ROOT/.gitmodules" --get-regexp path 2>/dev/null | awk '{print $2}'); do
		D="$ROOT/$P"
		[ -e "$D" ] || continue
		if [ ! -r "$D" ] || [ ! -x "$D" ]; then
			BAD="$BAD $P($(ls -ld "$D" 2>/dev/null | awk '{print $1" "$3":"$4}'))"
			continue
		fi
		if [ -e "$D/.git" ] && ! git -C "$D" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
			BAD="$BAD $P(gitdir broken)"
		fi
	done
	[ -z "$BAD" ] || tg_fail "unreadable submodule:$BAD"
fi
# END_TREE_GUARD
echo "TREE-GUARD ok ($SHA)"
exit 0
