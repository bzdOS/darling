#!/bin/sh
# build-all.sh — one-shot rebuild + smoke for the entire darlinsg-FreeBSD stack.
# Handles: mldr, darlingserver, guest images, stage-list images (CF and Foundation first), launch-dynamic,
# test binary, overlay, smoke.
#
# Usage: sh build-freebsd/build-all.sh [test-binary]
# Flags: set CFDBG=1 MLDRTACE=1 etc as env vars (forwarded to smoke).
set -e
set -o pipefail
# START_BUILD_TREE_OWNER
# Contract: nothing of this build is root's. A run under sudo goes on as the owner of the tree, and a run
# that leaves root's files ends red, on every way out (tree-owner.sh, the trap below).
. "$(dirname "$0")/tree-owner.sh"
use_tree_owner "$0" "$@"
# END_BUILD_TREE_OWNER
# START_BUILD_FAIL_LINE
# Contract: a build that stops says so in one line that names the step; the line is the last one of the output.
STEP=setup
trap '_rc=$?; check_tree_owner || [ "$_rc" != 0 ] || { STEP="tree owner"; _rc=1; }; [ "$_rc" = 0 ] || echo "BUILD-FAIL build-all: step=\"$STEP\" rc=$_rc"; exit "$_rc"' EXIT
# END_BUILD_FAIL_LINE
# submodule trees = recorded commits + patches/series (a tree already in that state is not touched)
python3 "$(dirname "$0")/submodule-sync.py" || exit 1
# START_ONE_OWNER
# an image has one builder: a second one overwrites the first
python3 "$(dirname "$0")/image_owners.py" --check
# END_ONE_OWNER

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
BD="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR to your build dir}"
OD="${DARLING_OVERLAY:?set DARLING_OVERLAY to your overlay dir}"
TEST="${1:-load-wayland-backend-macho}"
# Test source file: strip "-macho" suffix, use .m extension
TEST_M="${TEST%-macho}.m"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"

B="${BD}/real-macho"
SF="${BD}/bundle-principal-class-test/sdk-flat"
SO="${B}/staged-overlay"
CF="${SRC}/src/external/corefoundation"
FND="${SRC}/src/external/foundation"

log() { STEP=$1; printf '\033[1;32m=== %s ===\033[0m\n' "$1"; }

# START_STEP_OUTPUT
# Contract: brief N COMMAND... prints the last N lines of a command that passes, and the last 60 lines of one that
# fails with the path of its whole output. The status is the command's.
brief() {
	_n=$1
	shift
	_out=$(mktemp "${TMPDIR:-/tmp}/build-step.XXXXXX")
	_st=0
	"$@" >"$_out" 2>&1 || _st=$?
	if [ "$_st" = 0 ]; then
		tail -n "$_n" "$_out"
		rm -f "$_out"
	else
		tail -n 60 "$_out"
		echo "whole output of the failed step: $_out"
	fi
	return "$_st"
}
# END_STEP_OUTPUT

# ── 2. mldr (macOS→FreeBSD open-flags translation, MLDRTACE, open_nocancel) ─
# not under sudo: the install step takes root by itself, and only where this user may not write
log "mldr"
brief 2 env GIT_TERMINAL_PROMPT=0 GIT_SSH_COMMAND="${GIT_SSH_COMMAND:-ssh -o BatchMode=yes -o ConnectTimeout=15 -o StrictHostKeyChecking=yes}" DARLING_BUILD_DIR="${BD}" DARLING_SRC_DIR="${SRC}" sh "${SRC}/build-freebsd/build-mldr-only.sh"
echo "mldr OK"

# START_BUILD_PREREQS
# Contract: after the mldr step, build-darlingserver (builds libdtape.a too), ensure $BD/bundle-principal-class-test/sdk-flat
# from the vendor tarball when absent, and stage the slot overlay from the lower
# overlay when AppKitExtras.dylib is missing and DARLING_LOWER_OVERLAY is set.
# ── 2b. duct-tape + darlingserver (build-darlingserver.sh builds libdtape.a itself) ──
log "darlingserver"
DARLING_BUILD_DIR="${BD}" DARLING_SRC_DIR="${SRC}" sh "${SRC}/build-freebsd/build-darlingserver.sh"
echo "darlingserver OK"

# ── 2c. sdk-flat (idempotent; required by bitmap/bootstrap probe scripts) ──
log "sdk-flat"
SDK_FLAT="${BD}/bundle-principal-class-test/sdk-flat"
SDK_FLAT_TAR="${SRC}/tests/vendor/macosx-sdk-flat.tar.gz"
SDK_FLAT_SUM="${SDK_FLAT}.tar.gz.sha256"
_need_sdk_flat=""
if [ ! -d "${SDK_FLAT}/Frameworks" ]; then
	_need_sdk_flat="missing"
elif [ -f "${SDK_FLAT_TAR}" ]; then
	_sum_src=$(sha256 -q "${SDK_FLAT_TAR}") || { echo "FAIL: sdk-flat: cannot hash ${SDK_FLAT_TAR}" >&2; exit 1; }
	_sum_old=$(cat "${SDK_FLAT_SUM}" 2>/dev/null || true)
	if [ -z "${_sum_old}" ] || [ "${_sum_old}" != "${_sum_src}" ]; then
		_need_sdk_flat="stale"
	fi
