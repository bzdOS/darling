#!/bin/sh
# run-got-slot-undoc.sh — Control #163, step 41: run the
# objc-got-slot-undoc-macho probe under the guest through launch-dynamic
# (same launcher and run rule as run-constdict-desc-probe.sh).
#
# Usage: sh build-freebsd/run-got-slot-undoc.sh [wait-secs]
#
# The acceptance lines in the log are  gotslot slot=<p>  and  lookup ret=<p>;
# the terminal marker is GOTSLOT DONE.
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
TEST="objc-got-slot-undoc-macho"

[ -f "${BD}/launch-dynamic" ] || { echo "FATAL: ${BD}/launch-dynamic missing" >&2; exit 1; }
[ -f "${SRC}/tests/${TEST}" ] || { echo "FATAL: test binary ${SRC}/tests/${TEST} missing" >&2; exit 1; }

PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
export PATH
. "$(dirname "$0")/probe-launch.sh" # probe_server_end

LOG="${BD}/got-slot-undoc.log"
echo "LOG=$LOG"

: > "${LOG}"
probe_launch "$LOG" "$WAIT" "GOTSLOT DONE\|gotslot \|lookup ret=\|GUEST-EXIT pid=" sudo timeout -k 5 "$(probe_outer_limit "$WAIT")" env \
    "DARLING_SRC_DIR=${SRC}" \
    "DARLING_OVERLAY=${OD}" \
    "DARLING_BUILD_DIR=${BD}" \
    "DARLING_TEST_BINARY=${TEST}" \
    "DARLING_SMOKE_REFRESH=1" \
    ${BD}/launch-dynamic || :
probe_owned_kill
probe_server_gate "$LOG" "RESULT FAIL"

echo "=== probe result ($(basename "$LOG"), waited <=${WAIT}s) ==="
echo "--- acceptance lines ---"
grep -aE "^(gotslot slot=|lookup ret=)" "${LOG}" || echo "(no gotslot line in log)"
echo "--- markers ---"
grep -a "GOTSLOT" "${LOG}" || echo "(no GOTSLOT marker in log)"
echo "--- exceptions / signals ---"
grep -aE "FATAL signal|Terminating due to uncaught|doesNotRecognizeSelector|NSInvalidArgument|unrecognized selector|Symbol not found|image not found" "${LOG}" | head -10 || true
if grep -qa "FATAL signal" "${LOG}"; then
    echo "--- crash decoded ---"
    python3 "${SRC}/build-freebsd/decode-crash.py" "${LOG}" "${OD}" "${SRC}/tests" || true
fi
