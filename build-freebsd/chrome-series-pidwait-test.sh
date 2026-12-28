#!/bin/sh
# chrome-series-pidwait-test.sh - fake-command test of chrome-series.sh series_pidwait, its SERIES-EXIT line and the two
# limits of a series, of the gate and of the runs, under the real script with a stand-in batch (no Chrome, no darling).
# usage: sh chrome-series-pidwait-test.sh        -> CHROME-SERIES-PIDWAIT-TEST pass|fail
#        CHROME_SERIES_PIDWAIT_NEGCTL=1 sh ...   -> runs the same checks against a copy of the script with the pid wait
#                                                    disabled; prints CHROME-SERIES-PIDWAIT-TEST negctl pass only if a check fails.
S=$(cd "$(dirname "$0")" && pwd)/chrome-series.sh
T=$(mktemp -d "${TMPDIR:-/tmp}/pidwait-test.XXXXXX") || exit 1
# whatever a failing case leaves running has the directory of this test in its command line
trap 'for p in $(pgrep -f "$T/src/"); do kill -9 "$p" 2>/dev/null; done; rm -rf "$T"' EXIT
H=$(cd "$(dirname "$0")" && pwd)
. "$H/keep-one-sandbox.sh"; keepone_sandbox "$T"
if [ "$CHROME_SERIES_PIDWAIT_NEGCTL" = 1 ]; then
	sed 's/^\([[:space:]]*\)while kill -0 .*; do$/\1while true; do/' "$S" > "$T/chrome-series.sh"
	cmp -s "$S" "$T/chrome-series.sh" && { echo "CHROME-SERIES-PIDWAIT-TEST negctl fail (sed changed nothing)"; exit 1; }
	S=$T/chrome-series.sh
fi
sed -n '/^# BEGIN series_pidwait/,/^# END series_pidwait/p' "$S" > "$T/pidwait.sh"
sed -n '/^leftover_report() {/,/^}/p' "$S" > "$T/leftover.sh"
. "$T/pidwait.sh"
ok=1; why=""
chk() { eval "$1" || { ok=0; why="$why [$2]"; }; }
# check 1: a fake run that exits early ends the wait at once (max 600 s, must return not by the deadline)
sleep 1 & p=$!
series_pidwait "$p" 600; r1=$?
chk '[ "$r1" -eq 0 ]' early-exit
# check 2: a fake run that hangs is cut off at the timeout (3 s)
sleep 60 & p=$!
t0=$(date +%s); series_pidwait "$p" 3; r2=$?; t1=$(date +%s)
chk '[ "$r2" -eq 124 ] && [ $((t1-t0)) -ge 3 ] && kill -0 "$p" 2>/dev/null' timeout-cutoff
kill "$p" 2>/dev/null; wait "$p" 2>/dev/null
# check 3: the exit trap prints SERIES-EXIT rc=<n> pid=<series pid> as the last line (fake ps: no leftover servers)
out=$( ( ps() { :; }; . "$T/leftover.sh"; (exit 3); leftover_report ) 2>&1 )
chk '[ "$(printf "%s\n" "$out" | tail -1)" = "SERIES-EXIT rc=3 pid=$$" ]' series-exit-line
# check 4: early death before any inner chrome-sr log names stage/reason and leaves wrapper artifacts
mkdir -p "$T/fakesrc/build-freebsd"
printf '#!/bin/sh\nexit 0\n' > "$T/fakesrc/build-freebsd/keep-one-check.sh"
chmod +x "$T/fakesrc/build-freebsd/keep-one-check.sh"
empty=$(mktemp -d "$T/empty.XXXXXX")
out4=$( ( ps() { :; }; DARLING_SRC_DIR="$T/fakesrc"; P=earlyfail; DARLING_BUILD_DIR="$empty"; SERIES_STAGE=env-preflight; . "$T/leftover.sh"; (exit 1); leftover_report ) 2>&1 )
chk '[ -f "$empty/chrome-sr-earlyfail.out" ] && [ -f "$empty/chrome-sr-earlyfail.status" ]' early-no-inner-log-files
chk 'printf "%s\n" "$out4" | grep -q "SERIES-FAIL reason=no-inner-log stage=env-preflight rc=1"' early-no-inner-log-line
chk 'grep -q "reason=no-inner-log" "$empty/chrome-sr-earlyfail.status"' early-no-inner-log-status
# the series itself starts the batch in the background and waits by pid
chk 'grep -q "^BP=\$!" "$S" && grep -q "series_batch_wait \"\$BP\"" "$S"' batch-waited-by-pid

# the processor seconds of a tree are the real ones, those of an ended child included: the child works until it has used
# three seconds of processor by its own count, however long that takes on this machine
sh -c 'python3 -c "import time
while time.process_time() < 3: pass"; : >"$1"; exec sleep 600' burn "$T/burnt" & p=$!
while [ ! -f "$T/burnt" ] && kill -0 "$p" 2>/dev/null; do sleep 0.2; done
burnt=$(series_tree_cpu "$p"); kill "$p" 2>/dev/null; wait "$p" 2>/dev/null
chk '[ "${burnt:-0}" -ge 2 ]' tree-cpu-counts-ended-children

