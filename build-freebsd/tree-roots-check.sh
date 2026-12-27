#!/bin/sh
# tree-roots-check.sh - refuse top-level entries absent from the published base tree.
# The allowed names always come from `git ls-tree` of the published base, never a hand-written list.
#
# Usage:
#   tree-roots-check.sh [BASE] [TREE]
#     BASE  tree-ish holding the allowed top-level names; default TREE_ROOTS_BASE,
#           then refs/darling/published-base, then the published trunk ref.
#     TREE  tree-ish to inspect; default `git write-tree` of the current index
#           (GIT_INDEX_FILE is honored, so a throwaway index needs no tree copy).
#   tree-roots-check.sh --selfcheck
#     red/green cases on a throwaway git repo and temporary index.
# Prints the extra top-level name(s) and "TREE-ROOTS-CHECK pass|FAIL ..."; exit 1 on FAIL.
export LC_ALL=C

SELF=$(cd "$(dirname "$0")" && pwd)/$(basename "$0")

trc_selfcheck() {
	_sc_root=$(mktemp -d "${TMPDIR:-/tmp}/tree-roots-selfcheck.XXXXXX") || {
		echo "TREE-ROOTS-CHECK-SELFTEST FAIL mktemp"
		return 1
	}
	_sc_repo="$_sc_root/repo"
	mkdir -p "$_sc_repo/src" "$_sc_repo/build-freebsd" "$_sc_repo/docs"
	: >"$_sc_repo/src/f"; : >"$_sc_repo/build-freebsd/f"; : >"$_sc_repo/docs/f"
	git -C "$_sc_repo" init -q || return 1
	git -C "$_sc_repo" add src/f build-freebsd/f docs/f || return 1
	git -C "$_sc_repo" -c user.name=t -c user.email=t@t commit -qm base || return 1
	git -C "$_sc_repo" update-ref refs/darling/published-base HEAD || return 1
	_sc_blob=$(git -C "$_sc_repo" hash-object -w --stdin </dev/null) || return 1
	cp "$_sc_repo/.git/index" "$_sc_root/index"
	GIT_INDEX_FILE="$_sc_root/index" git -C "$_sc_repo" update-index --index-info \
		<<EOF || return 1
100644 $_sc_blob	drafts/x
EOF
	(
		cd "$_sc_repo" || exit 1
		trc_out=$(DARLING_SRC_DIR="$_sc_repo" TREE_ROOTS_BASE=refs/darling/published-base \
			TRC_SELFCHECK=1 sh "$SELF" 2>&1); trc_rc=$?
		echo "GREEN rc=$trc_rc: $trc_out"
		[ "$trc_rc" = 0 ] || exit 1
		trc_out=$(DARLING_SRC_DIR="$_sc_repo" TREE_ROOTS_BASE=refs/darling/published-base \
			TRC_SELFCHECK=1 GIT_INDEX_FILE="$_sc_root/index" sh "$SELF" 2>&1); trc_rc=$?
		echo "RED rc=$trc_rc: $trc_out"
		[ "$trc_rc" = 1 ] && printf '%s\n' "$trc_out" | grep -qF 'extra drafts' &&
			printf '%s\n' "$trc_out" | grep -qF 'TREE-ROOTS-CHECK FAIL' || exit 1
	); _sc_rc=$?
	rm -rf "$_sc_root"
	[ "$_sc_rc" = 0 ] || { echo "TREE-ROOTS-CHECK-SELFTEST FAIL"; return 1; }
	echo "TREE-ROOTS-CHECK-SELFTEST pass (green clean index, red temporary index with drafts/x)"
	return 0
}

case "${1:-}" in
--selfcheck)
	trc_selfcheck
	exit $?
	;;
esac

REPO=$(git -C "${DARLING_SRC_DIR:-.}" rev-parse --show-toplevel 2>/dev/null) || {
	echo "TREE-ROOTS-CHECK FAIL no git repository at ${DARLING_SRC_DIR:-.}"
	exit 1
}
cd "$REPO" || exit 1

# START_TREE_ROOTS_CHECK
# Contract: tree_roots_check BASE TREE prints the top-level names of TREE that are absent from
# the `git ls-tree` of BASE, then "TREE-ROOTS-CHECK pass ..." or "TREE-ROOTS-CHECK FAIL ...".
# BASE is a ref or tree-ish of the published base; TREE is a tree-ish (a written index tree
# counts). Exit 0 only when no unexpected top-level entry exists. Both lists are read with
# git ls-tree --name-only, so the allowed set is never copied by hand into the check.
tree_roots_check() {
	_trc_base=$1 _trc_tree=$2
	_trc_work=$(mktemp -d "${TMPDIR:-/tmp}/tree-roots-check.XXXXXX") || {
		echo "TREE-ROOTS-CHECK FAIL mktemp"
		return 1
	}
	git ls-tree --name-only -z "$_trc_base" | tr '\0' '\n' | sort -u >"$_trc_work/base"
	git ls-tree --name-only -z "$_trc_tree" | tr '\0' '\n' | sort -u >"$_trc_work/tree"
	_trc_extra=$(comm -13 "$_trc_work/base" "$_trc_work/tree")
	rm -rf "$_trc_work"
	if [ -n "$_trc_extra" ]; then
		printf '%s\n' "$_trc_extra" | while IFS= read -r _trc_name; do
			echo "TREE-ROOTS-CHECK extra $_trc_name"
		done
		echo "TREE-ROOTS-CHECK FAIL unexpected top-level root: $(printf '%s\n' "$_trc_extra" | head -n 1)"
		return 1
	fi
	echo "TREE-ROOTS-CHECK pass base=$_trc_base roots=$(git ls-tree --name-only "$_trc_tree" | wc -l | tr -d ' ')"
	return 0
}
# END_TREE_ROOTS_CHECK

BASE_ARG=${1:-${TREE_ROOTS_BASE:-}}
TREE_ARG=${2:-}
BASE_TREE=
for _r in "$BASE_ARG" refs/darling/published-base refs/remotes/origin/pr-arm64 refs/heads/pr-arm64; do
	[ -n "$_r" ] || continue
	if _t=$(git rev-parse --verify --quiet "$_r^{tree}" 2>/dev/null); then
		BASE_TREE=$_t
		break
	fi
done
if [ -z "$BASE_TREE" ]; then
	[ "${TRC_SELFCHECK:-}" = 1 ] && { echo "TREE-ROOTS-CHECK FAIL no published base"; exit 1; }
	echo "TREE-ROOTS-CHECK note: no published base ref here; checking the matcher itself"
	trc_selfcheck
	exit $?
fi
if [ -n "$TREE_ARG" ]; then
	CAND=$(git rev-parse --verify --quiet "$TREE_ARG^{tree}" 2>/dev/null) || {
		echo "TREE-ROOTS-CHECK FAIL cannot read tree: $TREE_ARG"
		exit 1
	}
else
	CAND=$(git write-tree) || {
		echo "TREE-ROOTS-CHECK FAIL cannot write-tree: $GIT_INDEX_FILE"
		exit 1
	}
fi
tree_roots_check "$BASE_TREE" "$CAND"
