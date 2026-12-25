#!/bin/sh
# stage-once-test.sh - checks the STAGE-ONCE logic of stage-gate.sh on a fake overlay. No probe, no gate, no Darling start.
#   Prints one line:  STAGE-ONCE-TEST pass|fail [failed checks]      exit 0 on pass.
# Covers: md5 snapshot/check of the staged overlay files (probe binaries *-macho excluded; changed file and missing file -> FAIL line
# "STAGED-MUTATED FAIL staged tree mutated" and a failing stage_fail), the orphan report (new launch-dynamic/mldr/darlingserver pids ->
# PROBE-ORPHAN FAIL with pid and ps line; probe calls and ps are stubbed), that every probe script launches with the conditional
# env word (DARLING_SMOKE_REFRESH=1 when STAGE_GATE_KEEP_STAGED is unset) and sets neither variable any other way, that the
# guarded probes still call series_guard, and sh -n of the scripts.
# Env: DARLING_BUILD_DIR (default /opt/darling/build; the fake overlay lives in $DARLING_BUILD_DIR/scratch, never in the staged overlay).
HERE=$(cd "$(dirname "$0")" && pwd)
BD="${DARLING_BUILD_DIR:-/opt/darling/build}"; GATE="$HERE/stage-gate.sh"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
mkdir -p "$BD/scratch" || { echo "STAGE-ONCE-TEST fail no-scratch"; exit 1; }
T=$(mktemp -d "$BD/scratch/stage-once-test.XXXXXX") || { echo "STAGE-ONCE-TEST fail mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT
TMPDIR="$T"; export TMPDIR
bad=""; ck() { # name rc-of-the-condition(0 = ok)
	[ "$2" = 0 ] || bad="$bad $1"
}
PROBES="run-fsops-probe.sh run-fork-fail-probe.sh run-coretext-probe.sh font-families-probe.sh font-metrics-probe.sh font-resolve-probe.sh probes/ptattach-run.sh probes/psynch-ring-run.sh probes/catx-kvc-run.sh probes/imageio-run.sh syscall482-probe.sh port-construct-probe.sh run-dserver-survive-probe.sh vm-map-write-probe.sh"

# --- helpers from the gate
sed -n '/^# BEGIN stage-once helpers/,/^# END stage-once helpers/p' "$GATE" >"$T/helpers.sh"
[ -s "$T/helpers.sh" ]; ck helpers-extract $?
STAGE_FAILED=0; stage_fail() { STAGE_FAILED=1; }
. "$T/helpers.sh"

# --- fake overlay: files, one with a blank in its name, a probe binary
SO="$T/overlay"; mkdir -p "$SO/usr/lib" "$SO/System/Library/Frameworks/X.framework"
echo one >"$SO/usr/lib/libone.dylib"; echo two >"$SO/System/Library/Frameworks/X.framework/X"
echo three >"$SO/usr/lib/with blank.dylib"; echo bin >"$SO/fsops-probe-macho"
SLIST="$T/list"; SBASE="$T/base"; SAFTR="$T/aftr"
stage_snapshot; ck snapshot $?
[ "$(wc -l <"$SLIST" | tr -d ' ')" = 3 ]; ck list-excludes-macho $?

# probes only touch the test binary, add a file, rewrite a file with identical bytes: no mutation
echo bin2 >"$SO/fsops-probe-macho"; echo extra >"$SO/usr/lib/new.dylib"; cat "$SO/usr/lib/libone.dylib" >"$SO/usr/lib/libone.dylib.t"; mv "$SO/usr/lib/libone.dylib.t" "$SO/usr/lib/libone.dylib"
out=$(stage_check); rc=$?; [ "$rc" = 0 ] && case "$out" in "STAGED-MUTATED pass files=3") true;; *) false;; esac; ck check-pass $?

# changed file
echo changed >"$SO/usr/lib/libone.dylib"
out=$(stage_check); rc=$?; [ "$rc" = 1 ] && case "$out" in "STAGED-MUTATED FAIL staged tree mutated"*libone*) true;; *) false;; esac; ck check-changed-fails $?
STAGE_FAILED=0; stage_check >/dev/null || stage_fail; [ "$STAGE_FAILED" = 1 ]; ck mutation-sets-gate-red $?
echo one >"$SO/usr/lib/libone.dylib"; stage_check >/dev/null; ck check-restored-passes $?
# missing file (also the one with the blank)
rm "$SO/usr/lib/with blank.dylib"
out=$(stage_check); rc=$?; [ "$rc" = 1 ] && case "$out" in "STAGED-MUTATED FAIL staged tree mutated"*) true;; *) false;; esac; ck check-missing-fails $?

# the gate wires it: message, line name, rc path
grep -q 'STAGED-MUTATED FAIL staged tree mutated' "$GATE"; ck gate-has-message $?
grep -q 'stage_check || { echo "STAGECHK FAIL staged-mutated=FAIL' "$GATE"; ck gate-wires-check $?
grep -q 'STAGE_GATE_KEEP_STAGED=1; export STAGE_GATE_KEEP_STAGED' "$GATE"; ck gate-exports-keep $?
grep -q '^EXTRA_IMAGES=.*System/Library/Frameworks/AppKit.framework/Versions/C/AppKit' "$GATE"; ck gate-gates-appkit $?