fi
if [ -n "${_need_sdk_flat}" ]; then
	if [ -f "${SDK_FLAT_TAR}" ]; then
		_sum_src=$(sha256 -q "${SDK_FLAT_TAR}") || { echo "FAIL: sdk-flat: cannot hash ${SDK_FLAT_TAR}" >&2; exit 1; }
		_tmp=$(mktemp -d "${SDK_FLAT}.XXXXXX") || { echo "FAIL: sdk-flat: cannot make temp dir" >&2; exit 1; }
		if ! tar xzf "${SDK_FLAT_TAR}" -C "${_tmp}"; then
			rm -rf "${_tmp}"
			echo "FAIL: sdk-flat: cannot unpack ${SDK_FLAT_TAR}" >&2
			exit 1
		fi
		rm -rf "${SDK_FLAT}"
		mv "${_tmp}" "${SDK_FLAT}"
		printf '%s\n' "${_sum_src}" > "${SDK_FLAT_SUM}" || { echo "FAIL: sdk-flat: cannot write ${SDK_FLAT_SUM}" >&2; exit 1; }
		echo "sdk-flat: unpacked (${_need_sdk_flat}, ${_sum_src})"
	else
		echo "WARN: macosx-sdk-flat.tar.gz missing; bitmap/bootstrap probes will fail [no flattened SDK]"
	fi
fi
[ -d "${SDK_FLAT}/Frameworks" ] && echo "sdk-flat OK (${SDK_FLAT})" || echo "WARN: sdk-flat not available"

# ── 2d. overlay stage from the lower overlay (env-gated) ──
if [ ! -f "${OD}/usr/lib/AppKitExtras.dylib" ] && [ -n "${DARLING_LOWER_OVERLAY:-}" ]; then
rsync -a "${DARLING_LOWER_OVERLAY}/" "${OD}/"
fi
# END_BUILD_PREREQS

# START_BUILD_GUEST_IMAGES
# Contract: the guest libsystem_kernel.dylib and dyld follow their sources (guest-image-list.txt); a tree that
# cannot build them is red. Unchanged sources cost a few seconds of hashing.
log "guest images"
DARLING_SRC_DIR="${SRC}" DARLING_OVERLAY="${OD}" DARLING_BUILD_DIR="${BD}" sh "${SRC}/build-freebsd/guest-images.sh" \
	--rebuild-guest
# END_BUILD_GUEST_IMAGES

# ── 3. stand-in data ───────────────────────────────────────────────────────
# CoreFoundation and Foundation are rows of the stage list below and are built only when their inputs changed; the
# pass over the stand-ins that depend on Foundation runs in every build.
log "stand-in data"
brief 2 sh "${SRC}/build-freebsd/build-foundation-only.sh" --stand-ins

# START_BUILD_STAGED_IMAGES
# Contract: every image of framework-stage-list.txt follows its sources, the overlay defines every name the
# browser framework binds hard, each installed image has a row or is a listed debt and each framework opens by
# its short path: a branch that breaks one of these is red here, not in a browser run.
log "staged images"
OVERLAY="${OD}" BUILD="${BD}" DARLING_SRC_DIR="${SRC}" sh "${SRC}/build-freebsd/framework-rebuild-guard.sh" --rebuild
python3 "${SRC}/build-freebsd/framework_links.py" --link "${OD}"
python3 "${SRC}/build-freebsd/browser-imports-check.py" "${OD}" "${CHROME_APP:-}"
python3 "${SRC}/build-freebsd/image-coverage.py" "${OD}"
# END_BUILD_STAGED_IMAGES

# ── 4. launch-dynamic is a row of guest-image-list.txt: the guest images step above builds it ──

# ── 5. Overlay: create /proc symlink for fstatfs64's /proc/self/mounts ────
log "overlay/proc"
rm -rf "${OD}/proc" 2>/dev/null || true
ln -sfn /proc "${OD}/proc" 2>/dev/null || true
ls -la "${OD}/proc" | grep -q "proc -> /proc" && echo "proc symlink OK" || echo "WARN: proc symlink failed"

# ── 6. Test binary ─────────────────────────────────────────────────────────
log "test"
# Stage-6 guard: the default test source may be absent from the tree; skip it
# (rc=0) instead of failing the whole build. An explicitly requested test that
# is missing is an error with a clear message.
if [ ! -f "${SRC}/tests/${TEST_M}" ]; then
  if [ $# -eq 0 ]; then
    echo "SKIP test: ${TEST_M} absent"
    echo "SKIP smoke: no test binary"
    exit 0
  fi
  echo "ERROR: test source missing: ${SRC}/tests/${TEST_M}" >&2
  exit 1
fi
SDK_FLAT="${SF}" STAGED_OVERLAY="${SO}" \
  clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 \
    -I"${FND}/include" -I"${SF}/usr/include" -I"${SRC}/tests/vendor/fakesdk" \
    -fblocks -fconstant-cfstrings -fobjc-runtime=macosx-10.12 -DDARLING \
    -F"${SF}/Frameworks" -x objective-c -O1 -w \
    -c "${SRC}/tests/${TEST_M}" -o "${B}/${TEST_M%.m}.o"
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 \
  -syslibroot "${SO}" -Z \
  -o "${SRC}/tests/${TEST}" \
  "${B}/${TEST_M%.m}.o" \
  "${SO}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
  "${SO}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
  "${SO}/usr/lib/libobjc.A.dylib" \
  "${SO}/usr/lib/libicucore.A.dylib" \
  "${SO}/usr/lib/libc++.1.dylib" \
  "${SO}/usr/lib/libc++abi.dylib" \
  "${SO}/usr/lib/libSystem.B.dylib"
echo "test OK"

# ── 7. Smoke test ──────────────────────────────────────────────────────────
log "smoke"
sh "${SRC}/build-freebsd/run-smoke.sh" "${TEST}"
