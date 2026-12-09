#!/bin/sh
# cg-databind-probe driver: binds _kCGColorSpaceITUR_2100_PQ as a data import from CoreGraphics
# (variant (b), one hypothesis), with a data control (_kCGColorSpaceDisplayP3) and a functional
# control (CGColorSpaceCreateDeviceRGB). Builds tests/cg-databind-probe-macho and runs it under
# launch-dynamic. Usage: sh build-freebsd/run-cg-databind-probe.sh [wait-secs]
# Env: DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR
# Prints PROVENANCE first, then BIND-* lines; exit 0 when the PQ line is ok=1, 1 otherwise.
# Only the darlingserver processes this run started are stopped (by pid); a pre-existing one is left alone.
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"; WAIT="${1:-60}"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
T=cg-databind-probe-macho
LOG="$BD/cg-databind-probe-$(date +%m%d-%H%M%S).log"
[ -f "$SRC/tests/$T" ] || { echo "FATAL: build it with build-cg-databind-probe.sh" >&2; exit 2; }
{
    echo "PROVENANCE git_head=$(git -C "$SRC" rev-parse HEAD) mldr_installed=$(md5 -q /usr/local/libexec/darling/usr/libexec/darling/mldr 2>/dev/null) mldr_build=$(md5 -q "$BD/dserver/mldr-real/mldr") src=$SRC bd=$BD ovl=$OD"
} > "$LOG"
sudo -n env DARLING_SRC_DIR="$SRC" DARLING_OVERLAY="$OD" DARLING_BUILD_DIR="$BD" \
	DARLING_TEST_BINARY="$T" \
	DARLING_STAGING_TREES='System/Library/Frameworks:System/Library/PrivateFrameworks:usr/lib' \
	DARLING_SMOKE_REFRESH=1 \
	"$BD/launch-dynamic" >> "$LOG" 2>&1 &
PID=$!
i=0
while [ "$i" -lt "$WAIT" ]; do
	grep -qaE "BIND-DATA sym=kCGColorSpaceITUR_2100_PQ|FATAL signal|GUEST-EXIT" "$LOG" 2>/dev/null && break
	kill -0 "$PID" 2>/dev/null || break
	sleep 1; i=$((i+1))
done
wait "$PID" 2>/dev/null
echo "log=$LOG"
grep -a "^PROVENANCE\|^BIND-" "$LOG"
grep -qa "^BIND-DATA sym=kCGColorSpaceITUR_2100_PQ ok=1" "$LOG" && exit 0
exit 1
