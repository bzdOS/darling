#!/bin/sh
# run-fsops-probe.sh - run fsops-probe-macho (SQLite-style file system calls)
# under launch-dynamic. One-line verdict:  FSOPS-VERDICT pass|FAIL n=<checks> bad=<failed> [names].
# Usage: sh build-freebsd/run-fsops-probe.sh [wait-secs]
#   Env: DARLING_SRC_DIR, DARLING_OVERLAY, DARLING_BUILD_DIR; DSERVER_LOG_LEVEL=debug for a server log.
# The server is stopped by pid (never pkill).
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"
WAIT="${1:-120}"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
[ -f "${SRC}/tests/fsops-probe-macho" ] || { echo "FATAL: build it with build-fsops-probe.sh" >&2; exit 2; }
. "$(dirname "$0")/series-guard.sh"; series_guard || exit 2
. "$(dirname "$0")/probe-launch.sh" # probe_server_end
LOG="${BD}/fsops-probe.log"
: > "$LOG"
before=$(pgrep -x darlingserver | tr "\n" " ")
( sudo timeout -k 5 $((WAIT+30)) env "DARLING_SRC_DIR=${SRC}" "DARLING_OVERLAY=${OD}" "DARLING_BUILD_DIR=${BD}" \
    "DARLING_TEST_BINARY=fsops-probe-macho" $([ "${STAGE_GATE_KEEP_STAGED:-}" = 1 ] && echo DARLING_KEEP_LOCAL=1 || echo DARLING_SMOKE_REFRESH=1) ${PROBE_ENV} ${DSERVER_LOG_LEVEL:+"DSERVER_LOG_LEVEL=${DSERVER_LOG_LEVEL}"} \
    "${BD}/launch-dynamic" >>"${LOG}" 2>&1 & )
i=0
while [ "$i" -lt "$WAIT" ]; do
    grep -qa "FSOPS-VERDICT\|FATAL signal\|Terminating due to uncaught" "${LOG}" 2>/dev/null && break
    sleep 1; i=$((i+1))
done
sleep 1
for p in $(pgrep -x darlingserver); do
    case " $before " in *" $p "*) ;; *) probe_server_end "$p" ;; esac
done
for g in $(pgrep -f "mldr-real/mldr .*fsops-probe-macho"); do sudo kill -9 "$g" 2>/dev/null; done
. "$(dirname "$0")/fsops-verdict-report.sh"
# No verdict: the next run truncates $LOG, so keep a copy of this one first. The
# truncate above stays synchronous in the parent (the child only appends).
FSOPS_FAIL_LOG=
if ! grep -qa 'FSOPS-VERDICT' "$LOG" 2>/dev/null; then
	FSOPS_FAIL_LOG="${BD}/fsops-probe.fail-$(date +%Y%m%d-%H%M%S).log"
	cp -p "$LOG" "$FSOPS_FAIL_LOG" 2>/dev/null || FSOPS_FAIL_LOG=
fi
export FSOPS_FAIL_LOG
probe_server_gate "$LOG" "FSOPS-VERDICT FAIL"
fsops_verdict_report "$LOG"
exit $?
