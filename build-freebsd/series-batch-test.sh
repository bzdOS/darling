#!/bin/sh
# series-batch-test.sh - whatever chrome-sr-batch.sh starts ends with it, however it ends, and nothing else does: the real
# batch with stand-ins for sway, the gate and the run wrapper (no guest, no sudo).
# Prints SERIES-BATCH-TEST pass|fail [failed checks]      exit 0 on pass.
H=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/series-batch.XXXXXX") || { echo "SERIES-BATCH-TEST fail mktemp"; exit 1; }
# every process of a case is named by the case directory in its command line or has written its pid there; no CASE is all of them
mine() { pgrep -f "$T/${1:+$1/}" 2>/dev/null | grep -vx $$; }
listed() { for f in "$T"/${1:-*}/pids; do [ -f "$f" ] && cat "$f"; done; }
CASES=""; CASEPIDS=""
cleanup() {
	[ -z "$CASEPIDS" ] || kill -9 $CASEPIDS 2>/dev/null
	[ -z "$BYSTANDER" ] || kill "$BYSTANDER" 2>/dev/null
	for p in $(listed) $(mine); do kill -CONT "$p" 2>/dev/null; kill -9 "$p" $(pgrep -P "$p" 2>/dev/null) 2>/dev/null; done
	for f in "$T"/*/xr; do [ -f "$f" ] && rm -rf "$(cat "$f")"; done
	rm -rf "$T"
}
trap cleanup EXIT
ok=1; why=""
chk() { eval "$1" || { ok=0; why="$why [$2]"; }; }
# begin CASE: the function case_CASE at the side of the others, the cases wait far more than they work; its red checks go to a file
begin() {
	CASES="$CASES $1"
	( ok=1; why=""; "case_$(echo "$1" | tr - _)"; echo "$why" >"$T/$1.why" ) &
	CASEPIDS="$CASEPIDS $!"
}

sed -n '/^# BEGIN series_pidwait/,/^# END series_pidwait/p' "$H/chrome-series.sh" >"$T/wait.sh"
. "$T/wait.sh"

# tree CASE: a source tree for one case, the batch with a run directory of its own
tree() {
	C=$T/$1; D=$C/src/build-freebsd
	mkdir -p "$D" "$C/bin" "$C/build" "$C/app" "$C/run"
	sed "s#/tmp/sr56-run#$C/run#g" "$H/chrome-sr-batch.sh" >"$D/chrome-sr-batch.sh"
	grep -q "^RUN=$C/run\$" "$D/chrome-sr-batch.sh" || { echo "SERIES-BATCH-TEST fail the run directory of the batch is not replaced"; exit 1; }
	cp "$H/series-count.sh" "$D/"
	cp "$H/run-held.py" "$D/" 2>/dev/null
	echo 'check_loaded_dylib() { echo "LOADED-DYLIB md5=stand-in"; }' >"$D/loaded-dylib-check.sh"
	echo ':' >"$D/tmp-run-sweep.sh"
	echo 'echo run-summary' >"$D/chrome-run-summary.sh"
	# the memory of the gate: its calls go to a file; GATEMEM=hit says that the gate has been green here
	cat >"$D/gate-memory.sh" <<'MEM'
echo "$1" >>"$CASE/mem"
[ "$1" != green ] || grep -q '^GATE-ENDED rc=0' "$2" || echo "green without a green gate" >>"$CASE/mem"
[ "$1" = check ] || exit 0
[ "${GATEMEM:-}" = hit ] && { echo "GATE-MEMORY hit green=then"; exit 0; }
echo "GATE-MEMORY miss no-record"
exit 1
MEM
	# the gate leaves a process behind which holds its output; GATEMODE picks the red/green shape
	cat >"$D/stage-gate.sh" <<'GATE'
sleep 60 &
echo $! >>"$CASE/pids"
echo "GATE-SAW run-all=${STAGE_GATE_RUN_ALL:-}"
case "${GATEMODE:-green}" in
guestred*)
	echo "GUEST-CONTRACTS-VERDICT FAIL ok=132 fail=1 dyld-info-death-probe:fail full-only=5"
	echo "PROBE-DETAIL GUEST-CONTRACTS: dyld-info-death-probe:fail"
	echo "STAGECHK FAIL guest-contracts=FAIL kind=guest"
	[ "$GATEMODE" != guestred-new ] || echo "STAGECHK FAIL some-new-check=FAIL"
	echo "STAGECHK FAIL red lines above (STAGE_GATE_RUN_ALL=1); images=1 mldr=abc"
	echo "GATE mode=quick skipped=0 rc=1"
	exit 1
	;;
nomarker)
	# killed before the gate summary / GATE-ENDED marker: hang holding the pipe, no end line
	echo "STAGECHK FAIL guest-contracts=FAIL kind=guest"
	sleep 60
	;;
green|*)
	echo "GATE mode=quick skipped=0 rc=0"
	;;
esac
GATE
	# the wrapper: an orphan in every case; MODE=hang stays until it is told to stop and says that it was
	cat >"$D/chrome-wl-run.sh" <<'WRAP'
L=$DARLING_BUILD_DIR/chrome-sr-$1.log
echo $PPID >"$CASE/batchsh"
echo $$ >>"$CASE/pids"
printf 'WRAPPER_START=%s timeout=%s\n[launch] STAGING end / GUEST-EXEC pid=1 t=0s\n' "$(date +%s)" "$2" >"$L"
( sleep 60 & echo $! >>"$CASE/pids" )
if [ "$MODE" = hang ]; then
	trap 'echo teardown >>"$CASE/teardown"; kill $W 2>/dev/null; exit 143' TERM
	sleep 60 &
	W=$!
	echo $W >>"$CASE/pids"
	: >"$CASE/running"
	wait $W
fi
printf 'WRAPPER_RC=0\nWRAPPER_DURATION=1s TIMEOUT=5s\n' >>"$L"
WRAP
	cat >"$C/bin/sway" <<'SWAY'
#!/usr/bin/env python3
import os, socket, time
runtime = os.environ['XDG_RUNTIME_DIR']
with open(os.environ['CASE'] + '/pids', 'a') as f:
    print(os.getpid(), file=f)
with open(os.environ['CASE'] + '/xr', 'w') as f:
    print(runtime, file=f)
ipc = socket.socket(socket.AF_UNIX)
ipc.bind('%s/sway-ipc.%d.%d.sock' % (runtime, os.getuid(), os.getpid()))
open(runtime + '/wayland-1', 'w').close()
time.sleep(60)
SWAY
	printf '#!/bin/sh\nexit 0\n' >"$C/bin/swaymsg"
	chmod 755 "$C/bin/sway" "$C/bin/swaymsg"
}
# start CASE MODE [GATEMODE] [KEY] [GATEMEM]: the batch in the background, its output through a pipe as canon reads a series; BP its pid, R the reader
start() {
	tree "$1"
	_gm=${3:-green}; _ror=${4:-}
	mkfifo "$C/pipe"
	cat <"$C/pipe" >"$C/out" &
	R=$!
	env -i PATH="$C/bin:$PATH" HOME="$T" TMPDIR="$C" CASE="$C" MODE="$2" GATEMODE="$_gm" GATEMEM="${5:-}" \
		SERIES_RUN_ON_RED_PROBES="$_ror" CHROME_APP="$C/app" DARLING_SRC_DIR="$C/src" \
		DARLING_OVERLAY="$C/app" DARLING_BUILD_DIR="$C/build" DARLING_LOCK_HELD=1 STAGED_OVERLAY="$C/app" \
		CHROME_SERIES_GATE=1 SERIES_DISK_STOP=101 SNAP_EVERY=1 RUN_HELD_GRACE=3 \
		sh "$C/src/build-freebsd/chrome-sr-batch.sh" b 1 5 </dev/null >"$C/pipe" 2>&1 &
	BP=$!
}
# a zombie is not left running: timeout(1) over this test is a reaper too and may collect it only at the end
alive() { case $(ps -o state= -p "$1" 2>/dev/null) in ""|Z*) return 1 ;; esac; }
running() { _n=0; while [ ! -f "$C/running" ] && [ $_n -lt 200 ]; do sleep 0.1; _n=$((_n+1)); done; [ -f "$C/running" ]; }
# ended CASE STATUS: the batch ends with that status, its pipe closes and no process of the case is left
ended() {
	series_pidwait "$BP" 30 || { ok=0; why="$why [$1:still-runs]"; return; }
	wait "$BP"; _st=$?
	chk "[ $_st -eq $2 ]" "$1:status-$_st"
	series_pidwait "$R" 10 || { ok=0; why="$why [$1:pipe-held]"; }
	_left=""
	for p in $(listed "$1") $(mine "$1"); do
		[ "$p" != "$R" ] && alive "$p" && _left="$_left $p"
	done
	chk '[ -z "$_left" ]' "$1:left-behind"
	[ -z "$_left" ] || ps -o pid= -o ppid= -o command= -p "$(echo $_left | tr ' ' ',')"
	cleanup_case "$1"
}
cleanup_case() { for p in $(listed "$1") $(mine "$1"); do kill -CONT "$p" 2>/dev/null; kill -9 "$p" 2>/dev/null; done; rm -f "$T/$1/pids"; }
mem() { chk "[ \"\$(tr '\\n' ' ' <'$T/$1/mem')\" = '$2 ' ]" "$1:memory"; }

sleep 600 &
BYSTANDER=$!

case_normal() {
	start normal done
	ended normal 0
	chk 'grep -q "^BATCH-DONE b valid=1\$" "$T/normal/out"' normal:batch-done
	chk 'grep -q "^RUN-HELD ending " "$T/normal/out"' normal:strays-named
	chk 'grep -q "^GATE-SAW" "$T/normal/out"' normal:gate-skipped
	mem normal "check green"
}
case_term() {
	start term hang
	chk 'running' term:no-run
	kill -TERM "$BP"
	ended term 143
	chk '[ -s "$T/term/teardown" ]' term:wrapper-not-told
}
case_killed() {
	start killed hang
	chk 'running' killed:no-run
	kill -KILL "$(cat "$C/batchsh" 2>/dev/null)" 2>/dev/null
	ended killed 137
}
# a holder which answers nothing: the series kills it with all that is under it
case_stuck() {
	start stuck hang
	chk 'running' stuck:no-run
	kill -STOP "$BP"
	DARLING_SRC_DIR="$C/src" SERIES_STOP_WAIT=3 series_stop_batch "$BP" >"$C/stop.out" 2>&1
	ended stuck 137
	chk 'grep -q "^SERIES-BATCH-KILL " "$T/stuck/stop.out"' stuck:not-said
}

# SERIES_RUN_ON_RED_PROBES=1: a gate red by guest probes only lets the browser run, and the batch stays red
browser() { grep -aq GUEST-EXEC "$T/$1/build/chrome-sr-b1.log" 2>/dev/null; }
# stops CASE GATEMODE KEY: this gate ends the batch before the browser
stops() {
	start "$1" done "$2" "$3"
	ended "$1" 1
	chk "grep -q '^GATE-ENDED rc=1' '$T/$1/out'" "$1:gate-not-red"
	chk "! grep -q '^GATE-RED-CONTINUED' '$T/$1/out'" "$1:continued"
	chk "! browser $1" "$1:browser-ran"
}
case_red_nokey() {
	stops red-nokey guestred ""
	chk 'grep -qx "GATE-SAW run-all=" "$T/red-nokey/out"' red-nokey:gate-runs-all
	mem red-nokey "check red"
}
case_red_new() { stops red-new guestred-new 1; }
case_red_key() {
	start red-key done guestred 1
	ended red-key 1
	chk 'grep -qx "GATE-SAW run-all=1" "$T/red-key/out"' red-key:gate-stops-early
	chk 'grep -q "^GATE-RED-CONTINUED failed=dyld-info-death-probe:fail" "$T/red-key/out"' red-key:not-continued
	chk 'browser red-key' red-key:no-browser
	chk 'grep -aq "^BATCH-DONE b valid=1" "$T/red-key/out"' red-key:no-valid-run
	mem red-key "check red"
}
# a gate which hangs before its end line: no browser, even with the key
case_red_hang() {
	start red-hang done nomarker 1
	_n=0; while ! grep -q "kind=guest" "$C/out" && [ $_n -lt 100 ]; do sleep 0.1; _n=$((_n+1)); done
	chk '! browser red-hang' red-hang:browser-ran
	DARLING_SRC_DIR="$C/src" SERIES_STOP_WAIT=3 series_stop_batch "$BP" >"$C/stop.out" 2>&1
	ended red-hang 137
	chk '! grep -q "^GATE-RED-CONTINUED" "$T/red-hang/out"' red-hang:continued
}
case_green_key() {
	start green-key done green 1
	ended green-key 0
	chk '! grep -q "^GATE-RED-CONTINUED" "$T/green-key/out"' green-key:continued
	chk 'grep -q "^BATCH-DONE b valid=1" "$T/green-key/out"' green-key:batch-done
}
# the memory of the gate: asked before it, told how it ended; a hit runs the browser without the gate and records nothing
case_mem_hit() {
	start mem-hit done green "" hit
	ended mem-hit 0
	mem mem-hit check
	chk '! grep -q "^GATE-SAW" "$T/mem-hit/out"' mem-hit:gate-ran
	chk 'browser mem-hit' mem-hit:no-browser
	chk 'grep -q "^BATCH-DONE b valid=1" "$T/mem-hit/out"' mem-hit:batch-done
}

for c in normal term killed stuck red-nokey red-new red-key red-hang green-key mem-hit; do begin $c; done
wait $CASEPIDS
CASEPIDS=""
for c in $CASES; do
	[ -f "$T/$c.why" ] || { ok=0; why="$why [$c:no-result]"; continue; }
	_w=$(cat "$T/$c.why"); [ -z "$_w" ] || { ok=0; why="$why $_w"; }
done

# which red gates the batch goes on over, by the lines of the gate
sed -n '/^	gate_red_guest_only() {/,/^	}/p' "$H/chrome-sr-batch.sh" >"$T/red.sh"
goes_on() { # LINE...
	printf '%s\n' "$@" >"$T/red.log"
	( . "$T/red.sh"; gate_red_guest_only "$T/red.log" )
}
GUEST='STAGECHK FAIL guest-contracts=FAIL kind=guest'
END='STAGECHK FAIL red lines above (STAGE_GATE_RUN_ALL=1); images=1 mldr=abc'
chk 'goes_on "$GUEST" "$END"' red:guest
chk 'goes_on "$GUEST" "STAGECHK FAIL fork=FAIL kind=guest" "$END"' red:two-guest
chk '! goes_on "$END"' red:nothing-named
chk '! goes_on "$GUEST"' red:no-end
chk '! goes_on "$GUEST" "STAGECHK FAIL images=1 mldr=abc mismatches: mldr"' red:images
chk '! goes_on "$GUEST" "STAGECHK FAIL stale-installed mldr installed=a build=b" "$END"' red:stale-installed
chk '! goes_on "$GUEST" "STAGECHK FAIL some-new-check=FAIL" "$END"' red:unknown-line
chk '! goes_on "$GUEST" "SELFTESTS FAIL 1 of 2 failed: a-test.sh" "$END"' red:selftests
chk '! goes_on "$GUEST" "PROBE-ORPHAN FAIL FORK pids=999(alive)" "$END"' red:orphan
chk '! goes_on "$GUEST" "GATE host-list FAIL" "$END"' red:gate-row

# kinds of red lines: kind=guest is written only for a guest probe which ran and said no
sed -n '/^# START_GATE_PROBE/,/^# END_GATE_PROBE/p' "$H/stage-gate.sh" >"$T/gate-probe.sh"
printf 'echo "$PROBE_SAYS"\n' >"$T/said.sh"
said() { # NAME VERDICT-LINE [SERIES]: the red line of the gate
	(
		orphan_begin() { :; }; orphan_end() { :; }; stage_fail() { :; }
		. "$T/gate-probe.sh"
		HERE=$T; SRCD=$T; DARLING_LOCK_HELD=1; CHROME_SERIES_GATE=${3-1}; PROBE_SAYS=$2; export PROBE_SAYS
		gate_probe "$1" said.sh
	) | grep '^STAGECHK FAIL '
}
G=GUEST-CONTRACTS
chk '[ "$(said FORK "FORK-VERDICT FAIL n=3 bad=1")" = "STAGECHK FAIL fork=FAIL kind=guest" ]' kind:solo
chk '[ "$(said $G "$G-VERDICT FAIL ok=3 fail=2 a-probe:fail b-probe:fail")" = "STAGECHK FAIL guest-contracts=FAIL kind=guest" ]' kind:contracts
chk '[ "$(said FORK "nothing")" = "STAGECHK FAIL fork=FAIL" ]' kind:no-verdict
chk '[ "$(said $G "$G-VERDICT FAIL not run: the runner did not build")" = "STAGECHK FAIL guest-contracts=FAIL" ]' kind:not-run
chk '[ "$(said $G "$G-VERDICT FAIL ok=3 fail=2 a-probe:fail b-probe:build")" = "STAGECHK FAIL guest-contracts=FAIL" ]' kind:not-built
chk '[ "$(said $G "$G-VERDICT FAIL ok=3 fail=1 a-probe:fail server:crash")" = "STAGECHK FAIL guest-contracts=FAIL" ]' kind:server-crash
chk '[ "$(said RESUME "RESUME-VERDICT FAIL" "")" = "STAGECHK FAIL resume=FAIL" ]' kind:host-check

chk 'kill -0 "$BYSTANDER" 2>/dev/null' bystander-stopped

# the holder answers with the status of its command
python3 "$H/run-held.py" sh -c 'exit 7' 2>/dev/null; st=$?
chk '[ "$st" -eq 7 ]' "status-of-command-$st"
python3 "$H/run-held.py" sh -c 'kill -KILL $$' 2>/dev/null; st=$?
chk '[ "$st" -eq 137 ]' "signal-of-command-$st"

if [ $ok -eq 1 ]; then echo "SERIES-BATCH-TEST pass (normal end, TERM, KILL of the batch shell, stuck holder: nothing left)"; exit 0; fi
for c in $CASES; do echo "--- $c"; tail -15 "$T/$c/out" 2>/dev/null; done
echo "SERIES-BATCH-TEST fail:$why"; exit 1
