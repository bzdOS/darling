#!/bin/sh
# chrome-sr-batch.sh - N Chrome runs against an own headless sway, via chrome-wl-run.sh.
# usage: chrome-sr-batch.sh FIRST_SUFFIX_PREFIX N [TIMEOUT]    logs: $DARLING_BUILD_DIR/chrome-sr-<PREFIX><i>.log
# SNAP_EVERY (default 2): seconds between grim snapshots of the series' sway; the last one with a view is kept.
# Env: DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR CHROME_APP. Starts its own sway (private 0700
# XDG_RUNTIME_DIR, headless, pixman) for the batch and stops it afterwards. Runs without GUEST-EXEC are
# invalid and repeated (up to 2N attempts). Prints chrome-run-summary.sh lines.
# Every process of the batch ends with it (run-held.py). With SERIES_ABORT_FILE the batch records there the log of the
# gate (gate-log=) and the moment the gate ended (gate-ended=), from which the series counts the limit of the runs.
[ -n "$CHROME_APP" ] || { echo "CHROME_APP unset" >&2; exit 2; }
# exclusive run lock: one probe/Chrome run at a time; nested calls (DARLING_LOCK_HELD) do not re-lock
if [ -z "$DARLING_LOCK_HELD" ]; then
	: "${DARLING_BUILD_DIR:?}"
	DARLING_LOCK_HELD=1 lockf -t 0 "$DARLING_BUILD_DIR/.darling-run.lock" sh "$0" "$@"
	rc=$?
	[ $rc -eq 75 ] && { echo "LOCK busy"; exit 1; }
	exit $rc
