#!/bin/sh
# series-fail-reason-test.sh - fake-batch test of named SERIES-FAIL reasons (no guest, no sway, <10 s).
# usage: sh series-fail-reason-test.sh       -> SERIES-FAIL-REASON-TEST pass|fail
#        CHROME_SERIES_FAIL_NEGCTL=1 sh ...  -> negative control: with abort-file creation disabled,
#                                               the gate case must fall back to reason=no-inner-log.
# START_FAIL_REASON_TEST
H=$(cd "$(dirname "$0")" && pwd)
TD=$(mktemp -d "${TMPDIR:-/tmp}/series-fail-test.XXXXXX") || exit 1
export TD
trap 'rm -rf "$TD"' EXIT
S=$H/chrome-series.sh
[ "$CHROME_SERIES_FAIL_NEGCTL" = 1 ] && {
	sed 's/^SERIES_ABORT_FILE=$(mktemp.*/SERIES_ABORT_FILE=/' "$S" > "$TD/neg-series.sh"
	cmp -s "$S" "$TD/neg-series.sh" && { echo "SERIES-FAIL-REASON-TEST negctl fail (sed changed nothing)"; exit 1; }
	S=$TD/neg-series.sh
}
mkdir -p "$TD/bin" "$TD/src/build-freebsd" "$TD/app" "$TD/sum"
printf '#!/bin/sh\nexit 0\n' > "$TD/bin/ps"; chmod 755 "$TD/bin/ps"
cp "$H/series-count.sh" "$TD/src/build-freebsd/"
for f in env-preflight.sh stale-overlay-check.sh guest-images.sh core-wrap.sh keep-one-check.sh; do
	printf '#!/bin/sh\nexit 0\n' > "$TD/src/build-freebsd/$f"
done
printf '#!/bin/sh\n:\n' > "$TD/src/build-freebsd/tmp-run-sweep.sh"
cat > "$TD/src/build-freebsd/chrome-sr-batch.sh" <<'BATCH'
#!/bin/sh
sh "$CASE_BATCH"
BATCH
cat > "$TD/ab.sh" <<'AB'
. "$DARLING_SRC_DIR/build-freebsd/series-count.sh"
ab() { # reason stage [failed] - an aborted series; works with and without the fixed helper
	_ar=$1; _as=$2; _af=${3:-}
	if command -v series_abort >/dev/null 2>&1; then
		series_abort "$_ar" "$_as"
		[ -n "$_af" ] && series_abort_record failed "$_af"
		return 0
	fi
	echo "SERIES-ABORT reason=$_ar"
	if [ -n "${SERIES_ABORT_FILE:-}" ] && [ -f "$SERIES_ABORT_FILE" ]; then
		IFS= read -r _tok < "$SERIES_ABORT_FILE"
		[ "$_tok" = "token=$SERIES_ABORT_TOKEN" ] || return 0
		printf 'reason=%s\nstage=%s\n' "$_ar" "$_as" >> "$SERIES_ABORT_FILE"
		[ -n "$_af" ] && printf 'failed=%s\n' "$_af" >> "$SERIES_ABORT_FILE"
	fi
}
AB
ok=1; why=""; PIDS=""
run_case() { # name expect-reason expect-stage [expect-failed] [stale-setup]
	_cn=$1; _er=$2; _es=$3; _ef=${4:-}; _setup=${5:-}
	BD=$TD/bd-$_cn; mkdir -p "$BD/dserver/mldr-real" "$BD/dserver"
	: > "$BD/dserver/mldr-real/mldr"; : > "$BD/dserver/darlingserver"
	[ -z "$_setup" ] || eval "$_setup"
	CASE_BATCH=$TD/case-$_cn.sh
	{ printf '. "%s/ab.sh"\n' "$TD"; cat; } > "$CASE_BATCH"
	# nothing of the caller's: a series that runs this test exports settings of its own (EXPECT_MLDR_MD5 ends every case)
	(
		env -i PATH="$TD/bin:$PATH" HOME="$TD" TMPDIR="$TD" TD="$TD" \
		DARLING_LOCK_HELD=1 DARLING_SRC_DIR="$TD/src" DARLING_BUILD_DIR="$BD" \
		DARLING_OVERLAY="$TD/app" CHROME_APP="$TD/app" CHROME_SERIES_GATE=1 \
		SERIES_SUMMARY_DIR="$TD/sum" SERIES_PIDWAIT_MAX=30 PREFLIGHT_PROBE=0 \
		CASE_BATCH="$CASE_BATCH" SNAP_EVERY=99 sh "$S" "$_cn" 1 5 > "$TD/out-$_cn" 2>&1
	) &
	PIDS="$PIDS $!"
}
verify_case() { # name expect-reason expect-stage [expect-failed]
	_cn=$1; _er=$2; _es=$3; _ef=${4:-}; _bd=$TD/bd-$_cn
	grep -q "^SERIES-FAIL reason=$_er stage=$_es rc=" "$TD/out-$_cn" || { ok=0; why="$why [$_cn:reason-stage]"; }
	[ -z "$_ef" ] || grep -q "^SERIES-FAIL reason=$_er stage=$_es rc=.* failed=$_ef\$" "$TD/out-$_cn" || { ok=0; why="$why [$_cn:failed]"; }
	grep -q "reason=$_er" "$_bd/chrome-sr-$_cn.status" 2>/dev/null || { ok=0; why="$why [$_cn:status]"; }
	grep -q "^SERIES-FAIL reason=$_er " "$_bd/chrome-sr-$_cn.out" 2>/dev/null || { ok=0; why="$why [$_cn:out]"; }
	if [ -n "$_ef" ]; then
		grep -q "^failed=$_ef\$" "$_bd/chrome-sr-$_cn.status" 2>/dev/null || { ok=0; why="$why [$_cn:status-failed]"; }
	fi
}

