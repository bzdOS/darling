#!/bin/sh
# appkit-md5-guard.sh - loud guards for build-gui.sh's AppKit stage [4/4].
#
# check-source: the cocotron working tree HEAD must equal the superproject's
# recorded gitlink. restore-submodule-snapshot.sh restores from the STALE gitlink
# in build-freebsd/submodule-snapshots.lock; when that differs from the
# superproject gitlink, AppKit compiles from old sources and comes out
# byte-identical to the previous build (r46g19-setup 06:16: md5 2999849a).
#
# check-md5: if the cocotron gitlink changed since the last recorded build but
# the AppKit binary md5 did not, FATAL - "не собирать половину молча". An
# unchanged gitlink with an unchanged md5 is an honest skip and passes.
#
# Env (overridable for the fixture test):
#   APPKIT_GUARD_SRC         repository root        (default DARLING_SRC_DIR or script/..)
#   APPKIT_GUARD_STATE_FILE  last-build state file  (default <build-root>/appkit-md5-state)
#   APPKIT_GUARD_BINARY      AppKit binary to hash  (default <overlay>/.../AppKit)
#   APPKIT_GUARD_GITLINK     current cocotron gitlink (default: superproject ls-tree)
#   APPKIT_GUARD_HEAD        cocotron HEAD            (default: submodule rev-parse)
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="${APPKIT_GUARD_SRC:-${DARLING_SRC_DIR:-$(cd "${HERE}/.." && pwd)}}"

md5_of() {
	if command -v md5 >/dev/null 2>&1; then
		md5 -q "$1"
	else
		md5sum "$1" | awk '{print $1}'
	fi
}

gitlink_of() {
	if [ -n "${APPKIT_GUARD_GITLINK:-}" ]; then
		printf '%s\n' "${APPKIT_GUARD_GITLINK}"
		return
	fi
	git -C "${SRC}" ls-tree HEAD -- src/external/cocotron | awk '{print $3}'
}

head_of() {
	if [ -n "${APPKIT_GUARD_HEAD:-}" ]; then
		printf '%s\n' "${APPKIT_GUARD_HEAD}"
		return
	fi
	git -C "${SRC}/src/external/cocotron" rev-parse HEAD
}

mode="${1:-}"
case "${mode}" in
check-source)
	_link=$(gitlink_of)
	_head=$(head_of)
	if [ "${_head}" != "${_link}" ]; then
		echo "FATAL APPKIT-SOURCE-DRIFT: cocotron HEAD=${_head} != superproject gitlink=${_link}: AppKit would be built from stale sources (snapshot restore from submodule-snapshots.lock)" >&2
		exit 1
	fi
	echo "APPKIT-SOURCE-CHECK ok cocotron HEAD=${_head}"
	;;
check-md5)
	_link=$(gitlink_of)
	_bin="${APPKIT_GUARD_BINARY:-${DARLING_OVERLAY:-${SRC}/overlay}/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit}"
	_state="${APPKIT_GUARD_STATE_FILE:-${DARLING_BUILD_DIR:-${SRC}/build}/appkit-md5-state}"
	if [ ! -f "${_bin}" ]; then
		echo "FATAL APPKIT-MD5-GUARD binary missing: ${_bin}" >&2
		exit 1
	fi
	_now=$(md5_of "${_bin}")
	if [ -f "${_state}" ]; then
		_prev_link=$(awk '$1=="gitlink"{print $2;exit}' "${_state}")
		_prev_md5=$(awk '$1=="md5"{print $2;exit}' "${_state}")
		if [ -n "${_prev_link}" ] && [ "${_prev_link}" != "${_link}" ] && [ "${_prev_md5}" = "${_now}" ]; then
			echo "FATAL APPKIT-MD5-GUARD: cocotron gitlink changed ${_prev_link} -> ${_link} but AppKit md5 unchanged ${_now}: AppKit was not rebuilt from the new sources (не собирать половину молча)" >&2
			exit 1
		fi
	fi
	mkdir -p "$(dirname "${_state}")"
	printf 'gitlink %s\nmd5 %s\n' "${_link}" "${_now}" > "${_state}"
	echo "APPKIT-MD5-GUARD ok gitlink=${_link} md5=${_now}"
	;;
*)
	echo "FATAL APPKIT-GUARD usage: sh appkit-md5-guard.sh check-source|check-md5" >&2
	exit 2
	;;
esac