fi
P=${1:?}; N=${2:?}; T=${3:-120}
: "${DARLING_SRC_DIR:?}" "${DARLING_OVERLAY:?}" "${DARLING_BUILD_DIR:?}"
# START_HELD
# Contract: whatever this batch starts ends with it, however the batch ends: it runs under run-held.py, the reaper of
# its tree.
[ "${RUN_HELD_BY:-}" = "$PPID" ] || exec python3 "$DARLING_SRC_DIR/build-freebsd/run-held.py" sh "$0" "$@"
# END_HELD
. "$DARLING_SRC_DIR/build-freebsd/series-count.sh"
RUN=/tmp/sr56-run
mkdir -p "$RUN" && chmod 700 "$RUN"
: > "$RUN/sway.rc"
# START_SNAP_PAGE
# written every time: a page left by an older series, or none after a reboot, would make the frame check judge another page
# The page says in the log (with --enable-logging=stderr) that it was parsed and how many frames it was given, so a white
# window tells a page that never loaded from frames that never reach the window. The seconds counter changes the picture once
# a second: a page that stays still gives the window nothing to show, and a stopped window would look the same.
cat > "$RUN/page.html" <<'PAGE'
<html><head><title>PAGE-PARSED</title></head><body style="background:#2040c0;color:#fff"><h1>DARLING CHROMIUM OK</h1><div style="width:200px;height:100px;background:#f00"></div><p id="seconds">0</p>
<script>
let frames = 0;
const tick = () => { if (++frames === 1) console.log("PAGE-FRAME-FIRST"); requestAnimationFrame(tick); };
console.log("PAGE-SCRIPT-RAN");
requestAnimationFrame(tick);
let seconds = 0;
setInterval(() => { document.getElementById("seconds").textContent = ++seconds; }, 1000);
setInterval(() => console.log("PAGE-FRAMES n=" + frames + " " + document.visibilityState), 5000);
</script></body></html>
PAGE
# END_SNAP_PAGE
# own private runtime dir per series (a shared fixed dir collected sockets of every old/other sway and "ls | head -1" then
# picked a foreign wayland-1 and sway-ipc: fix14 windows=unknown); the guest sees it via DARLING_GUEST_EXPOSE
XR=$(mktemp -d /tmp/sr56-xdg.XXXXXX) && chmod 700 "$XR" || { series_abort xdg-dir batch-start; exit 1; }
export XDG_RUNTIME_DIR=$XR
SWAYPID=""
SWAYWRAP=""
SWAYRDPID=""
SWAYERRF="$RUN/sway.err.$$"
# START_STOP
# Contract: a stop reaches the running wrapper first, which ends its guest and its server in order; what else the batch
# started is ended by its holder.
WRAPPID=""
stop_batch() {
	[ -z "$WRAPPID" ] || { kill -TERM "$WRAPPID" 2>/dev/null; wait "$WRAPPID" 2>/dev/null; }
	rm -f "$SWAYERRF"
	rm -rf "$XR"
	exit "$1"
}
trap 'stop_batch 143' TERM
trap 'stop_batch 130' INT
trap 'stop_batch 129' HUP
# END_STOP
# START_SWAY_INSTR
# Instrument the series' sway death. sway runs inside a wrapper subshell that
# is its parent: the wrapper writes sway's real pid to sway.pid (the IPC socket
# name and kill both need it) and, when sway exits, reaps it and appends
# "SWAY-EXIT rc=<n>" to sway.rc — a signal death shows as 128+signo, so the
# killer is named by number, not guessed. sway's stderr is read from a FIFO and
# stamped with an epoch second per line into sway.ts.log, so a death can be
# placed against the guest stages (STAGING/DYLD/GUEST-EXEC) by wall clock.
start_sway() {
	rm -f "$XR"/wayland-* "$XR"/sway-ipc.* 2>/dev/null
	rm -f "$SWAYERRF" "$RUN/sway.pid" 2>/dev/null; mkfifo "$SWAYERRF" || return 1
	: > "$RUN/sway.ts.log"
	( while IFS= read -r _sl; do printf '%s %s\n' "$(date +%s)" "$_sl"; done < "$SWAYERRF" >> "$RUN/sway.ts.log" ) &
	SWAYRDPID=$!
	(
		WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
		  sway --unsupported-gpu 2> "$SWAYERRF" &
		_sp=$!
		echo "$_sp" > "$RUN/sway.pid"
		wait "$_sp"; _rc=$?
		echo "SWAY-EXIT pid=$_sp rc=$_rc epoch=$(date +%s)" >> "$RUN/sway.rc"
	) &
	SWAYWRAP=$!
	_i=0; [ -s "$RUN/sway.pid" ] || { while [ ! -s "$RUN/sway.pid" ] && [ $_i -lt 30 ]; do sleep 1; _i=$((_i+1)); done; }
	SWAYPID=$(cat "$RUN/sway.pid" 2>/dev/null)
	[ -n "$SWAYPID" ] || return 1
	_i=0; while [ -z "$(ls "$XR" | grep -E '^wayland-[0-9]+$')" ] && [ $_i -lt 30 ]; do sleep 1; _i=$((_i+1)); done
	ls "$XR" | grep -qE '^wayland-[0-9]+$' || return 1
	export WAYLAND_DISPLAY=$(ls "$XR" | grep -E '^wayland-[0-9]+$' | head -1)
	SWAYSOCKF=$XR/sway-ipc.$(id -u).$SWAYPID.sock
	echo "sway=up pid=$SWAYPID display=$WAYLAND_DISPLAY epoch=$(date +%s)" >> "$RUN/sway.rc"
	echo "sway=up pid=$SWAYPID display=$WAYLAND_DISPLAY"
}
# END_SWAY_INSTR
# the series' sway is healthy: process alive and its IPC answers (SWAYSOCK of exactly this pid, never another sway's)
sway_ok() { kill -0 "$SWAYPID" 2>/dev/null && [ -S "$SWAYSOCKF" ] && SWAYSOCK=$SWAYSOCKF swaymsg -t get_version >/dev/null 2>&1; }
start_sway || { echo "sway did not start"; kill $SWAYPID; rm -rf "$XR"; exit 1; }
# START_LOADED_DYLIB_GUARD
# Preflights the dylib the guest will load: the shared staging cache must agree by md5 with
# the slot overlay before the gate, probes or any run. A mismatch aborts the series and
# stops the already started sway with the same cleanup as the gate abort.
STAGED_OVERLAY="${STAGED_OVERLAY:-${DARLING_LOCAL_OVERLAY:-/tmp/darling-local-overlay}}"
export STAGED_OVERLAY
. "$DARLING_SRC_DIR/build-freebsd/loaded-dylib-check.sh"
_LOADED_DYLIB_LINE=$(check_loaded_dylib)
_ldl_rc=$?
if [ "$_ldl_rc" -ne 0 ]; then
	echo "$_LOADED_DYLIB_LINE"
	series_abort stale-loaded-dylib loaded-dylib
	kill $SWAYPID 2>/dev/null
	[ -n "$SWAYWRAP" ] && kill $SWAYWRAP 2>/dev/null
	[ -n "$SWAYRDPID" ] && kill $SWAYRDPID 2>/dev/null
	rm -f "$SWAYERRF" 2>/dev/null
	rm -rf "$XR"
	exit 1
