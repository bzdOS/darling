#!/bin/sh
# series-batch-test.sh - whatever chrome-sr-batch.sh starts ends with it, however it ends, and nothing else does: the real
# batch with stand-ins for sway, the gate and the run wrapper (no guest, no sudo).
# Prints SERIES-BATCH-TEST pass|fail [failed checks]      exit 0 on pass.
H=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/series-batch.XXXXXX") || { echo "SERIES-BATCH-TEST fail mktemp"; exit 1; }
# every process of a case is named by the case directory in its command line or has written its pid there
mine() { pgrep -f "$T/" 2>/dev/null | grep -vx $$; }
listed() { for f in "$T"/*/pids; do [ -f "$f" ] && cat "$f"; done; }
cleanup() {
	[ -z "$BYSTANDER" ] || kill "$BYSTANDER" 2>/dev/null
	for p in $(listed) $(mine); do kill -CONT "$p" 2>/dev/null; kill -9 "$p" $(pgrep -P "$p" 2>/dev/null) 2>/dev/null; done
	for f in "$T"/*/xr; do [ -f "$f" ] && rm -rf "$(cat "$f")"; done
	rm -rf "$T"
}
trap cleanup EXIT
ok=1; why=""
chk() { eval "$1" || { ok=0; why="$why [$2]"; }; }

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
	# the gate leaves a process behind which holds its output
	cat >"$D/stage-gate.sh" <<'GATE'
sleep 60 &
echo $! >>"$CASE/pids"
echo "GATE mode=quick skipped=0 rc=0"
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
# start CASE MODE: the batch in the background, its output through a pipe as canon reads a series; BP its pid, R the reader
start() {
	tree "$1"
	mkfifo "$C/pipe"
	cat <"$C/pipe" >"$C/out" &
	R=$!
	env -i PATH="$C/bin:$PATH" HOME="$T" TMPDIR="$C" CASE="$C" MODE="$2" CHROME_APP="$C/app" DARLING_SRC_DIR="$C/src" \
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
	for p in $(listed) $(mine); do
		[ "$p" != "$R" ] && alive "$p" && _left="$_left $p"
	done
	chk '[ -z "$_left" ]' "$1:left-behind"
	[ -z "$_left" ] || ps -o pid= -o ppid= -o command= -p "$(echo $_left | tr ' ' ',')"
	cleanup_case
}
cleanup_case() { for p in $(listed) $(mine); do kill -CONT "$p" 2>/dev/null; kill -9 "$p" 2>/dev/null; done; rm -f "$T"/*/pids; }

sleep 600 &
BYSTANDER=$!

start normal done
ended normal 0
chk 'grep -q "^BATCH-DONE b valid=1\$" "$T/normal/out"' normal:batch-done
chk 'grep -q "^RUN-HELD ending " "$T/normal/out"' normal:strays-named

start term hang
chk 'running' term:no-run
kill -TERM "$BP"
ended term 143
chk '[ -s "$T/term/teardown" ]' term:wrapper-not-told

start killed hang
chk 'running' killed:no-run
kill -KILL "$(cat "$C/batchsh" 2>/dev/null)" 2>/dev/null
ended killed 137

# a holder which answers nothing: the series kills it with all that is under it
start stuck hang
chk 'running' stuck:no-run
kill -STOP "$BP"
DARLING_SRC_DIR="$C/src" SERIES_STOP_WAIT=3 series_stop_batch "$BP" >"$C/stop.out" 2>&1
ended stuck 137
chk 'grep -q "^SERIES-BATCH-KILL " "$T/stuck/stop.out"' stuck:not-said

chk 'kill -0 "$BYSTANDER" 2>/dev/null' bystander-stopped

# the holder answers with the status of its command
python3 "$H/run-held.py" sh -c 'exit 7' 2>/dev/null; st=$?
chk '[ "$st" -eq 7 ]' "status-of-command-$st"
python3 "$H/run-held.py" sh -c 'kill -KILL $$' 2>/dev/null; st=$?
chk '[ "$st" -eq 137 ]' "signal-of-command-$st"

if [ $ok -eq 1 ]; then echo "SERIES-BATCH-TEST pass (normal end, TERM, KILL of the batch shell, stuck holder: nothing left)"; exit 0; fi
for c in normal term killed stuck; do echo "--- $c"; tail -15 "$T/$c/out" 2>/dev/null; done
echo "SERIES-BATCH-TEST fail:$why"; exit 1