# START_LIMIT_CASES
# the limit of the runs counts from the end of the gate; the gate has limits of its own and a sign that it is at work
D=$T/src/build-freebsd
mkdir -p "$D" "$T/bin" "$T/app" "$T/sum"
cp "$H/series-count.sh" "$D/"
cp "$H/run-held.py" "$D/" 2>/dev/null
for f in env-preflight.sh stale-overlay-check.sh guest-images.sh core-wrap.sh keep-one-check.sh tmp-run-sweep.sh nowindow-diag.sh; do
	printf ':\n' >"$D/$f"
done
cat >"$D/chrome-sr-batch.sh" <<'BATCH'
. "$DARLING_SRC_DIR/build-freebsd/series-count.sh"
P=$1; GL=$CASES/$P.gate
gate_begins() { : >"$GL"; series_abort_record gate-log "$GL"; }
gate_ends() { series_abort_record gate-ended "$(date +%s)"; }
. "$CASES/$P.case"
BATCH
# leftover servers of the machine are not this test's: ps says nothing to the wide listing which looks for them
cat >"$T/bin/ps" <<'PS'
#!/bin/sh
case " $* " in *" -axww "*) exit 0 ;; esac
# WORKER names a process whose tree has used two more processor seconds at every look at the processor times
if [ "${1:-}" = -axS ] && [ -s "${WORKER:-}" ]; then
	echo look >>"$WORKER.looks"
	/bin/ps "$@"
	exec echo "99999999 $(cat "$WORKER") 0:$(($(wc -l <"$WORKER.looks") * 2))"
fi
if [ -n "${DELAY_EXEC_NOW:-}" ] && [ "${2:-}" = "comm=" ] && [ "${3:-}" = "-p" ] && [ ! -f "$DELAY_EXEC_NOW" ]; then
	: >"$DELAY_EXEC_NOW"
	_i=0
	while [ $_i -lt 200 ]; do
		[ "$(/bin/ps -o comm= -p "${4:-0}")" = darlingserver ] && break
		_i=$((_i+1))
	done
fi
exec /bin/ps "$@"
PS
chmod 755 "$T/bin/ps"
cat >"$T/bin/darlingserver-delayed" <<'DELAY'
#!/bin/sh
while [ ! -f "$DELAY_EXEC_NOW" ]; do :; done
exec "$DELAY_REAL" 60
DELAY
chmod 755 "$T/bin/darlingserver-delayed"
series() { # name pidwait-max stall gate-max, the body of the batch from stdin
	cat >"$T/$1.case"
	BD=$T/bd-$1; mkdir -p "$BD/dserver/mldr-real"; : >"$BD/dserver/mldr-real/mldr"; : >"$BD/dserver/darlingserver"
	env -i PATH="$T/bin:$PATH" HOME="$T" TMPDIR="$T" CASES="$T" DARLING_LOCK_HELD=1 DARLING_SRC_DIR="$T/src" \
		DARLING_BUILD_DIR="$BD" DARLING_OVERLAY="$T/app" CHROME_APP="$T/app" SERIES_SUMMARY_DIR="$T/sum" \
		KEEPONE_SOCKETS="$KEEPONE_SOCKETS" KEEPONE_STRAY_BUILD="$KEEPONE_STRAY_BUILD" \
		KEEPONE_SCRATCH_TMP="$KEEPONE_SCRATCH_TMP" KEEPONE_LIVE_PROCS="$KEEPONE_LIVE_PROCS" \
		SERIES_DISK_MAX=101 SERIES_PIDWAIT_MAX="$2" SERIES_GATE_STALL="$3" SERIES_GATE_MAX="$4" SERIES_GATE_CPU=2 \
		SERIES_GATE_SAMPLE=1 SERIES_STOP_WAIT=10 ${SERIES_EXTRA_ENV:-} sh "$S" "$1" 1 5 </dev/null >"$T/$1.out" 2>&1
	echo $? >"$T/$1.rc"
}
said() { grep -q -- "$2" "$T/$1.out"; }
never_cut() { said "$1" '^BATCH-END' && ! said "$1" 'SERIES-PIDWAIT-TIMEOUT'; }
cut_as() { # name why stage
	said "$1" "^SERIES-PIDWAIT-TIMEOUT .* why=$2\$" && said "$1" "^SERIES-FAIL reason=$2 stage=$3 " && [ "$(cat "$T/$1.rc")" = 1 ]
}
# 1. a gate longer than the limit of the runs, then a short run: nothing is cut
series slowgate 8 30 100 <<'CASE' &
gate_begins
i=0; while [ $i -lt 12 ]; do echo line >>"$GL"; sleep 1; i=$((i+1)); done
gate_ends; sleep 2; echo BATCH-END
CASE
# 2. a run past its limit is cut, says so in its log and is counted
series longrun 4 60 100 <<'CASE' &
gate_begins; gate_ends
printf 'GUEST-EXEC\n' >"$DARLING_BUILD_DIR/chrome-sr-longrun1.log"
exec sleep 60
CASE
# 3. a gate which only polls writes nothing and uses next to no processor: stalled
series stalled 30 6 100 <<'CASE' &
gate_begins
while :; do sleep 0.3; done
CASE
# 4. a silent gate which works is left alone. Its processor seconds come from the ps above: those of a real process
# would be the share of the machine which this test gets, and a full machine looks like a gate at rest
SERIES_EXTRA_ENV="WORKER=$T/busy.batch" series busy 10 6 100 <<'CASE' &
echo $$ >"$CASES/busy.batch"
gate_begins; sleep 14; gate_ends; echo BATCH-END
CASE
# 5. a gate which goes on writing and never ends
series endless 30 30 8 <<'CASE' &
gate_begins
while :; do echo line >>"$GL"; sleep 1; done
CASE
# 6. a series which is told to stop takes its batch with it
series told 60 30 100 <<'CASE' &
gate_begins; gate_ends
echo $$ >"$CASES/told.batch"; echo $PPID >"$CASES/told.series"
exec sleep 60
CASE
# 7. a server which the batch leaves behind is ended by its holder and makes the series red; 8. the same run without it does not
cp /bin/sleep "$T/bin/darlingserver"
mkdir -p "$T/delayreal"
cp "$T/bin/darlingserver" "$T/delayreal/darlingserver"
held_run() {
	cat <<'CASE'
[ -n "$RUN_HELD_BY" ] || exec python3 "$DARLING_SRC_DIR/build-freebsd/run-held.py" sh "$0" "$@"
gate_begins; gate_ends
printf 'GUEST-EXEC\nWRAPPER_RC=0\n' >"$DARLING_BUILD_DIR/chrome-sr-${P}1.log"
CASE
}
{ held_run; echo 'darlingserver 60 & echo BATCH-END'; } | series leaves 30 30 100 &
{ held_run; echo 'echo BATCH-END'; } | series clean 30 30 100 &
# 9. a server still before exec when the holder lists it: its live name at record time must be counted
{ held_run; echo 'darlingserver-delayed 60 & echo BATCH-END'; } | \
	SERIES_EXTRA_ENV="DELAY_EXEC_NOW=$T/delay.now DELAY_REAL=$T/delayreal/darlingserver" \
	series delayed 30 30 100 &