fi
echo "$_LOADED_DYLIB_LINE"
# END_LOADED_DYLIB_GUARD
# the series gate runs here, after sway is up: its font probes launch guests that connect to
# XDG_RUNTIME_DIR/WAYLAND_DISPLAY (exported by start_sway); a gate failure aborts the series before any run
if [ "${CHROME_SERIES_GATE:-0}" = 1 ]; then
	# START_GATE_STAGED_WIRING
	# Contract: the gate hashes STAGED_OVERLAY (stage-gate.sh SO, default /tmp/darling-local-overlay),
	# while a run stages via DARLING_LOCAL_OVERLAY (chrome-wl-run.sh _LOCAL). Align them so a prepared
	# KEEP_LOCAL local overlay is the tree the gate measures, not an empty default.
	export STAGED_OVERLAY="${STAGED_OVERLAY:-${DARLING_LOCAL_OVERLAY:-/tmp/darling-local-overlay}}"
	# END_GATE_STAGED_WIRING
	# START_GATE_FAIL_NAMES
	# Keep a copy of the gate's own lines: failed=<checks> comes from those FAIL lines, not a second list.
	# A process which the gate leaves behind may hold the pipe, so the end of the gate is a line in it, not its closing.
	# gate_red_guest_only LOG: 0 when the gate ran to its end and every red line in it is a guest probe which said no.
	# Only lines with kind=guest count as such; a line without a kind, known or new, stops the batch. The summary
	# "red lines above" is printed only when the images of the guest are the ones of this build, so it has to be there.
	gate_red_guest_only() {
		grep -aq '^STAGECHK FAIL red lines above ' "$1" || return 1
		grep -aqE '^STAGECHK FAIL .* kind=guest$' "$1" || return 1
		if grep -a '^STAGECHK FAIL ' "$1" | grep -avE '^STAGECHK FAIL red lines above | kind=guest$' | grep -q .; then return 1; fi
		! grep -aqE '^(GATE [^ ]+ FAIL|SELFTESTS FAIL|PROBE-ORPHAN FAIL)' "$1"
	}
	_glog="$RUN/gate.log"; _gpipe="$RUN/gate.pipe.$$"; : > "$_glog"
	series_abort_record gate-log "$_glog" # the series watches it grow while the gate works
	mkfifo "$_gpipe" || { series_abort gate-pipe batch-start; exit 1; }
	tee "$_glog" < "$_gpipe" &
	# the first red line ends the gate; to know that nothing else is red it has to run to its end
	if [ "${SERIES_RUN_ON_RED_PROBES:-0}" = 1 ]; then STAGE_GATE_RUN_ALL=1; export STAGE_GATE_RUN_ALL; fi
	# a gate which ended green on this very tree and these files is not run again; whatever differs or is unknown runs it
	_gmem="$DARLING_SRC_DIR/build-freebsd/gate-memory.sh"
	{
		if sh "$_gmem" check; then echo "GATE-ENDED rc=0"
		else STAGE_GATE_KEEPONE=1 sh "$DARLING_SRC_DIR/build-freebsd/stage-gate.sh"; echo "GATE-ENDED rc=$?"; fi
	} > "$_gpipe" 2>&1
	_gn=0
	while [ $_gn -lt 100 ] && ! grep -aq '^GATE-ENDED rc=' "$_glog"; do sleep 0.1; _gn=$((_gn+1)); done
	rm -f "$_gpipe"
	_grc=$(sed -n 's/^GATE-ENDED rc=//p' "$_glog" | tail -1)
	# only a gate which ran is recorded: a hit does not make its own record younger
	if [ "$_grc" != 0 ]; then sh "$_gmem" red
	elif ! grep -aq '^GATE-MEMORY hit ' "$_glog"; then sh "$_gmem" green "$_glog"; fi
	_gate_red=0
	if [ "$_grc" != 0 ]; then
		_failed=$(series_gate_failed "$_glog")
		_continue=0
		# With the key a gate which is red by guest probes only lets the browser run; the series still records
		# reason=gate and the batch exits red. Any other red, a gate without its end line and no key stop the batch.
		if [ "${SERIES_RUN_ON_RED_PROBES:-0}" = 1 ] && [ -n "$_grc" ] && gate_red_guest_only "$_glog"; then
			_continue=1
		fi
		if [ "$_continue" = 1 ]; then
			echo "GATE-RED-CONTINUED failed=${_failed:-unknown}"
			series_abort gate stage-gate
			[ -n "$_failed" ] && series_abort_record failed "$_failed"
			series_abort_record run-on-red continued
			_gate_red=1
		else
			series_abort gate stage-gate
			[ -n "$_failed" ] && series_abort_record failed "$_failed"
			kill $SWAYPID 2>/dev/null
			[ -n "$SWAYWRAP" ] && kill $SWAYWRAP 2>/dev/null
			[ -n "$SWAYRDPID" ] && kill $SWAYRDPID 2>/dev/null
			rm -f "$SWAYERRF" 2>/dev/null
			rm -rf "$XR"
			exit 1
		fi
	fi
	# END_GATE_FAIL_NAMES
