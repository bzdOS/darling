#!/bin/sh
# run-msgSend-imp-undoc.sh — Control #162, step 40: run the
# objc-msgSend-imp-undoc-macho probe under the guest through launch-dynamic
# (same launcher and run rule as run-constdict-desc-probe.sh).
#
# Usage: sh build-freebsd/run-msgSend-imp-undoc.sh [wait-secs]
#
# The acceptance lines in the log are  undoc pre=... ret1=... post=... stable=...
# and  SENDUNDOC sel=<name> ret=<p> live=<yes|no> ; the terminal marker is
# SENDUNDOC DONE.
#
# Run rule (project card): the whole run is bounded by timeout -k 5 300;
# if mldr dies the server must outlive it by > 60 s, then the server is
# stopped BY PID (pgrep -x darlingserver, printed, killed).
#
# Environment:
#   DARLING_SRC_DIR, DARLING_OVERLAY, DARLING_BUILD_DIR
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
BD="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR to your build dir}"
OD="${DARLING_OVERLAY:?set DARLING_OVERLAY to your overlay dir}"
WAIT="${1:-45}"
TEST="objc-msgSend-imp-undoc-macho"

[ -f "${BD}/launch-dynamic" ] || { echo "FATAL: ${BD}/launch-dynamic missing" >&2; exit 1; }
[ -f "${SRC}/tests/${TEST}" ] || { echo "FATAL: test binary ${SRC}/tests/${TEST} missing" >&2; exit 1; }

PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
export PATH
. "$(dirname "$0")/probe-launch.sh" # probe_server_end

LOG="${BD}/msgSend-imp-undoc.log"
echo "LOG=$LOG"

: > "${LOG}"
probe_launch "$LOG" "$WAIT" "SENDUNDOC DONE\|ret1=\|GUEST-EXIT pid=" sudo timeout -k 5 "$(probe_outer_limit "$WAIT")" env \
    "DARLING_SRC_DIR=${SRC}" \
    "DARLING_OVERLAY=${OD}" \
    "DARLING_BUILD_DIR=${BD}" \
    "DARLING_TEST_BINARY=${TEST}" \
    "DARLING_SMOKE_REFRESH=1" \
    ${BD}/launch-dynamic || :
probe_owned_kill
probe_server_gate "$LOG" "RESULT FAIL"

echo "=== probe result ($(basename "$LOG"), waited <=${WAIT}s) ==="
echo "--- acceptance line ---"
grep -a "^undoc " "${LOG}" || echo "(no undoc line in log)"
echo "--- markers ---"
grep -a "SENDUNDOC" "${LOG}" || echo "(no SENDUNDOC marker in log)"
echo "--- exceptions / signals ---"
grep -aE "FATAL signal|Terminating due to uncaught|doesNotRecognizeSelector|NSInvalidArgument|unrecognized selector|Symbol not found|image not found" "${LOG}" | head -10 || true
if grep -qa "FATAL signal" "${LOG}"; then
    echo "--- crash decoded ---"
    python3 "${SRC}/build-freebsd/decode-crash.py" "${LOG}" "${OD}" "${SRC}/tests" || true
fi
