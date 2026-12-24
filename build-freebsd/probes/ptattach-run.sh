#!/bin/sh
# ptattach-run.sh - run ptattach-probe-macho under launch-dynamic. Needs a darlingserver built with the
# memory-access serialization patch to pass; on the old server it fails with first_kr=0x10000002.
# Prints one line: PTATTACH pass|fail calls=N fail=K   (log path on stderr).
# Usage: sh build-freebsd/probes/ptattach-run.sh [wait-secs]   Env: DARLING_SRC_DIR, DARLING_OVERLAY, DARLING_BUILD_DIR.
# Stops only the darlingserver/mldr pids it started (by pid).
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"
WAIT="${1:-120}"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
[ -f "${SRC}/tests/ptattach-probe-macho" ] || { echo "FATAL: build it with probes/ptattach-build.sh" >&2; exit 2; }
. "$(dirname "$0")/../series-guard.sh"; series_guard || exit 2
. "$(dirname "$0")/../probe-launch.sh"
# START_LOADED_DYLIB_GUARD
# Guard the guest's libsystem_kernel.dylib: the staging cache must match the slot overlay by
# md5; the verified line is duplicated into the probe's run log, a mismatch stops before launch.
. "$(dirname "$0")/../loaded-dylib-check.sh"
_LOADED_DYLIB_LINE=$(check_loaded_dylib) || { echo "$_LOADED_DYLIB_LINE" >&2; exit 1; }
echo "$_LOADED_DYLIB_LINE"
# END_LOADED_DYLIB_GUARD
LOG="${BD}/ptattach-probe.log"
before=$(pgrep -x darlingserver | tr "\n" " ")
: > "${LOG}"
printf '%s\n' "$_LOADED_DYLIB_LINE" >> "${LOG}"
( sudo timeout -k 5 $((WAIT+30)) env "DARLING_SRC_DIR=${SRC}" "DARLING_OVERLAY=${OD}" "DARLING_BUILD_DIR=${BD}" \
    "DARLING_TEST_BINARY=ptattach-probe-macho" $([ "${STAGE_GATE_KEEP_STAGED:-}" = 1 ] && echo DARLING_KEEP_LOCAL=1 || echo DARLING_SMOKE_REFRESH=1) "${BD}/launch-dynamic" >>"${LOG}" 2>&1 & )
i=0
while [ "$i" -lt "$WAIT" ]; do
    grep -qa "PROBE-OK\|PROBE-FAIL\|FATAL signal\|Terminating due to uncaught" "${LOG}" 2>/dev/null && break
    sleep 1; i=$((i+1))
done
sleep 1
for p in $(pgrep -x darlingserver); do
    case " $before " in *" $p "*) ;; *) sudo kill -9 "$p" 2>/dev/null ;; esac
done
for g in $(pgrep -f "mldr-real/mldr .*ptattach-probe-macho"); do sudo kill -9 "$g" 2>/dev/null; done
probe_server_gate "$LOG" "PTATTACH fail"
echo "log=$LOG" >&2
L=$(grep -a "^PTATTACH" "$LOG" | head -1)
if [ -z "$L" ]; then echo "PTATTACH fail calls=0 fail=0 (no result line)"; exit 1; fi
echo "$L"
case "$L" in "PTATTACH pass"*) exit 0 ;; *) exit 1 ;; esac