fi
series_abort_record gate-ended "$(date +%s)"
# SEAT_INPUT=1: give the series sway a virtual keyboard and pointer (seat capabilities 3 instead of 0)
# with $SEAT_INPUT_BIN (default $DARLING_BUILD_DIR/conjure-wayland-input, built from conjure-wayland-input.c);
# the devices live only while that process does, it is stopped with the sway. Default: off.
CONJPID=""
if [ "${SEAT_INPUT:-0}" = 1 ]; then
	"${SEAT_INPUT_BIN:-$DARLING_BUILD_DIR/conjure-wayland-input}" > "$RUN/conjure.log" 2>&1 &
	CONJPID=$!
	sleep 1
	swaymsg -t get_seats 2>/dev/null | grep -o "\"capabilities\": *[0-9]*" | sed "s/^/seat /"
fi
: "${CHROME_APP:?host path of the .app bundle}"; export CHROME_APP
export DARLING_GUEST_DEV=${DARLING_GUEST_DEV-null:zero:urandom} DARLING_GUEST_EXPOSE=$XR DARLING_GUEST_MKDIR=/wlprofile DARLING_GUEST_COPY="$RUN/page.html=/wlpage/page.html${CHROME_SR_COPY:+:$CHROME_SR_COPY}"
# a startup trace (--trace-startup=... in CHROME_EXTRA_ARGS) goes to the one directory that outlives the guest root;
# the guest writes through /Volumes/SystemRoot, the exposed directory itself is a link it can only connect through
STARTUP_TRACE=
case " $CHROME_EXTRA_ARGS " in
*" --trace-startup-file="*) ;;
*" --trace-startup="*)
	STARTUP_TRACE=$XR/startup-trace.json
	CHROME_EXTRA_ARGS="$CHROME_EXTRA_ARGS --trace-startup-format=json --trace-startup-file=/Volumes/SystemRoot$STARTUP_TRACE" ;;
