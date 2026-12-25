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
probe_launch "$LOG" "$WAIT" "FSOPS-VERDICT\|GUEST-EXIT pid=" sudo timeout -k 5 "$(probe_outer_limit "$WAIT")" env "DARLING_SRC_DIR=${SRC}" "DARLING_OVERLAY=${OD}" "DARLING_BUILD_DIR=${BD}" \
    "DARLING_TEST_BINARY=fsops-probe-macho" $([ "${STAGE_GATE_KEEP_STAGED:-}" = 1 ] && echo DARLING_KEEP_LOCAL=1 || echo DARLING_SMOKE_REFRESH=1) ${PROBE_ENV} ${DSERVER_LOG_LEVEL:+"DSERVER_LOG_LEVEL=${DSERVER_LOG_LEVEL}"} \
    ${BD}/launch-dynamic
probe_owned_kill
. "$(dirname "$0")/fsops-verdict-report.sh"
# No verdict: the next run truncates $LOG, so keep a copy of this one first. The
# copy is made before the crash gate can exit, so a crashed server keeps its log.
FSOPS_FAIL_LOG=
if ! grep -qa 'FSOPS-VERDICT' "$LOG" 2>/dev/null; then
	FSOPS_FAIL_LOG="${BD}/fsops-probe.fail-$(date +%Y%m%d-%H%M%S).log"
	cp -p "$LOG" "$FSOPS_FAIL_LOG" 2>/dev/null || FSOPS_FAIL_LOG=
fi
export FSOPS_FAIL_LOG
probe_server_gate "$LOG" "FSOPS-VERDICT FAIL"
fsops_verdict_report "$LOG"
exit $?