while [ ! -s "$T/told.series" ] && [ ! -s "$T/told.rc" ]; do sleep 0.2; done
kill -TERM "$(cat "$T/told.series")" 2>/dev/null
wait
chk 'said told "^SERIES-FAIL reason=series-signal stage=batch-wait " && [ "$(cat "$T/told.rc")" = 143 ]' series-told-to-stop
chk '! kill -0 "$(cat "$T/told.batch")" 2>/dev/null' series-takes-its-batch
kill "$(cat "$T/told.batch")" 2>/dev/null
chk 'never_cut slowgate' gate-time-not-of-the-run
chk 'cut_as longrun run-timeout batch-wait' run-cut
chk 'grep -q "^RUN-CUT reason=series-run-timeout\$" "$T/bd-longrun/chrome-sr-longrun1.log"' run-cut-named-in-its-log
chk 'said longrun "^SERIES-CUT runs=longrun1:series-run-timeout\$" && said longrun "^SERIES longrun N=1 valid=1 "' run-cut-counted
chk 'grep -q "^run 1 valid rc= dur= cut:series-run-timeout\$" "$T/sum/longrun.txt"' run-cut-in-summary
chk 'cut_as stalled gate-stalled stage-gate' gate-stalled
chk 'never_cut busy' silent-gate-at-work
chk 'cut_as endless gate-timeout stage-gate' gate-endless
chk 'said leaves "^LEFTOVER dservers=1\$" && [ "$(cat "$T/leaves.rc")" = 1 ]' server-left-behind-is-red
chk 'said clean "^LEFTOVER dservers=0\$" && [ "$(cat "$T/clean.rc")" = 0 ]' nothing-left-is-green
chk 'said delayed "^LEFTOVER dservers=1\$" && [ "$(cat "$T/delayed.rc")" = 1 ]' server-before-exec-counted
# END_LIMIT_CASES
if [ "$CHROME_SERIES_PIDWAIT_NEGCTL" = 1 ]; then
	if [ $ok -eq 0 ]; then echo "CHROME-SERIES-PIDWAIT-TEST negctl pass (checks failed with the pid wait disabled:$why)"; exit 0; fi
	echo "CHROME-SERIES-PIDWAIT-TEST negctl fail (all checks passed with the pid wait disabled)"; exit 1
fi
if [ $ok -eq 1 ]; then echo "CHROME-SERIES-PIDWAIT-TEST pass (early exit r=$r1, hang cut off r=$r2, SERIES-EXIT printed, limits of gate and runs apart)"; exit 0; fi
echo "CHROME-SERIES-PIDWAIT-TEST fail:$why"; exit 1