esac
# START_CHROME_ARGS
# No GPU process unless CHROME_GPU_ARGS says otherwise: set and empty leaves the choice to Chrome, a value replaces the switch.
: "${CHROME_GPU_ARGS=--disable-gpu}"
export CHROME_ARGS="--no-sandbox --user-data-dir=/wlprofile ${CHROME_GPU_ARGS} --no-first-run --no-default-browser-check --disable-background-networking --disable-component-update --disable-sync --disable-breakpad --disable-crash-reporter ${CHROME_EXTRA_ARGS} file:///wlpage/page.html"
# END_CHROME_ARGS
export CHROME_LOG_PREFIX=chrome-sr CHROME_SR_SERIES="$P"
. "$DARLING_SRC_DIR/build-freebsd/tmp-run-sweep.sh"
valid=0; i=1
while [ $valid -lt "$N" ] && [ $i -le $((2*N)) ]; do
	# disk guard: stop between runs at >= SERIES_DISK_STOP (default 85) % root use
	DISK_USE=$(df -P / | awk 'NR==2{gsub("%","",$5); print $5+0}')
	[ "$DISK_USE" -ge "${SERIES_DISK_STOP:-85}" ] && { echo "SERIES-STOP reason=disk use=${DISK_USE}% after=$((i-1))"; series_abort_record reason disk; series_abort_record stage series-loop; break; }
	S=$P$i
	L=$DARLING_BUILD_DIR/chrome-sr-$S.log
	PNG=$DARLING_BUILD_DIR/chrome-sr-$S.png
	(
		# START_SNAP_SERIES
		# The window appears at an unknown second and the run may die a few seconds later, so one shot at a
		# fixed time misses it: look every SNAP_EVERY s and keep the last frame that had a mapped view
		# (until a view shows up, the last frame at all).
		seen=0
		# kill -0 $$: never outlive an interrupted batch
		while sleep "${SNAP_EVERY:-2}" && kill -0 $$ 2>/dev/null; do
			grep -aq GUEST-EXEC "$L" 2>/dev/null || continue
			# swaymsg finds the series' own sway only through its IPC socket (private XDG_RUNTIME_DIR, no SWAYSOCK in the env);
			# get_tree is one JSON text, tiling and floating views both carry "shell" (floating-count check: series-count-selftest.sh);
			# no socket, or swaymsg failing/empty, is "unknown", never 0
			SS=$SWAYSOCKF; [ -S "$SS" ] || SS=
			TREE=$([ -n "$SS" ] && SWAYSOCK=$SS swaymsg -t get_tree 2>/dev/null)
			if [ -n "$TREE" ]; then w=$(printf '%s\n' "$TREE" | grep -c '"shell"'); else w=unknown; fi
			case $w in 0|unknown) [ "$seen" = 1 ] && continue ;; *) seen=1 ;; esac
			grim "$PNG.part" >/dev/null 2>&1 && mv -f "$PNG.part" "$PNG" && echo "SNAP windows=$w png=$PNG" >> "$L"
		done
		# END_SNAP_SERIES
	) &
	SNAPPID=$!
	# START_RUN_WRAP_LOG
	# The wrapper refuses to overwrite an existing log (chrome-wl-run.sh), so a log left from an
	# earlier run keeps its old WRAPPER_START while the series counted its GUEST-EXEC as valid.
	# Keep the wrapper's own output (it went to /dev/null: the reason a dead run left no trace)
	# and remember the launch epoch for the freshness guard below.
	_START_EPOCH=$(date +%s)
	sh "$DARLING_SRC_DIR/build-freebsd/chrome-wl-run.sh" "$S" "$T" DARLING_KEEP_LOCAL=1 DARLING_SR_RUN=1 $CHROME_SR_EXTRA > "$DARLING_BUILD_DIR/chrome-sr-$S-runwrap.log" 2>&1 &
	WRAPPID=$!
	wait "$WRAPPID" # a trap of the batch is answered while it waits
	WRAPPID=""
	_WRAP_START=$(sed -n 's/^WRAPPER_START=\([0-9][0-9]*\).*/\1/p' "$L" 2>/dev/null | head -1)
	# END_RUN_WRAP_LOG
	if [ -n "$STARTUP_TRACE" ]; then
		if mv -f "$STARTUP_TRACE" "$DARLING_BUILD_DIR/chrome-sr-$S-startup-trace.json" 2>/dev/null; then
			echo "STARTUP-TRACE run=$S file=$DARLING_BUILD_DIR/chrome-sr-$S-startup-trace.json"
		else
			_why=$(LC_ALL=C sed -n 's/.*\(Startup tracing failed.*\)/\1/p' "$L" 2>/dev/null | tail -1)
			echo "STARTUP-TRACE run=$S missing: ${_why:-the log of the run names no reason, it may have ended before --trace-startup-duration}"
		fi
	fi
	kill $SNAPPID 2>/dev/null; wait $SNAPPID 2>/dev/null; rm -f "$PNG.part"
	# START_LOADED_DYLIB_LOG
	# Record the verified loaded-dylib md5 as the first line of the run's internal log.
	if [ -f "$L" ] && ! grep -aq '^LOADED-DYLIB md5=' "$L"; then
		_ltmp="$L.ldl.$$"
		if { printf '%s\n' "$_LOADED_DYLIB_LINE"; cat "$L"; } > "$_ltmp"; then
			mv -f "$_ltmp" "$L"
		else
			rm -f "$_ltmp"
		fi
	fi
	# END_LOADED_DYLIB_LOG
	# a run is invalid (not counted, retried; series-count.sh skips logs with RUN-INVALID) when the series' own sway was not healthy
	# after it: that is a Wayland-side failure, not a Chrome result. A guest that never calls wl_display_connect with a healthy
	# sway stays counted (that is a guest stall; SERIES_RETRY_NOWL=1 retries those as well).
	INV=""
	if ! sway_ok; then INV=sway-down
	elif [ "${SERIES_RETRY_NOWL:-0}" = 1 ] && ! grep -aq "wl_display_connect returned" "$L"; then INV=wayland-not-connected
	# START_RUN_FRESH_GUARD
	# Validness is guarded by the log's freshness, not by the presence of GUEST-EXEC: a log whose
	# WRAPPER_START is missing or older than this launch is yesterday's and proves nothing.
	elif [ -z "$_WRAP_START" ] || [ "$_WRAP_START" -lt "$_START_EPOCH" ]; then INV=stale-log
	# END_RUN_FRESH_GUARD
	fi
	if [ -n "$INV" ]; then
		if [ "$INV" = stale-log ]; then
			echo "RUN-INVALID run=$S reason=stale-log wrapper_start=${_WRAP_START:-missing} launch=$_START_EPOCH (internal log not written by this run, not counted, retrying)"
		else
			echo "RUN-INVALID run=$S reason=$INV sway_pid=$SWAYPID display=$WAYLAND_DISPLAY (not counted, retrying)"
		fi
		echo "RUN-INVALID reason=$INV" >> "$L"
		sway_ok || { kill $SWAYPID 2>/dev/null; start_sway || { series_abort sway sway-restart; break; }; }
	elif grep -aq GUEST-EXEC "$L"; then valid=$((valid+1)); fi
	sh "$DARLING_SRC_DIR/build-freebsd/chrome-run-summary.sh" "$L"
	# crash class (133 SIGTRAP, 134 ABRT, 139 SEGV): IMAGES line (load bases) + image+offset frames, saved as chrome-sr-<run>-crash.txt
	case $(sed -n 's/^WRAPPER_RC=//p' "$L" | tail -1) in 132|133|134|139)
		sh "$DARLING_SRC_DIR/build-freebsd/guest-abort-symbolize.sh" "$L" 2>/dev/null | cut -c1-1500 | tee "$DARLING_BUILD_DIR/chrome-sr-$S-crash.txt" ;;
	esac
	i=$((i+1))
done
[ -n "$CONJPID" ] && kill $CONJPID 2>/dev/null
# stop sway, then let its wrapper reap it and record SWAY-EXIT rc=0 before the
# wrapper is killed — otherwise the rc file ends at sway=up and the clean
# end-of-series exit is lost (measured: the wrapper was killed mid-reap).
kill $SWAYPID 2>/dev/null
_i=0; while kill -0 "$SWAYWRAP" 2>/dev/null && [ $_i -lt 5 ]; do sleep 1; _i=$((_i+1)); done
kill -9 $SWAYPID 2>/dev/null
[ -n "$SWAYWRAP" ] && kill $SWAYWRAP 2>/dev/null
[ -n "$SWAYRDPID" ] && kill $SWAYRDPID 2>/dev/null
rm -f "$SWAYERRF" 2>/dev/null
rm -rf "$XR"
echo "BATCH-DONE $P valid=$valid"
# a red gate the batch ran through still owns the outcome: the batch exits red even when every browser run passed
if [ "${_gate_red:-0}" = 1 ]; then exit 1; fi