run_case gate gate stage-gate 'bad-test.sh dyld-info-death-probe:fail' <<'CASE'
L=$TD/gate.log
cat > "$L" <<'GATE'
GATE bad-test.sh FAIL rc=1
SELFTESTS FAIL run=4 failed=1 seconds=1 failed: bad-test.sh
GUEST-CONTRACTS-VERDICT FAIL ok=132 fail=1 dyld-info-death-probe:fail full-only=5
GATE mode=quick skipped=0 rc=1
GATE
_f=$(command -v series_gate_failed >/dev/null 2>&1 && series_gate_failed "$L")
ab gate stage-gate "$_f"
exit 1
CASE

run_case xdg xdg-dir batch-start <<'CASE'
ab xdg-dir batch-start
exit 1
CASE

run_case dylib stale-loaded-dylib loaded-dylib <<'CASE'
ab stale-loaded-dylib loaded-dylib
exit 1
CASE

run_case sway sway sway-restart <<'CASE'
ab sway sway-restart
exit 1
CASE

run_case disk disk series-loop <<'CASE'
echo "SERIES-STOP reason=disk use=99% after=0"
command -v series_abort_record >/dev/null 2>&1 && { series_abort_record reason disk; series_abort_record stage series-loop; }
exit 0
CASE

run_case unnamed no-inner-log series-count <<'CASE'
exit 1
CASE

run_case stale no-inner-log series-count '' ': > "$BD/chrome-sr-stale.abort.OLD"; printf "token=old\nreason=gate\nstage=stage-gate\nfailed=stale-check\n" > "$BD/chrome-sr-stale.abort.OLD"' <<'CASE'
exit 1
CASE

run_case signal batch-signal batch-wait <<'CASE'
kill -TERM $$
CASE

# the run's log is there only compressed: it is read, not reported as missing
run_case packed none none <<'CASE'
L=$DARLING_BUILD_DIR/chrome-sr-packed1.log
printf 'GUEST-EXEC\nWRAPPER_RC=139\nWRAPPER_DURATION=5s TIMEOUT=5s\n' >"$L"
xz "$L"
CASE

wait $PIDS
verify_case gate gate stage-gate 'bad-test.sh dyld-info-death-probe:fail'
verify_case xdg xdg-dir batch-start
verify_case dylib stale-loaded-dylib loaded-dylib
verify_case sway sway sway-restart
verify_case disk disk series-loop
verify_case unnamed no-inner-log series-count
verify_case stale no-inner-log series-count
verify_case signal batch-signal batch-wait
grep -q '^SERIES packed N=1 valid=1 ' "$TD/out-packed" || { ok=0; why="$why [packed:not-counted]"; }
grep -q '^SERIES-FAIL ' "$TD/out-packed" && { ok=0; why="$why [packed:reported-missing]"; }
if [ "$CHROME_SERIES_FAIL_NEGCTL" != 1 ] && [ "$ok" -ne 1 ]; then
	echo "SERIES-FAIL-REASON-TEST fail:$why"; exit 1
fi
if [ "$CHROME_SERIES_FAIL_NEGCTL" = 1 ]; then
	grep -q '^SERIES-FAIL reason=no-inner-log stage=series-count rc=1$' "$TD/out-gate" || {
		echo "SERIES-FAIL-REASON-TEST negctl fail (gate case named a reason without the abort file)"; exit 1; }
	echo "SERIES-FAIL-REASON-TEST negctl pass (gate case gives no-inner-log without the abort file)"
	exit 0
fi
# the gate case must name the red checks, not swallow them as no-inner-log
grep -q '^SERIES-FAIL reason=gate stage=stage-gate rc=1 failed=bad-test.sh dyld-info-death-probe:fail$' "$TD/out-gate" || { echo "SERIES-FAIL-REASON-TEST fail:gate-checks"; exit 1; }
echo "SERIES-FAIL-REASON-TEST pass (9 cases: gate names, xdg-dir, stale-loaded-dylib, sway, disk, unnamed, stale file, signal, compressed log)"
# END_FAIL_REASON_TEST
