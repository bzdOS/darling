#!/bin/sh
# copy-probe-run.sh - one darlingserver start proving the LIBEXEC->prefix start copy:
#   legacy mode (DARLING_BUILT_TREE!=1): a planted prefix artifact at a built-artifact path
#     is overwritten by the installed copy (source mtime newer);
#   built-tree mode (DARLING_BUILT_TREE=1): the planted artifact survives and the server
#     prints the skip line instead of copying.
# usage: copy-probe-run.sh SUFFIX BUILT_FLAG TIMEOUT
#   SUFFIX     part of the log name (copyprobe-SUFFIX.log in DARLING_BUILD_DIR)
#   BUILT_FLAG 0 = legacy copy path, 1 = built tree
#   TIMEOUT    per-run wall limit for launch-dynamic (default 40)
# Required env: DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR (as for launch-dynamic).
# Evidence lines: marker md5 before/after against the installed mldr, skip-line count,
# guest-exit count; probe-rc is probe_launch's status (reaped by probe_owned_kill).
S=$1; BUILT=$2; T=${3:-40}
: "${DARLING_SRC_DIR:?}" "${DARLING_OVERLAY:?}" "${DARLING_BUILD_DIR:?}"
. "$DARLING_SRC_DIR/build-freebsd/dserver-prefix.sh"
dsp_new || exit 1
LOG=$DARLING_BUILD_DIR/copyprobe-$S.log
[ -e "$LOG" ] && { echo "exists $LOG"; exit 1; }
. "$DARLING_SRC_DIR/build-freebsd/probe-launch.sh"
INSTALLED_LIBEXEC=${DARLING_INSTALLED_LIBEXEC:-/usr/local/libexec/darling/usr/libexec/darling}
MARK=$DARLING_PREFIX/usr/libexec/darling/mldr
mkdir -p "$(dirname "$MARK")" || exit 1
printf 'copy-probe: planted built-tree artifact\n' > "$MARK"
touch -t 202001010000 "$MARK"
BEFORE=$(md5 -q "$MARK")
if [ "$BUILT" = "1" ]; then
	EXTRA="DARLING_BUILT_TREE=1 DARLING_DYLD_ROOT=$DARLING_OVERLAY DARLING_VCHROOT=$DARLING_OVERLAY"
else
	EXTRA="DARLING_BUILT_TREE=0"
fi
START=$(date +%s)
probe_launch "$LOG" "$T" "GUEST-EXIT" /usr/local/bin/sudo -n env DARLING_PREFIX="$DARLING_PREFIX" DARLING_SRC_DIR="$DARLING_SRC_DIR" \
	DARLING_OVERLAY="$DARLING_OVERLAY" DARLING_BUILD_DIR="$DARLING_BUILD_DIR" \
	DARLING_TEST_BINARY=hello-dynamic-macho DARLING_TEST_ARGS="" \
	DARLING_KEEP_LOCAL=1 $EXTRA \
	timeout -k 5 "$(probe_outer_limit "$T")" "$DARLING_BUILD_DIR/launch-dynamic"
RC=$?
probe_owned_kill
probe_server_gate "$LOG" "copy-probe FAIL"
DUR=$(( $(date +%s) - START ))
AFTER=MISSING
[ -f "$MARK" ] && AFTER=$(md5 -q "$MARK")
SKIP=$(grep -ac "skipping LIBEXEC_PATH->prefix copy" "$LOG")
GUEST=$(grep -ac "GUEST-EXIT" "$LOG")
echo "copy-probe suffix=$S built=$BUILT probe-rc=$RC dur=${DUR}s"
echo "marker-md5 before=$BEFORE after=$AFTER installed-mldr=$(md5 -q "$INSTALLED_LIBEXEC/mldr" 2>/dev/null || echo MISSING)"
echo "skip-line count=$SKIP guest-exit lines=$GUEST"
