#!/bin/sh
# tree-owner.sh - the one place that decides who owns what a build or a run writes: each tree of a build
# (sources, build directory, overlay, installed prefix) belongs to the user who owns its top directory.
# Sourced by the build entry points and by the steps that run as root and write into such a tree.
#
# A step run as root leaves entries that this user cannot rewrite or remove, and a later ordinary run
# fails on them. So a build started as root goes on as the owner of the build directory, what an earlier
# root run left is handed back first, and build-all.sh ends red when its own run left any. A tree that
# root owns (the host prefix, the shared guest root) is left as it is.
#
# Entries root may own in a user's tree:
#   cores/*.core         the kernel writes a core as the user of the process that died, here the launcher
#                        that runs as root; nothing rewrites it, the directory's owner can remove it
#   .install-canon.lock  opened and locked, never written (install-under-canon-lock.sh)

# START_TREE_ENTRIES
# Contract: tree_owner DIR prints "uid:gid" of DIR, following a link.
tree_owner() { ls -ldnL "$1" | awk '{ print $3 ":" $4 }'; }

# Contract: tree_root_entries RUNNER DIR ACTION... runs find, through RUNNER when that is not empty, with
# ACTION on the entries of DIR that root owns and should not.
tree_root_entries() {
	_te_as=$1 _te_dir=$2
	shift 2
	$_te_as find -H "$_te_dir" -xdev -user 0 ! -path '*/cores/*.core' ! -name .install-canon.lock "$@"
}

# Contract: each_user_tree CMD runs "CMD DIR uid:gid" for every tree of this build that a user owns;
# returns 1 when a CMD did.
each_user_tree() {
	_et_rc=0
	for _et_dir in "${DARLING_SRC_DIR:-$(dirname "$0")/..}" "${DARLING_BUILD_DIR:-}" \
		"${DARLING_OVERLAY:-}" "${DARLING_INSTALLED_LIBEXEC:-}"; do
		[ -n "$_et_dir" ] && [ -d "$_et_dir" ] || continue
		_et_owner=$(tree_owner "$_et_dir")
		[ "${_et_owner%:*}" != 0 ] || continue
		"$1" "$_et_dir" "$_et_owner" || _et_rc=1
	done
	return "$_et_rc"
}
# END_TREE_ENTRIES

# START_HAND_BACK
# Contract: hand_back DIR uid:gid gives what root owns in DIR to that owner and says how much. sudo is
# used only when there is something to give; returns 1 when it cannot be given. A regular file with a second
# name stays root's, since that name may be outside the tree; check_tree_owner names it.
hand_back() {
	[ -n "$(tree_root_entries "" "$1" ! \( -type f -links +1 \) -print 2>/dev/null | head -n 1)" ] || return 0
	_hb_as=
	[ "$(id -u)" -eq 0 ] || _hb_as="sudo -n"
	if ! _hb_list=$(tree_root_entries "$_hb_as" "$1" ! \( -type f -links +1 \) -print -exec chown -h "$2" {} +); then
		echo "OWNERCHK FAIL root owns entries of $1 and they cannot be handed to $2: run this build under sudo once"
		return 1
	fi
	echo "OWNERSHIP $(printf '%s\n' "$_hb_list" | wc -l | tr -d ' ') entries of $1 were root's, handed to $2," \
		"first $(printf '%s\n' "$_hb_list" | head -n 1)"
}
# END_HAND_BACK

# START_USE_TREE_OWNER
# Contract: use_tree_owner SCRIPT ARGS... comes first in a build entry point. What a root run left in the
# trees of this build goes back to their owners; started as root, SCRIPT then runs again as the owner of
# the build directory, with the caller's environment, and this call does not return.
use_tree_owner() {
	[ -n "${DARLING_BUILD_DIR:-}" ] || return 0   # the script names the missing variable itself
	each_user_tree hand_back || return 1
	[ "$(id -u)" -eq 0 ] || return 0
	_uo_dir=$DARLING_BUILD_DIR
	while [ ! -d "$_uo_dir" ]; do _uo_dir=$(dirname "$_uo_dir"); done
	_uo_uid=$(tree_owner "$_uo_dir")
	_uo_uid=${_uo_uid%:*}
	[ "$_uo_uid" != 0 ] || return 0
	echo "OWNERSHIP started as root: building as uid $_uo_uid, the owner of $_uo_dir"
	exec sudo -E -H -u "#$_uo_uid" sh "$@"
}
# END_USE_TREE_OWNER

# START_OWN_AS_PARENT
# Contract: own_as_parent PATH... is for a step that runs as root and has made PATH: an entry that root owns
# in a user's directory goes to the owner of that directory. Run by a user, or in a root-owned directory,
# it changes nothing. Name a directory before what was made inside it.
own_as_parent() {
	[ "$(id -u)" -eq 0 ] || return 0
	for _op_path in "$@"; do
		_op_owner=$(tree_owner "$(dirname "$_op_path")")
		[ "${_op_owner%:*}" != 0 ] || continue
		_op_is=$(tree_owner "$_op_path")
		[ "${_op_is%:*}" != 0 ] || chown -h "$_op_owner" "$_op_path" || return 1
	done
}
# END_OWN_AS_PARENT

# START_CHECK_TREE_OWNER
# Contract: check_tree_owner returns 1, naming them, when root owns entries in a tree of this build.
left_by_root() {
	_lr_list=$(tree_root_entries "" "$1" -print 2>/dev/null) || :
	[ -n "$_lr_list" ] || return 0
	echo "OWNERCHK FAIL $(printf '%s\n' "$_lr_list" | wc -l | tr -d ' ') entries of $1 are root's after this" \
		"build: a step of it ran as root"
	printf '%s\n' "$_lr_list" | head -n 5 | sed 's/^/OWNERCHK   /'
	return 1
}
check_tree_owner() { each_user_tree left_by_root; }
# END_CHECK_TREE_OWNER
