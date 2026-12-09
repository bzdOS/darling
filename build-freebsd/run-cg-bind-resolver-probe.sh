#!/bin/sh
# cg-bind-resolver-probe driver: tests two-level bind of kCGColorSpaceITUR_2100_PQ from CoreGraphicsExtras.dylib
# Builds tests/cg-bind-resolver-probe-macho and runs it under launch-dynamic.
# Usage: sh build-freebsd/run-cg-bind-resolver-probe.sh [wait-secs]    Env: DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR
# Prints BIND_PROBE lines and a final "BIND_PROBE RESULT ok|FAIL"; exit 0 on ok, 1 otherwise.
# Only the darlingserver processes this run started are stopped (by pid); a pre-existing one is left alone.
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"; WAIT="${1:-60}"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
T=cg-bind-resolver-probe-macho
LOG="$BD/cg-bind-resolver-probe-$(date +%m%d-%H%M%S).log"
[ -f "$SRC/tests/$T" ] || { echo "FATAL: build it with build-cg-bind-resolver-probe.sh" >&2; exit 2; }
{
    echo "PROVENANCE git_head=$(git -C "$SRC" rev-parse HEAD) mldr_installed=$(md5 -q /usr/local/libexec/darling/usr/libexec/darling/mldr) mldr_build=$(md5 -q "$BD/dserver/mldr-real/mldr") src=$SRC bd=$BD ovl=$OD"
} > "$LOG"
sudo -n env DARLING_SRC_DIR="$SRC" DARLING_OVERLAY="$OD" DARLING_BUILD_DIR="$BD" \
	DARLING_TEST_BINARY="$T" \
	DARLING_STAGING_TREES='System/Library/Frameworks:System/Library/PrivateFrameworks:usr/lib' \
	DARLING_SMOKE_REFRESH=1 \
	"$BD/launch-dynamic" >> "$LOG" 2>&1 &
PID=$!
i=0
while [ "$i" -lt "$WAIT" ]; do
	grep -qa "BIND_PROBE RESULT\|FATAL signal\|GUEST-EXIT\|launch\] GUEST-EXIT" "$LOG" 2>/dev/null && break
	kill -0 "$PID" 2>/dev/null || break
	sleep 1; i=$((i+1))
done
wait "$PID" 2>/dev/null
echo "log=$LOG"
grep -a "^BIND_PROBE" "$LOG"
if grep -qa "^BIND_PROBE RESULT ok" "$LOG" && ! grep -qa "^BIND_PROBE RESULT FAIL" "$LOG"; then echo "BIND_PROBE RESULT ok"; exit 0; fi
echo "BIND_PROBE RESULT FAIL"; exit 1
