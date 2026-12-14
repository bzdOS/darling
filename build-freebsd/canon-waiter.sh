#!/bin/sh
# canon-waiter.sh - wait for the disk window (ms/w<50 AND qlen<=4, 3 fresh samples in a row), then run ONE
# canon Chrome series and stamp the acceptance evidence into the log.
# Ceiling 180 min: no window -> "окна не было" line and exit.
# Usage: canon-waiter.sh <log> [prefix]               full run: wait, run the series, stamp the summary
#        canon-waiter.sh --summary-only <prefix> [N]   stamp the summary of an existing run (default run 1)
# Env: SLOT_DIR  slot root (default: the current directory); SRC=$SLOT_DIR/src, BD=$SLOT_DIR/build, OD=$SLOT_DIR/overlay
#      PREFIX    series prefix (the second argument of a full run too; default canon1012o)
#      DISK_DEV  disk for the window check (default vtbd0)
#      CHROME_APP  the staged CfT app bundle (default /opt/darling/chrome-cft/...); a missing path is
#                  refused before the disk window is awaited, so a series number is never spent on it
#      PREFLIGHT_*  passed through to the series as before
# The summary counters are grepped from the INTERNAL chrome-sr-<prefix><N>.log of the same run, never from the
# wrapper log: CSR=CHECK-SITE-RESUME, DEATH=SIGTRAP-AUDIT-DEATH, DELIVER=SIGTRAP-AUDIT-DELIVER. A wrapper log
# whose own numbers disagree gets MISMATCH-CSR / MISMATCH-DEATH / MISMATCH-DELIVER.
# Exit: 0 when the internal log exists (the stamp is printed), 1 when it is missing (the caller retries the series).
set -u
SLOT_DIR=${SLOT_DIR:-$(pwd)}
SRC=$SLOT_DIR/src
BD=$SLOT_DIR/build
OD=$SLOT_DIR/overlay
DEV=${DISK_DEV:-vtbd0}
MSW_MAX=50
QLEN_MAX=4
STREAK_NEED=3
CEIL_MIN=180
T=180
SUM_ONLY=0
case ${1:-} in
--summary-only) SUM_ONLY=1; shift;;
esac
if [ "$SUM_ONLY" = 1 ]; then
	PREFIX=${1:?prefix}
	RUN=${2:-1}
else
	LOG=${1:?log path}
	PREFIX=${2:-canon1012o}
	RUN=1
fi

# START_CANON_SUMMARY
# Contract: summary PREFIX [N] prints the acceptance stamp for run N (default 1) of a series prefix: PROVENANCE
# git_head (the run's own git_head from the internal log, else rev-parse of SRC), the mldr installed/build
# comparison, the error count, the CSR/DEATH/DELIVER counters grepped from the INTERNAL
# chrome-sr-<prefix><N>.log of that run, and one MISMATCH-<counter> line per counter where the wrapper log's own
# claim disagrees with the internal count. Returns 1 when the internal log does not exist (nothing to stamp),
# 0 otherwise. Reads logs only; writes nothing.
_cat_log() { # file -> its text (xzcat for .xz)
	case $1 in
	*.xz) xzcat "$1";;
	*) cat "$1";;
	esac
}
_claim() { # wrapper-log marker -> the wrapper's own count, empty when it makes no claim
	_line=$(grep -a -E "^$2" "$1" 2>/dev/null | tail -1)
	[ -n "$_line" ] || return 0
	_n=$(printf '%s\n' "$_line" | sed -n 's/.*[^0-9]\([0-9][0-9]*\)[^0-9]*$/\1/p')
	printf '%s\n' "${_n:-0}"
}
summary() {
	_P=$1
	_N=${2:-1}
	_PL="$BD/chrome-sr-${_P}${_N}.log"
	[ -f "$_PL" ] || _PL="$_PL.xz"
	if [ ! -f "$_PL" ]; then
		echo "PROVENANCE git_head=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || echo unknown) prefix=$_P run=$_N"
		echo "CHECK per-run log $_PL missing"
		return 1
	fi
	_GH=$(_cat_log "$_PL" | sed -n 's/^PROVENANCE git_head=\([^ ]*\).*/\1/p' | head -1)
	[ -n "$_GH" ] || _GH=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || echo unknown)
	echo "PROVENANCE git_head=$_GH prefix=$_P run=$_N"
	_cat_log "$_PL" | grep -a -m4 -E '^PROVENANCE mldr_(installed|build)=|^GUARD-FAIL'
	_mi=$(_cat_log "$_PL" | sed -n 's/^PROVENANCE mldr_installed=\([^ ]*\).*/\1/p' | head -1)
	_mb=$(_cat_log "$_PL" | sed -n 's/^PROVENANCE mldr_build=\([^ ]*\).*/\1/p' | head -1)
	if [ -n "$_mi" ] && [ "$_mi" = "$_mb" ]; then
		echo "CHECK mldr_installed==mldr_build yes ($_mi)"
	else
		echo "CHECK mldr_installed==mldr_build no (installed=${_mi:-none} build=${_mb:-none})"
	fi
	echo "CHECK errorgen=$(_cat_log "$_PL" | grep -a -c 'error generated')"
	_csr=$(_cat_log "$_PL" | grep -a -c 'CHECK-SITE-RESUME')
	_death=$(_cat_log "$_PL" | grep -a -c 'SIGTRAP-AUDIT-DEATH')
	_deliver=$(_cat_log "$_PL" | grep -a -c 'SIGTRAP-AUDIT-DELIVER')
	echo "COUNTERS CSR=$_csr DEATH=$_death DELIVER=$_deliver (internal $_PL)"
	_WL="$BD/chrome-wl-${_P}${_N}.log"
	[ -f "$_WL" ] || _WL="$BD/chrome-wl-${_P}.log"
	if [ -f "$_WL" ]; then
		_w=$(_claim "$_WL" CHECK-SITE-RESUME)
		[ -z "$_w" ] || [ "$_w" = "$_csr" ] || echo "MISMATCH-CSR wrapper=$_w internal=$_csr"
		_w=$(_claim "$_WL" SIGTRAP-AUDIT-DEATH)
		[ -z "$_w" ] || [ "$_w" = "$_death" ] || echo "MISMATCH-DEATH wrapper=$_w internal=$_death"
		_w=$(_claim "$_WL" SIGTRAP-AUDIT-DELIVER)
		[ -z "$_w" ] || [ "$_w" = "$_deliver" ] || echo "MISMATCH-DELIVER wrapper=$_w internal=$_deliver"
		echo "CHECK wrapper log $_WL"
	else
		echo "CHECK wrapper log $_WL missing (mismatch not checked)"
	fi
	echo "CHECK per-run log $_PL"
	return 0
}
# END_CANON_SUMMARY

