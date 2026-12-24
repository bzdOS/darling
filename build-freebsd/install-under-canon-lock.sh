#!/bin/sh
# Shared install step for slot builds: every write into a prefix the canon
# reads happens under the same advisory lock the canon holds for its window.
# The user install and the root fallback run inside one lock hold.
#
# Contract: install_canon_locked <source> <destination> [mode] — copies
# <source> to <destination> under the canon lock; returns 0 on success, 1 on
# lock timeout or when neither the user nor the root install succeeds.
# START_INSTALL_CANON_LOCK
# taken when this file is read: $0 may be relative, and the script changes its directory before it installs
_icl_here=$(cd "$(dirname "$0")" && pwd)
install_canon_locked() {
    _icl_src=$1
    _icl_dst=$2
    _icl_mode=${3:-755}
    _icl_dir=$(dirname "$_icl_dst")
    _icl_lock=${INSTALL_CANON_LOCK:-}
    if [ -z "$_icl_lock" ]; then
        _icl_canon_root=$(sed -n 's/^BUILD_ROOT="${DARLING_BUILD_DIR:-\(.*\)}"$/\1/p' "$_icl_here/build-appkit.sh" | head -n 1)
        _icl_lock=${_icl_canon_root:?no canonical build root in build-appkit.sh}/.install-canon.lock
    fi
    _icl_timeout=${LOCK_TIMEOUT:-1800}
    mkdir -p "$(dirname "$_icl_lock")" || return 1
    echo "INSTALL-LOCK-WAIT $(date -u +%Y-%m-%dT%H:%M:%SZ) lock=$_icl_lock pid=$$ dst=$_icl_dst"
    # The lock is only taken, never written: a user who may not write the file of another owner still locks it.
    [ -e "$_icl_lock" ] || touch "$_icl_lock" || return 1
    exec 9<"$_icl_lock" || return 1
    if ! lockf -s -t "$_icl_timeout" 9; then
        echo "FATAL: install lock timeout ($_icl_timeout s) for $_icl_dst" >&2
        exec 9>&-
        return 1
    fi
    echo "INSTALL-LOCK-HELD $(date -u +%Y-%m-%dT%H:%M:%SZ) lock=$_icl_lock pid=$$"
    if ! mkdir -p "$_icl_dir" 2>/dev/null; then
        # sudo, not su: su asks this user for root's password
        if ! sudo mkdir -p "$_icl_dir"; then
            echo "FATAL: could not create $_icl_dir" >&2
            exec 9>&-
            return 1
        fi
    fi
    if install -m "$_icl_mode" "$_icl_src" "$_icl_dst" 2>/dev/null; then
        _icl_via=user
        _icl_rc=0
    elif sudo install -m "$_icl_mode" "$_icl_src" "$_icl_dst"; then
        _icl_via=root
        _icl_rc=0
    else
        echo "FATAL: could not install $_icl_src to $_icl_dst" >&2
        _icl_via=none
        _icl_rc=1
    fi
    echo "INSTALL-LOCK-RELEASE $(date -u +%Y-%m-%dT%H:%M:%SZ) rc=$_icl_rc via=$_icl_via lock=$_icl_lock pid=$$"
    exec 9>&-
    return "$_icl_rc"
}
# END_INSTALL_CANON_LOCK
