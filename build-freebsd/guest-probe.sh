#!/bin/sh
# guest-probe.sh - build one probe from tests/src and run it in the guest: the one way to do both.
# START_AI_HEADER
# MODULE: build-freebsd/guest-probe.sh
# PURPOSE: a probe is a C file; everything around it (compile, link, the shared run lock, the launch, stopping only what
#   this run started, the verdict) is the same for all of them and lives here.
# INTERFACE: sh build-freebsd/guest-probe.sh <probe> [wait-secs] [verdict]
#   <probe>    tests/src/<probe>.c, built into tests/<probe>-macho
#   <verdict>  how the probe starts its verdict line; default PROBE. Pass is "<verdict>-OK ..." or "<verdict> pass ..."
#   Env: DARLING_SRC_DIR, DARLING_BUILD_DIR, DARLING_OVERLAY; PROBE_ENV - extra VAR=value words for the guest;
#   DARLING_NODE_LOCK - lock of the guest root when several build directories share it; DARLING_SMOKE_REFRESH=1 - stage
#   the guest root anew (over a minute); by default it is reused, each tree checked against the overlay by md5.
#   Prints the verdict line. Exit 0 pass, 1 fail or no verdict, 2 not run (setup, stale guest images, lock busy).
# END_AI_HEADER
NAME="${1:?usage: guest-probe.sh <probe> [wait-secs] [verdict]}"; WAIT="${2:-180}"; VERDICT="${3:-PROBE}"
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
. "${SRC}/build-freebsd/probe-launch.sh"

# START_CHECK_GUEST_IMAGES
# Contract: a verdict is about the tree, so no probe runs on a kernel library or dyld that is not its recorded build.
sh "${SRC}/build-freebsd/guest-images.sh" --check >&2 ||
	{ echo "${VERDICT}-FAIL ${NAME} not run: guest images are stale"; exit 2; }
# END_CHECK_GUEST_IMAGES

# START_BUILD_PROBE
SDK_FLAT="${BSD_SDK_FLAT:-${BD}/bundle-principal-class-test/sdk-flat}"
[ -d "${SDK_FLAT}/usr/include" ] || { echo "FATAL: no flattened SDK at ${SDK_FLAT}" >&2; exit 2; }
WORK=$(mktemp -d "${BD}/${NAME}-test.XXXXXX") || exit 2
trap 'probe_owned_kill; rm -rf "$WORK"' EXIT
trap 'exit 2' INT TERM HUP
clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
	-I"${SRC}/tests/vendor/fakesdk" -I"${SDK_FLAT}/usr/include" \
	-c "${SRC}/tests/src/${NAME}.c" -o "${WORK}/probe.o" || exit 2
ld64.lld -w -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "${OD}" -Z \
	-o "${WORK}/probe" "${WORK}/probe.o" "${OD}/usr/lib/libSystem.B.dylib" || exit 2
install -m 755 "${WORK}/probe" "${SRC}/tests/${NAME}-macho" || exit 2
# END_BUILD_PROBE

# START_RUN_PROBE
# this shell holds the locks on its descriptors, so they are freed however the probe ends
exec 8>>"${DARLING_NODE_LOCK:-/dev/null}" 9>>"${BD}/.darling-run.lock"
for _fd in ${DARLING_NODE_LOCK:+8} 9; do
	lockf -t "${PROBE_LOCK_WAIT:-300}" $_fd || { echo "${VERDICT}-FAIL ${NAME} not run: another run holds the lock"; exit 2; }
done
LOG="${BD}/${NAME}.log"
probe_launch "$LOG" "$WAIT" "^${VERDICT}-OK\|^${VERDICT}-FAIL\|^${VERDICT} pass\|^${VERDICT} fail\|FATAL signal\|Terminating due to uncaught" \
	sudo timeout -k 5 "$((WAIT + 30))" env "DARLING_SRC_DIR=${SRC}" "DARLING_OVERLAY=${OD}" "DARLING_BUILD_DIR=${BD}" \
	"DARLING_TEST_BINARY=${NAME}-macho" ${DARLING_SMOKE_REFRESH:+DARLING_SMOKE_REFRESH=1} ${PROBE_ENV} \
	"${BD}/launch-dynamic" 8>&- 9>&-
probe_owned_kill
echo "log=$LOG" >&2
# the fixed-string filter goes first: an alternation over a log of this size takes minutes
_line=$(grep -aF "${VERDICT}" "$LOG" | grep -a "^${VERDICT}-OK\|^${VERDICT}-FAIL\|^${VERDICT} pass\|^${VERDICT} fail" | head -1)
echo "${_line:-${VERDICT}-FAIL ${NAME} no verdict: the probe died or hung}"
case "$_line" in "${VERDICT}-OK"*|"${VERDICT} pass"*) exit 0;; esac
exit 1
# END_RUN_PROBE