if [ "$SUM_ONLY" = 1 ]; then
	summary "$PREFIX" "$RUN"
	exit $?
fi

export DARLING_SRC_DIR="$SRC" DARLING_BUILD_DIR="$BD" DARLING_OVERLAY="$OD"
export CHROME_APP=${CHROME_APP:-"/opt/darling/chrome-cft/chrome-mac-x64/Google Chrome for Testing.app"}
if [ ! -d "$CHROME_APP" ]; then
	echo "SERIES-ABORT reason=chrome-app path=\"$CHROME_APP\" (set CHROME_APP to the staged CfT bundle)"
	echo "CANON-EXIT rc=1 $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	exit 1
fi
export PREFLIGHT_DISK_DEV=$DEV PREFLIGHT_DISK_MSW_START=$MSW_MAX PREFLIGHT_DISK_QLEN_MAX=$QLEN_MAX PREFLIGHT_DISK_MSW_STOP=200
exec >>"$LOG" 2>&1
echo "WAITER start $(date -u +%Y-%m-%dT%H:%M:%SZ) ceiling=${CEIL_MIN}min window=ms/w<$MSW_MAX qlen<=$QLEN_MAX x$STREAK_NEED prefix=$PREFIX pid=$$"
START=$(date +%s)
streak=0
while :; do
	now=$(date +%s)
	if [ $((now - START)) -ge $((CEIL_MIN * 60)) ]; then
		echo "CEILING ${CEIL_MIN}min reached, окна не было"
		echo "CANON-EXIT rc=none $(date -u +%Y-%m-%dT%H:%M:%SZ)"
		exit 0
	fi
	# fresh sample: skip iostat's first (since-boot) report, take the 2nd
	pair=$(iostat -x -w 1 -c 2 "$DEV" 2>/dev/null | awk -v d="$DEV" '$1==d{n++; if (n>1) print $7, $10}')
	msw=${pair% *}
	ql=${pair#* }
	open=$(awk -v m="${msw:-x}" -v q="${ql:-x}" -v M=$MSW_MAX -v Q=$QLEN_MAX \
		'BEGIN{ if (m ~ /^[0-9]+$/ && q ~ /^[0-9]+$/ && m+0<M && q+0<=Q) print 1; else print 0 }')
	if [ "$open" = 1 ]; then streak=$((streak + 1)); else streak=0; fi
	echo "$(date -u +%H:%M:%S) ms/w=${msw:-?} qlen=${ql:-?} streak=$streak"
	[ "$streak" -ge "$STREAK_NEED" ] && break
	sleep 5
done
echo "WINDOW-OPEN $(date -u +%Y-%m-%dT%H:%M:%SZ)"
git -C "$SRC" fetch /opt/darling/src pr-arm64
git -C "$SRC" merge --ff-only FETCH_HEAD || {
	trunk_sha=$(git -C /opt/darling/src rev-parse pr-arm64)
	slot_sha=$(git -C "$SRC" rev-parse HEAD)
	echo "SLOT-SYNC-FAIL trunk=$trunk_sha slot=$slot_sha"
	exit 1
}
echo "PROVENANCE git_head=$(git -C "$SRC" rev-parse HEAD) slot=$(basename "$SLOT_DIR")"
sh "$SRC/build-freebsd/chrome-series.sh" "$PREFIX" 1 "$T"
RC=$?
echo "CANON-EXIT rc=$RC $(date -u +%Y-%m-%dT%H:%M:%SZ)"
summary "$PREFIX" "$RUN"
