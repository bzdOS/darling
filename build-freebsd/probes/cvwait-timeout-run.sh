#!/bin/sh
# cvwait-timeout-run.sh - run cvwait-timeout-probe-macho under launch-dynamic and print one verdict line:
#   CVWAIT-TIMEOUT-VERDICT rc=%s errno=%s elapsed_ms=%s timeout_ms=%s verdict=%s
# (the raw probe line is echoed as-is before it). The probe's own line is the acceptance artifact.
# Usage: sh build-freebsd/probes/cvwait-timeout-run.sh [wait-secs]   Env: DARLING_SRC_DIR, DARLING_OVERLAY, DARLING_BUILD_DIR.
# Stops only the darlingserver/mldr pids it started (by pid).
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"
WAIT="${1:-240}"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
[ -f "${SRC}/tests/cvwait-timeout-probe-macho" ] || { echo "FATAL: build it with probes/cvwait-timeout-build.sh" >&2; exit 2; }
. "$(dirname "$0")/../series-guard.sh"; series_guard || exit 2
. "$(dirname "$0")/../probe-launch.sh" # probe_server_end
XDG=$(mktemp -d /tmp/cvwait-timeout-xdg.XXXXXX); chmod 700 "$XDG"
LOG="${BD}/cvwait-timeout-probe.log"
before=$(pgrep -x darlingserver | tr "\n" " ")
: > "${LOG}"
( sudo timeout -k 5 $((WAIT+30)) env XDG_RUNTIME_DIR="$XDG" "DARLING_SRC_DIR=${SRC}" "DARLING_OVERLAY=${OD}" "DARLING_BUILD_DIR=${BD}" \
    "DARLING_TEST_BINARY=cvwait-timeout-probe-macho" DARLING_SMOKE_REFRESH=1 "${BD}/launch-dynamic" >>"${LOG}" 2>&1 & )
i=0
while [ "$i" -lt "$WAIT" ]; do
    grep -qa "CVWAIT-TIMEOUT-PROBE\|PROBE-FAIL\|FATAL signal\|Terminating due to uncaught" "${LOG}" 2>/dev/null && break
    sleep 1; i=$((i+1))
done
sleep 2
alive=n
for p in $(pgrep -x darlingserver); do
    case " $before " in *" $p "*) ;; *) alive=y ;; esac
done
for p in $(pgrep -x darlingserver); do
    case " $before " in *" $p "*) ;; *) probe_server_end "$p" ;; esac
done
for g in $(pgrep -f "mldr-real/mldr .*cvwait-timeout-probe-macho"); do sudo kill -9 "$g" 2>/dev/null; done
rmdir "$XDG" 2>/dev/null
echo "log=$LOG" >&2
S=$(grep -a "^CVWAIT-TIMEOUT-PROBE" "$LOG" | head -1)
if [ -z "$S" ]; then
    echo "CVWAIT-TIMEOUT-VERDICT no-probe-line server_alive=$alive"
    exit 1
fi
echo "$S"
RC=$(echo "$S" | sed -n 's/.*rc=\([-0-9]*\).*/\1/p')
ER=$(echo "$S" | sed -n 's/.*errno=\([-0-9]*\).*/\1/p')
EL=$(echo "$S" | sed -n 's/.*elapsed_ms=\([-0-9]*\).*/\1/p')
TM=$(echo "$S" | sed -n 's/.*timeout_ms=\([-0-9]*\).*/\1/p')
VD=$(echo "$S" | sed -n 's/.*verdict=\([a-zA-Z0-9-]*\).*/\1/p')
echo "CVWAIT-TIMEOUT-VERDICT rc=$RC errno=$ER elapsed_ms=$EL timeout_ms=$TM verdict=$VD server_alive=$alive"
[ "$VD" = "timeout-taken-as-success" ] || [ "$VD" = "rc-is-ETIMEDOUT" ]
