#!/bin/sh
# run-ulock-race-trace-probe.sh - run tests/ulock-race-trace-probe-macho under
# launch-dynamic and print the verdict line ULOCK-RT-VERDICT pass|FAIL n=.. bad=..
# The full log (ULOCK-RT + the instrumented ULOCK-W __ulock_wait/__ulock_wake
# trace) is left at $BD/ulock-race-trace-probe-<ts>.log.
# Usage: sh build-freebsd/run-ulock-race-trace-probe.sh [iters] [wait-secs]
#   Env: DARLING_SRC_DIR, DARLING_OVERLAY, DARLING_BUILD_DIR. Server stopped by pid (never pkill).
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"
MODE="${1:-real}"
ITERS="${2:-3}"
WAIT="${3:-120}"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
[ -f "${SRC}/tests/ulock-race-trace-probe-macho" ] || { echo "FATAL: build it with build-ulock-race-trace-probe.sh" >&2; exit 2; }
. "$(dirname "$0")/series-guard.sh"; series_guard || exit 2
. "$(dirname "$0")/probe-launch.sh" # probe_server_end
LOG="${BD}/ulock-race-trace-probe.log"
# PROVENANCE header, by content not position (the stage and the server may print before it is
# greped): the run must be traceable to the tree and the overlay it executed; without it a stale
# overlay is indistinguishable from the branch's code.
echo "PROVENANCE git_head=$(git -C "${SRC}" rev-parse HEAD 2>/dev/null || echo unknown) overlay_libsystem_kernel_md5=$(md5 -q "${OD}/usr/lib/system/libsystem_kernel.dylib" 2>/dev/null || echo unknown) overlay_libsystem_platform_md5=$(md5 -q "${OD}/usr/lib/system/libsystem_platform.dylib" 2>/dev/null || echo unknown)" > "${LOG}"
before=$(pgrep -x darlingserver | tr "\n" " ")
( sudo timeout -k 5 $((WAIT+30)) env "DARLING_SRC_DIR=${SRC}" "DARLING_OVERLAY=${OD}" "DARLING_BUILD_DIR=${BD}" \
    "DARLING_TEST_BINARY=ulock-race-trace-probe-macho" "DARLING_TEST_ARGS=${MODE} ${ITERS}" "ULOCK_RT_MODE=${MODE}" "ULOCK_RT_ITERS=${ITERS}" DARLING_SMOKE_REFRESH=1 ${PROBE_ENV} \
    "${BD}/launch-dynamic" >>"${LOG}" 2>&1 & )
i=0
while [ "$i" -lt "$WAIT" ]; do
    grep -qa "ULOCK-RT-VERDICT\|FATAL signal\|Terminating due to uncaught\|INTERNAL_CRASH" "${LOG}" 2>/dev/null && break
    sleep 1; i=$((i+1))
done
sleep 1
for p in $(pgrep -x darlingserver); do
    case " $before " in *" $p "*) ;; *) probe_server_end "$p" ;; esac
done
for g in $(pgrep -f "mldr-real/mldr .*ulock-race-trace-probe-macho"); do sudo kill -9 "$g" 2>/dev/null; done
if grep -qa "^ULOCK-RT-VERDICT" "$LOG"; then
    grep -a "^ULOCK-RT-VERDICT" "$LOG" | head -1
else
    last=$(grep -a "^ULOCK-RT " "$LOG" | tail -1)
    crash=$(grep -a "FATAL signal\|INTERNAL_CRASH\|Terminating due to uncaught" "$LOG" | tail -1)
    echo "ULOCK-RT-VERDICT FAIL n=0 bad=incomplete last=[${last}] crash=[${crash}]"
fi
echo "log=$LOG" >&2