# --- orphan report with a stubbed ps
PSF="$T/ps.txt"; STAGE_GATE_PS_CMD="cat '$PSF'"; STAGE_GATE_ORPHAN_WAIT=0; export STAGE_GATE_PS_CMD STAGE_GATE_ORPHAN_WAIT
echo "$$ 1 Tue Nov 18 10:00:00 2026 sh sh the-gate" >"$PSF"
echo "100 1 Tue Nov 18 10:00:00 2026 launch-dynamic /x/launch-dynamic" >>"$PSF"
echo "300 1 Tue Nov 18 10:00:00 2026 something-else /usr/bin/something-else" >>"$PSF"
orphan_begin; ck orphan-begin $?
out=$(orphan_check FSOPS "$_OPRE"); rc=$?; [ "$rc" = 0 ] && [ -z "$out" ]; ck orphan-none-new-ok $?
echo "200 100 Tue Nov 18 10:01:00 2026 mldr /x/mldr-real/mldr /tmp/y/probe-macho" >>"$PSF"
out=$(orphan_check FSOPS "$_OPRE"); rc=$?
[ "$rc" = 1 ] && case "$out" in *"PROBE-ORPHAN FAIL FSOPS pids=200 "*"PROBE-ORPHAN-PS 200 100 "*mldr-real/mldr*) true;; *) false;; esac; ck orphan-reported $?
STAGE_FAILED=0; orphan_end FSOPS >/dev/null; [ "$STAGE_FAILED" = 1 ]; ck orphan-sets-gate-red $?
echo "$$ 1 Tue Nov 18 10:00:00 2026 sh sh the-gate" >"$PSF"; orphan_begin; STAGE_FAILED=0; orphan_end FSOPS >/dev/null; ck orphan-clean-ok $?; [ "$STAGE_FAILED" = 0 ]; ck orphan-clean-not-red $?
echo "400 1 Tue Nov 18 10:00:00 2026 sh sh build-darlingserver.sh launch-dynamic mldr-real/mldr" >>"$PSF"
out=$(orphan_pids); [ -z "$out" ]; ck orphan-told-by-name-not-arguments $?
: >"$PSF"; orphan_begin; out=$(orphan_check FSOPS "$_OPRE"); rc=$?; rm -f "$_OPRE"
[ "$rc" = 1 ] && case "$out" in "PROBE-ORPHAN FAIL FSOPS the process list does not show the gate itself"*) true;; *) false;; esac; ck orphan-blind-list-fails $?
# the real process list: a program which is left behind is found by the command the gate runs, and nothing else is stubbed
cp /bin/sleep "$T/launch-dynamic" && chmod 755 "$T/launch-dynamic"; ck orphan-real-program $?
(unset STAGE_GATE_PS_CMD; orphan_list_sees); ck orphan-real-list-sees-the-gate $?
(	unset STAGE_GATE_PS_CMD; orphan_begin
	"$T/launch-dynamic" 60 & _left=$!
	_i=0; while [ "$(ps -o comm= -p $_left)" != launch-dynamic ] && [ $_i -lt 100 ]; do sleep 0.1; _i=$((_i+1)); done
	out=$(orphan_check FSOPS "$_OPRE"); rc=$?; kill $_left; wait $_left 2>/dev/null; rm -f "$_OPRE"
	[ "$rc" = 1 ] && case "$out" in *"PROBE-ORPHAN-PS "*" $_left "*|*"PROBE-ORPHAN-PS $_left "*) true;; *) echo "$out" >&2; false;; esac
); ck orphan-real-left-behind-reported $?
grep -q 'orphan_begin' "$GATE" && grep -q 'orphan_end "\$1"' "$GATE"; ck gate-calls-orphan $?

# --- probe launches: the env word is conditional, no other refresh/keep assignment gets past it, series_guard is still called
CMD='$([ "${STAGE_GATE_KEEP_STAGED:-}" = 1 ] && echo DARLING_KEEP_LOCAL=1 || echo DARLING_SMOKE_REFRESH=1)'
(unset STAGE_GATE_KEEP_STAGED; [ "$(eval "echo $CMD")" = "DARLING_SMOKE_REFRESH=1" ]); ck env-word-unset $?
(STAGE_GATE_KEEP_STAGED=0; [ "$(eval "echo $CMD")" = "DARLING_SMOKE_REFRESH=1" ]); ck env-word-zero $?
(STAGE_GATE_KEEP_STAGED=1; [ "$(eval "echo $CMD")" = "DARLING_KEEP_LOCAL=1" ]); ck env-word-keep $?
for f in $PROBES; do
	grep -qF -- "$CMD" "$HERE/$f"; ck "env-word:$f" $?
	! awk -v c="$CMD" '!/^[[:space:]]*#/ { while ((i = index($0, c))) $0 = substr($0, 1, i-1) substr($0, i+length(c)); print }' "$HERE/$f" | grep -qE 'DARLING_(SMOKE_REFRESH|KEEP_LOCAL)='; ck "env-word-only:$f" $?
done
for f in run-fsops-probe.sh run-fork-fail-probe.sh run-coretext-probe.sh probes/ptattach-run.sh probes/psynch-ring-run.sh probes/catx-kvc-run.sh run-dserver-survive-probe.sh vm-map-write-probe.sh; do
	grep -v '^[[:space:]]*#' "$HERE/$f" | grep -q 'series-guard\.sh"; series_guard || exit 2'; ck "series-guard:$f" $?
done
# the three restage scripts keep their refresh untouched
for f in cfinit-check.sh run-suspend-wake-probe.sh probes/suspend-run.sh; do
	! grep -q "STAGE_GATE_KEEP_STAGED" "$HERE/$f" && grep -q "DARLING_SMOKE_REFRESH=1" "$HERE/$f"; ck "restage-kept:$f" $?
done

# --- syntax
for f in stage-gate.sh stage-once-test.sh $PROBES; do sh -n "$HERE/$f" 2>/dev/null; ck "sh-n:$f" $?; done

if [ -z "$bad" ]; then echo "STAGE-ONCE-TEST pass"; exit 0; fi
echo "STAGE-ONCE-TEST fail$bad"; exit 1
