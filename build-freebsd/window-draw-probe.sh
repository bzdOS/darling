#!/bin/sh
# window-draw-probe.sh - an NSWindow filled with pure red (tests/src/window-draw-probe.c, no Chrome) on the Wayland
# backend, run like the Chrome series runs (own headless sway in a private 0700 XDG_RUNTIME_DIR, launch-dynamic under
# sudo, DARLING_GUEST_EXPOSE). After SNAP seconds: swaymsg get_tree (own socket) for a mapped view, grim snapshot,
# pixel colour at the centre of the window buffer (view origin + 200,150). Needs DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR. Env: WAIT (default 60),
# SNAP (default 12; above 30, with WAIT above it, the delayed visibility series reaches t+30s), WD_MODE=plain|alert (default both: red NSWindow, then modal NSAlert panel, white at 20,20), WL_DEBUG=1 (WAYLAND_DEBUG=1 in the guest).
# Output: WINDOW-DRAW-VERDICT pass|fail mapped=<y|n> color=<rgb> expected=255,0,0 ; rc 0 on pass.
# Gate mode (--gate [list-file]): one headless sway for the named window probes; each probe is
# built and run by guest-probe.sh (locks/build/verdict/server-crash/stale-image checks stay there).
# A probe with no verdict, or rc!=0, marks the gate red but does not stop the rest.
# One summary line: WINDOW-GATE-VERDICT pass|FAIL ok=N fail=M ... ; rc 0 on pass.
V=WINDOW-DRAW-VERDICT; EXP=255,0,0; MODE=${WD_MODE:-plain}
[ "$MODE" = alert ] && EXP=255,255,255
fail() { echo "$V fail mode=$MODE mapped=${2:-n} color=${3:-none} expected=$EXP [$1]"; exit 1; }
SRC=$DARLING_SRC_DIR; BD=$DARLING_BUILD_DIR; OD=$DARLING_OVERLAY
# 0, no, off and false are off, as in darling/env_switch.h
case ${WL_DEBUG:-} in 0*|[Nn][Oo]|[Oo][Ff][Ff]|[Ff][Aa][Ll][Ss][Ee]) WL_DEBUG= ;; esac
[ -n "$SRC" ] && [ -n "$BD" ] && [ -n "$OD" ] || fail "env not set"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
WG_LAUNCHER_PID=${WG_LAUNCHER_PID:-$PPID}
WG_LAUNCHER_START=${WG_LAUNCHER_START:-$(ps -o lstart= -p "$WG_LAUNCHER_PID" 2>/dev/null | awk '{$1=$1;print}')}
export WG_LAUNCHER_PID WG_LAUNCHER_START
# START_WINDOW_GATE
# window gate probes: animation-delegate-probe display-mode-probe frame-pacing-probe tracking-area-probe wayland-event-wake-probe key-repeat-probe window-occlusion-probe appkit-window-notes-probe window-resize-animation-probe composite-only-probe window-query-quiet-probe window-size-limits-probe field-editor-probe own-window-activation-probe window-coordinates-probe window-compositor-size-probe wayland-connection-lost-probe pasteboard-probe function-keys-probe window-decoration-probe window-drag-probe window-fullscreen-probe key-bindings-probe sheet-end-probe character-step-probe toolbar-view-probe window-closed-early-probe wayland-drag-probe window-freed-references-probe main-menu-strip-probe child-window-probe sheet-parent-probe appkit-misc-stubs-probe layout-pass-probe file-dialog-path-probe popup-cell-probe window-scale-probe event-discard-probe event-queue-keeps-probe view-snapshot-probe button-creators-probe table-views-probe low-cell-text-probe
if [ "${1:-}" = "--gate" ]; then
	GV=WINDOW-GATE-VERDICT
	GATE_PID=$$
	GATE_PROBE_PID=
	ORPHAN_WATCH_PID=
	GUEST_PROBE="${WINDOW_GATE_GUEST_PROBE:-$SRC/build-freebsd/guest-probe.sh}"
	# START_WINDOW_GATE_SHARE
	# Contract: the processor share of a window is that of guest-probe.sh and selftests-run.sh, one file for all three.
	# A probe that failed while the machine got less than STARVED_SHARE of its processor runs once more, alone, after
	# the list; its second result is final, and a second starved failure reads "FAIL starved share=NN" with starved=N in
	# the summary. More than AGAIN_MOST failures in one run retry nobody, and the gate stays red.
	NAME=window-gate
	eval "$(sed -n '/^# START_METER$/,/^# END_METER$/p;/^# START_PROCESSOR_SHARE$/,/^# END_PROCESSOR_SHARE$/p' "$SRC/build-freebsd/guest-probe.sh")"
	METER_LOG="${BD}/${NAME}.meter"
	METER=${PROBE_METER:-}
	GATE_METER_BIN=
	gate_meter_start() {
		if [ -z "$METER" ] && [ "${WINDOW_GATE_SELFTEST:-}" != 1 ]; then
			GATE_METER_BIN=$(mktemp "${BD}/wg-meter.XXXXXX") || return 1
			if "${PROBE_HOST_CC:-cc}" -O2 -o "$GATE_METER_BIN" "$SRC/build-freebsd/host-meter.c" >&2; then
				METER="$GATE_METER_BIN"
			else
				rm -f "$GATE_METER_BIN"; GATE_METER_BIN=
				echo "$GV DETAIL the processor meter did not build, no probe runs again"
			fi
		fi
		meter_start
	}
	gate_meter_stop() {
		meter_stop
		[ -z "$GATE_METER_BIN" ] || { rm -f "$GATE_METER_BIN"; GATE_METER_BIN=; }
	}
	gate_probe_once() { # probe-name seconds probe-cmd...
		_p=$1; _sec=$2; shift 2
		_from=$(date +%s)
		_out_f=$(mktemp "${TMPDIR:-/tmp}/wg-out.XXXXXX") || { echo "$GV FAIL mktemp probe output"; return 1; }
		( exec python3 -c 'import os,sys; os.setsid(); os.execvp(sys.argv[1], sys.argv[1:])' "$@" "$_p" "$_sec" ) > "$_out_f" 2>&1 </dev/null &
		GATE_PROBE_PID=$!
		wait "$GATE_PROBE_PID"; _rc=$?
		_out=$(cat "$_out_f"); rm -f "$_out_f"
		GATE_PROBE_PID=
		_to=$(date +%s)
		_line=$(printf '%s\n' "$_out" | grep -a '^PROBE-OK\|^PROBE-FAIL\|^PROBE-RAN \|^PROBE-UNTESTED' | tail -1)
		case "$_line" in
		PROBE-OK*) _verdict=pass ;;
		PROBE-FAIL*|PROBE-RAN*|PROBE-UNTESTED*) _verdict=fail ;;
		*) _verdict=no-verdict ;;
		esac
		# rc!=0 is red even if a verdict line says OK
		if [ "$_rc" -ne 0 ] && [ "$_verdict" = pass ]; then _verdict=fail; fi
		_got=$(meter_share "$_from" "$_to")
		_share=${_got%% *}
		if [ -n "$_share" ]; then
			echo "WINDOW-GATE-DETAIL ran $_p $_verdict share=$_share"
		else
			echo "WINDOW-GATE-DETAIL ran $_p $_verdict"
		fi
	}
	gate_item_line() { # probe-name verdict [share]
		case "$2" in
		pass) _ok=$((_ok+1)); echo "$GV item $1 pass" ;;
		fail) _fail=$((_fail+1)); _bad="$_bad $1:fail"; echo "$GV item $1 FAIL" ;;
		no-verdict) _fail=$((_fail+1)); _bad="$_bad $1:no-verdict"; echo "$GV item $1 FAIL no-verdict" ;;
		starved) _fail=$((_fail+1)); _starved=$((_starved+1)); _bad="$_bad $1:starved"; echo "$GV item $1 FAIL starved share=$3" ;;
		esac
	}
	gate_read_list() { # file
		awk '/^[[:space:]]*(#|$)/{next}{print $1, ($2 ? $2 : 120)}' "$1"
	}
	window_gate_run() { # list-file probe-cmd...
		_list=$1; shift
		_ok=0; _fail=0; _bad=""; _starved=0; _retried=0; _run_fail=0; _prov=""
		gate_meter_start
		while read -r _p _sec; do
			[ -n "$_p" ] || continue
			_s=${_sec:-120}
			gate_probe_once "$_p" "$_s" "$@"
			_prov="$_prov $_p|$_s|$_verdict|${_share:-}|$_from|$_to"
			[ "$_verdict" = pass ] || _run_fail=$((_run_fail+1))
		done < "$_list"
		if [ "$_run_fail" -gt "$AGAIN_MOST" ]; then
			echo "WINDOW-GATE-DETAIL $_run_fail probes failed, more than $AGAIN_MOST: none runs again"
			for _row in $_prov; do
				_p=${_row%%|*}; _rest=${_row#*|}; _rest=${_rest#*|}; _verdict=${_rest%%|*}
				gate_item_line "$_p" "$_verdict"
			done
		else
			for _row in $_prov; do
				_p=${_row%%|*}; _rest=${_row#*|}; _sec=${_rest%%|*}; _rest=${_rest#*|}
				_verdict=${_rest%%|*}; _rest=${_rest#*|}; _share=${_rest%%|*}; _rest=${_rest#*|}
				_from=${_rest%%|*}; _to=${_rest#*|}
				if [ "$_verdict" != pass ] && [ -n "$_share" ] && [ "$_share" -lt "$STARVED_SHARE" ]; then
					_retried=$((_retried+1))
					echo "WINDOW-GATE-DETAIL item $_p failed at share=$_share ($_from..$_to), below $STARVED_SHARE: not measured, running it again alone"
					gate_probe_once "$_p" "$_sec" "$@"
					if [ "$_verdict" != pass ] && [ -n "$_share" ] && [ "$_share" -lt "$STARVED_SHARE" ]; then
						gate_item_line "$_p" starved "$_share"
					else
						gate_item_line "$_p" "$_verdict"
					fi
				else
					gate_item_line "$_p" "$_verdict"
				fi
			done
		fi
		gate_meter_stop
		if [ "$_fail" -eq 0 ]; then echo "$GV pass ok=$_ok fail=0 retried=$_retried starved=$_starved"; return 0; fi
		echo "$GV FAIL ok=$_ok fail=$_fail bad=$_bad retried=$_retried starved=$_starved"; return 1
	}
	# END_WINDOW_GATE_SHARE
	# selftest: pure function/flow check, no sway, no slot dirs, before locks
	if [ "${WINDOW_GATE_SELFTEST:-}" = 1 ]; then
		_t=$(mktemp -d "${TMPDIR:-/tmp}/wg-selftest.XXXXXX") || { echo "$GV FAIL selftest-mktemp"; exit 1; }
		cat > "$_t/fake-probe.sh" <<'F'
#!/bin/sh
_p=$1
_n=$(cat "$WG_TEST_DIR/count.$_p" 2>/dev/null); _n=$((_n+1)); echo "$_n" > "$WG_TEST_DIR/count.$_p"
echo "$_p" >> "$WG_TEST_DIR/calls"
[ "$WG_CASE" = ran-order ] && echo "WG-SELFTEST-MARK start $_p" >> "$WG_TEST_DIR/trace"
if [ "$WG_CASE" = sig ] && [ "$_p" = second-probe ]; then
  kill -TERM "$(cat "$WG_TEST_DIR/gate.pid" 2>/dev/null)" 2>/dev/null
  sleep 2
fi
w=1.000; say="PROBE-OK $_p: ok"; rc=0
case "$WG_CASE:$_p:$_n" in
  starved-pass:starved-once:1) w=10.000; say="PROBE-FAIL starved-once: timeout"; rc=1 ;;
  starved-pass:starved-once:*) ;;
  starved-twice:starved-twice:*) w=10.000; say="PROBE-FAIL starved-twice: timeout"; rc=1 ;;
  fed-fail:fed-fail:*) say="PROBE-FAIL fed-fail: wrong"; rc=1 ;;
  too-many:st-*:*) w=10.000; say="PROBE-FAIL $_p: timeout"; rc=1 ;;
  ran-order:*:*) ;;
  sig:*:*) ;;
  base:good-probe:*) ;;
  base:bad-probe:*) say="PROBE-FAIL bad-probe: boom"; rc=1 ;;
  base:empty-probe:*) say="something else" ;;
  base:rc-probe:*) say="PROBE-OK rc-probe: says ok"; rc=7 ;;
  *) say="PROBE-FAIL $_p: unknown"; rc=1 ;;
esac
awk -v now="$(date +%s)" -v w="$w" 'BEGIN {
  for (i = 0; i < 100; i++) printf "%.3f 1.000 0.000\n", now
  for (i = 0; i < 25; i++) printf "%.3f %s 0.000\n", now, w
}' > "$METER_LOG"
echo "$say"
exit $rc
F
		chmod +x "$_t/fake-probe.sh"
		export WG_TEST_DIR="$_t" METER_LOG="$_t/meter"
		wg_fail() { echo "$GV SELFTEST FAIL $*"; rm -rf "$_t"; exit 1; }
		wg_case() { # name expected-calls expected-rc check...
			_case=$1; _calls=$2; _want_rc=$3; shift 3
			: > "$_t/calls"; rm -f "$_t"/count.*
			WG_CASE=$_case; export WG_CASE
			_o=$(window_gate_run "$_t/list.txt" sh "$_t/fake-probe.sh" 2>&1); _rc=$?
			_got=$(wc -l < "$_t/calls" | tr -d ' ')
			echo "WG-SELFTEST case=$_case calls=$_got rc=$_rc"
			printf '%s\n' "$_o"
			_bad=
			[ "$_got" = "$_calls" ] && [ "$_rc" = "$_want_rc" ] || _bad=" calls=$_got want=$_calls rc=$_rc want=$_want_rc"
			for _want in "$@"; do
				case $_want in
				\!*) printf '%s\n' "$_o" | grep -qF -- "${_want#\!}" && _bad="$_bad unexpected(${_want#\!})" ;;
				*) printf '%s\n' "$_o" | grep -qF -- "$_want" || _bad="$_bad missing($_want)" ;;
				esac
			done
			[ -z "$_bad" ] || wg_fail "$_case:$_bad"
		}
		cat > "$_t/list.txt" <<'L'
good-probe 10
bad-probe 10
empty-probe 10
rc-probe 10
L
		wg_case base 4 1 \
			"WINDOW-GATE-DETAIL ran good-probe pass share=100" \
			"WINDOW-GATE-DETAIL ran bad-probe fail share=100" \
			"WINDOW-GATE-DETAIL ran rc-probe fail share=100" \
			"$GV item good-probe pass" "$GV item bad-probe FAIL" \
			"$GV item empty-probe FAIL no-verdict" "$GV item rc-probe FAIL" \
			"$GV FAIL ok=1 fail=3 bad=" "retried=0 starved=0" '!starved share='
		printf 'starved-once 10\n' > "$_t/list.txt"
		wg_case starved-pass 2 0 \
			"WINDOW-GATE-DETAIL ran starved-once fail share=35" \
			"WINDOW-GATE-DETAIL ran starved-once pass share=100" \
			"WINDOW-GATE-DETAIL item starved-once failed at share=35 " \
			"$GV item starved-once pass" \
			"$GV pass ok=1 fail=0 retried=1 starved=0" '!FAIL starved share='
		printf 'starved-twice 10\n' > "$_t/list.txt"
		wg_case starved-twice 2 1 \
			"WINDOW-GATE-DETAIL ran starved-twice fail share=35" \
			"$GV item starved-twice FAIL starved share=35" \
			"$GV FAIL ok=0 fail=1 bad= starved-twice:starved retried=1 starved=1"
		printf 'fed-fail 10\n' > "$_t/list.txt"
		wg_case fed-fail 1 1 \
			"$GV item fed-fail FAIL" \
			"$GV FAIL ok=0 fail=1 bad= fed-fail:fail retried=0 starved=0" '!starved share='
		awk -v n="$AGAIN_MOST" 'BEGIN { for (i = 1; i <= n + 1; i++) printf "st-%d 10\n", i }' > "$_t/list.txt"
		wg_case too-many $((AGAIN_MOST+1)) 1 \
			"WINDOW-GATE-DETAIL $((AGAIN_MOST+1)) probes failed, more than $AGAIN_MOST: none runs again" \
			"$GV FAIL ok=0 fail=$((AGAIN_MOST+1)) " "retried=0 starved=0" '!FAIL starved share='
		# the first "ran" line must be printed before the second probe starts, in the same output
		printf 'first-probe 10\nsecond-probe 10\n' > "$_t/list.txt"
		WG_CASE=ran-order; export WG_CASE
		: > "$_t/calls"; : > "$_t/trace"; rm -f "$_t"/count.*
		_o=$(window_gate_run "$_t/list.txt" sh "$_t/fake-probe.sh" >> "$_t/trace" 2>&1); _rc=$?
		_got=$(wc -l < "$_t/calls" | tr -d ' ')
		_ran=$(grep -nF 'WINDOW-GATE-DETAIL ran first-probe' "$_t/trace" | head -1 | cut -d: -f1)
		_mark=$(grep -nF 'WG-SELFTEST-MARK start second-probe' "$_t/trace" | head -1 | cut -d: -f1)
		[ "$_got" = 2 ] && [ "$_rc" = 0 ] || wg_fail "ran-order: calls=$_got rc=$_rc"
		[ -n "$_ran" ] && [ -n "$_mark" ] && [ "$_ran" -lt "$_mark" ] || wg_fail "ran-order: ran-first=$_ran mark-second=$_mark"
		echo "WG-SELFTEST case=ran-order calls=$_got rc=$_rc ran-first-line=$_ran mark-second-line=$_mark"
		sed -n '1,8p' "$_t/trace"
		# a signal aborts the gate itself: the meter must die on EXIT and the first "ran" line must already be out
		cat > "$_t/fake-meter.sh" <<'M'
#!/bin/sh
echo "$$" > "$WG_TEST_DIR/meter.pid"
exec sleep 86400
M
		chmod +x "$_t/fake-meter.sh"
		printf 'first-probe 10\nsecond-probe 10\n' > "$_t/sig.list"
		(
			WINDOW_GATE_SELFTEST=2 DARLING_LOCK_HELD=1 WG_CASE=sig \
			WINDOW_GATE_GUEST_PROBE="$_t/fake-probe.sh" PROBE_METER="$_t/fake-meter.sh" \
			sh "$0" --gate "$_t/sig.list" > "$_t/sig.log" 2>&1
		) & _gate_pid=$!
		_i=0; while kill -0 "$_gate_pid" 2>/dev/null && [ "$_i" -lt 20 ]; do sleep 1; _i=$((_i+1)); done
		if kill -0 "$_gate_pid" 2>/dev/null; then kill -TERM "$_gate_pid" 2>/dev/null; wg_fail "sig: gate did not exit"; fi
		wait "$_gate_pid"; _sig_rc=$?
		_meter_pid=$(cat "$_t/meter.pid" 2>/dev/null)
		[ -n "$_meter_pid" ] || wg_fail "sig: meter never started"
		! kill -0 "$_meter_pid" 2>/dev/null || wg_fail "sig: meter $_meter_pid still alive after rc=$_sig_rc"
		[ "$_sig_rc" -ne 0 ] || wg_fail "sig: rc=0 after TERM"
		grep -qF 'WINDOW-GATE-DETAIL ran first-probe' "$_t/sig.log" || wg_fail "sig: no ran line for first probe"
		echo "WG-SELFTEST case=sig rc=$_sig_rc meter=$_meter_pid=gone ran-first=yes"
		sed -n '1,8p' "$_t/sig.log"
		rm -rf "$_t"
		echo "$GV SELFTEST pass base=red starved-pass=green starved-twice=red fed-fail=no-retry too-many=$((AGAIN_MOST+1))=no-retry ran-order=streamed sig=meter-stopped"
		exit 0
	fi
	shift
	GATE_LIST=${1:-$SRC/build-freebsd/window-probes.txt}
	[ -f "$GATE_LIST" ] || { echo "$GV FAIL no list: $GATE_LIST"; exit 1; }
	_list=$(mktemp "${TMPDIR:-/tmp}/wg-list.XXXXXX") || { echo "$GV FAIL mktemp list"; exit 1; }
	gate_read_list "$GATE_LIST" > "$_list"
	[ -s "$_list" ] || { rm -f "$_list"; echo "$GV FAIL empty list: $GATE_LIST"; exit 1; }
	# own run lock (guest-probe.sh also takes locks; this keeps the whole gate serialized)
	if [ -z "$DARLING_LOCK_HELD" ]; then
		rm -f "$_list"; WG_LAUNCHER_PID=$WG_LAUNCHER_PID WG_LAUNCHER_START=$WG_LAUNCHER_START DARLING_LOCK_HELD=1 exec lockf -t 0 "$BD/.darling-run.lock" sh "$0" --gate "$GATE_LIST"
	fi
	RUN=$(mktemp -d /tmp/wg-probe-run.XXXXXX) || { rm -f "$_list"; echo "$GV FAIL mktemp rundir"; exit 1; }
	XR=$RUN/xdg; mkdir -p "$XR" && chmod 700 "$XR"
	SWAYPID=
	ICON_WATCH_PID=
	cleanup_gate() {
		if [ -n "$ORPHAN_WATCH_PID" ]; then
			kill "$ORPHAN_WATCH_PID" 2>/dev/null
			wait "$ORPHAN_WATCH_PID" 2>/dev/null
		fi
		if [ -n "$GATE_PROBE_PID" ]; then
			kill -TERM -- "-$GATE_PROBE_PID" 2>/dev/null
			sleep 1
			kill -KILL -- "-$GATE_PROBE_PID" 2>/dev/null
			GATE_PROBE_PID=
		fi
		if [ -n "$ICON_WATCH_PID" ]; then
			kill "$ICON_WATCH_PID" 2>/dev/null
			wait "$ICON_WATCH_PID" 2>/dev/null
		fi
		gate_meter_stop
		[ -n "$SWAYPID" ] && kill "$SWAYPID" 2>/dev/null
		[ -n "$SWAYPID" ] && sleep 1 && kill -9 "$SWAYPID" 2>/dev/null
		rm -rf "$RUN"; rm -f "$_list"
	}
	trap cleanup_gate EXIT
	trap 'exit 2' INT TERM HUP
	orphan_watch() {
		while :; do
			sleep 1
			_l=$(ps -o lstart= -p "$WG_LAUNCHER_PID" 2>/dev/null | awk '{$1=$1;print}')
			[ -n "$_l" ] && [ "$_l" = "$WG_LAUNCHER_START" ] || break
		done
		echo "$GV FAIL orphan: launcher $WG_LAUNCHER_PID died, stopping sway and current probe"
		kill -TERM "$GATE_PID" 2>/dev/null
	}
	if [ -n "$WG_LAUNCHER_PID" ] && [ "$WG_LAUNCHER_PID" != 1 ] && [ -n "$WG_LAUNCHER_START" ]; then
		orphan_watch & ORPHAN_WATCH_PID=$!
	fi
	if [ "${WINDOW_GATE_SELFTEST:-}" = 2 ]; then
		[ -z "${WG_TEST_DIR:-}" ] || echo "$$" > "$WG_TEST_DIR/gate.pid"
		WD=fake
	else
	# START_WAYLAND_ACTIVATION_GATE
	# sway only marks urgent by default; own-window activation needs focus_on_window_activation focus.
	GATE_SWAY_CONF="$RUN/sway-gate.conf"
	: > "$GATE_SWAY_CONF"
	for _sysconf in "$HOME/.sway/config" "${XDG_CONFIG_HOME:-$HOME/.config}/sway/config" /usr/local/etc/sway/config /etc/sway/config; do
		if [ -r "$_sysconf" ]; then
			echo "include $_sysconf" >> "$GATE_SWAY_CONF"
			break
		fi
	done
	echo "focus_on_window_activation focus" >> "$GATE_SWAY_CONF"
	# END_WAYLAND_ACTIVATION_GATE
	# window-compositor-size-probe presses Super+f; an included configuration need not bind it
	echo "bindsym --no-warn Mod4+f fullscreen toggle" >> "$GATE_SWAY_CONF"
	# window-drag-probe moves and resizes a window, which sway grants to a floating one only
	echo 'for_window [title="^window-drag-floating$"] floating enable' >> "$GATE_SWAY_CONF"
	# toolbar-view-probe reads the frame of a window that grows by a row, which sway grants to a floating one only
	echo 'for_window [title="^toolbar-view-floating$"] floating enable' >> "$GATE_SWAY_CONF"
	# child-window-probe measures a child against its floating parent's corner on the output
	echo 'for_window [title="^child-window-floating$"] floating enable' >> "$GATE_SWAY_CONF"

	XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=wayland-wg WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
		sway -c "$GATE_SWAY_CONF" --unsupported-gpu > "$RUN/sway.log" 2>&1 &
	SWAYPID=$!
	i=0; while [ ! -S "$XR/wayland-1" ] && [ $i -lt 30 ]; do sleep 1; i=$((i+1)); done
	WD=$(ls "$XR" | grep -E "^wayland-[0-9]+$" | head -1)
	[ -n "$WD" ] || { echo "$GV FAIL sway did not start"; exit 1; }
	fi
	# the drag-icon case asks for grim samples of the headless sway frame through $XR;
	# the watcher lives until the gate ends, and every grim/python error is written into the answer
	if [ "$WD" != fake ] && grep -q '^wayland-drag-probe' "$_list"; then
		icon_answer() { # request response number
			_tmp="$2.tmp"
			_coords=$(cat "$1" 2>&1) || _coords="ERROR reading request: $_coords"
			case "$_coords" in
			ERROR*) printf 'ERROR %s\n' "$_coords" > "$_tmp"; mv -f "$_tmp" "$2"; return ;;
			esac
			_png="$RUN/icon-$3.png"; _err="$RUN/icon-$3.err"; _out="$RUN/icon-$3.out"
			XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=$WD grim "$_png" > "$_out" 2> "$_err" &
			_child=$!
			wait "$_child"; _grc=$?; _child=
			if [ "$_grc" -ne 0 ]; then
				{ printf 'ERROR grim rc=%d\n' "$_grc"; cat "$_out" "$_err"; } > "$_tmp"
				mv -f "$_tmp" "$2"
				return
			fi
			python3 - "$_png" "$_coords" > "$_out" 2> "$_err" <<'PY' &
import sys, zlib, struct
d = open(sys.argv[1], 'rb').read()
pos = 8; idat = b''
while pos < len(d):
    n, t = struct.unpack('>I4s', d[pos:pos+8]); body = d[pos+8:pos+8+n]
    if t == b'IHDR': w, h, bd, ct = struct.unpack('>IIBB', body[:10])
    if t == b'IDAT': idat += body
    pos += 12 + n
bpp = {2: 3, 6: 4}[ct]
nums = [int(v) for v in sys.argv[2].split()]
ax, ay = nums[0], nums[1]
pts = [(ax + nums[i], ay + nums[i + 1]) for i in range(2, len(nums), 2)]
raw = zlib.decompress(idat); st = w * bpp + 1; prev = bytes(w * bpp)
rows = {}
for y in range(h):
    f = raw[y*st]; line = bytearray(raw[y*st+1:(y+1)*st])
    for i in range(len(line)):
        a = line[i-bpp] if i >= bpp else 0; b = prev[i]; c = prev[i-bpp] if i >= bpp else 0
        if f == 1: line[i] = (line[i] + a) & 255
        elif f == 2: line[i] = (line[i] + b) & 255
        elif f == 3: line[i] = (line[i] + ((a + b) >> 1)) & 255
        elif f == 4:
            p = a + b - c; pa, pb, pc = abs(p-a), abs(p-b), abs(p-c)
            line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
    prev = bytes(line)
    for j, (px, py) in enumerate(pts):
        if y == min(h - 1, max(0, h * py // 1000)): rows[j] = prev
for j, (px, py) in enumerate(pts):
    if j not in rows: raise ValueError('no row for sample %d' % j)
    x = min(w - 1, max(0, w * px // 1000))
    print('%d,%d,%d' % tuple(rows[j][x*bpp:x*bpp+3]))
PY
			_child=$!
			wait "$_child"; _prc=$?; _child=
			if [ "$_prc" -ne 0 ]; then
				{ printf 'ERROR python rc=%d\n' "$_prc"; cat "$_out" "$_err"; } > "$_tmp"
				mv -f "$_tmp" "$2"
				return
			fi
			mv -f "$_out" "$2"
		}
		(
			_child=
			trap 'kill "$_child" 2>/dev/null; exit 0' TERM INT
			while kill -0 "$SWAYPID" 2>/dev/null; do
				for _req in "$XR"/drag-icon-req-*; do
					[ -f "$_req" ] || continue
					_n=${_req##*-}
					_resp="$XR/drag-icon-resp-$_n"
					[ -f "$_resp" ] && continue
					icon_answer "$_req" "$_resp" "$_n"
				done
				sleep 0.2
			done
		) &
		ICON_WATCH_PID=$!
	fi
	# probe runs inherit the compositor socket; guest-probe.sh handles build/launch/verdict/crash/stale images
	window_gate_run "$_list" env PROBE_ENV="XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=$WD DARLING_GUEST_EXPOSE=$XR" sh "$GUEST_PROBE"
	_rc=$?
	[ "$_rc" -eq 0 ] || exit "$_rc"
	# a passing run must have printed the summary line
	exit 0
fi
# END_WINDOW_GATE
if [ -z "$DARLING_LOCK_HELD" ]; then
	DARLING_LOCK_HELD=1 lockf -t 0 "$BD/.darling-run.lock" sh "$0" "$@"; rc=$?
	[ $rc -eq 75 ] && fail "lock busy"; exit $rc
fi
# both windows in one run of the script: the plain NSWindow (red) and the modal NSAlert panel (white); WD_MODE=plain|alert runs one
if [ -z "$WD_MODE" ]; then
	rc=0
	WD_MODE=plain WINDOW_DRAW_ALERT= sh "$0" "$@" || rc=1
	WD_MODE=alert WINDOW_DRAW_ALERT=1 sh "$0" "$@" || rc=1
	exit $rc
fi
SDK_FLAT="$BD/bundle-principal-class-test/sdk-flat"; T=window-draw-probe-macho
W=$(mktemp -d "$BD/window-draw-probe.XXXXXX") || { echo "FATAL: mktemp workdir failed for window-draw-probe" >&2; exit 1; }
cleanup() { [ -n "${_pl_pid:-}" ] && probe_owned_kill; rm -rf "$W"; }
trap cleanup EXIT INT TERM HUP
[ -d "$SDK_FLAT/usr/include" ] || fail "no flattened SDK"
clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
	-I"$SRC/tests/vendor/fakesdk" -I"$SDK_FLAT/usr/include" -c "$SRC/tests/src/window-draw-probe.c" -o "$W/probe.o" &&
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "$OD" -Z -o "$SRC/tests/$T" "$W/probe.o" \
	"$OD/usr/lib/AppKitExtras.dylib" \
	"$OD/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" \
	"$OD/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"$OD/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" "$OD/usr/lib/libobjc.A.dylib" \
	"$OD/usr/lib/libicucore.A.dylib" "$OD/usr/lib/libSystem.B.dylib" 2>"$W/link.err" || fail "build: $(tail -1 "$W/link.err")"
RUN=$(mktemp -d /tmp/wd-probe-run.XXXXXX) || fail "mktemp rundir"; chmod 700 "$RUN"
XR=$RUN/xdg; mkdir -p "$XR" && chmod 700 "$XR"
XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=wayland-wd WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
	sway --unsupported-gpu > "$RUN/sway.log" 2>&1 &
SWAYPID=$!
i=0; while [ ! -S "$XR/wayland-1" ] && [ $i -lt 30 ]; do sleep 1; i=$((i+1)); done
WD=$(ls "$XR" | grep -E "^wayland-[0-9]+$" | head -1)
[ -n "$WD" ] || { kill $SWAYPID; rm -rf "$RUN"; fail "sway did not start"; }
LOG=$BD/window-draw-probe.log; PNG=${LOG%.log}.png; rm -f "$LOG" "$PNG"
. "$(dirname "$0")/probe-launch.sh"
# the guest writes straight to the log: a filter in between holds READY back until its buffer is full, and the
# snapshot is then taken after the guest has gone. The guest keeps its window until the snapshot is reported taken
probe_launch "$LOG" 40 "WINDOW-DRAW-PROBE READY" \
	sudo -n timeout -k 5 "$(probe_outer_limit "${WAIT:-60}")" env "DARLING_SRC_DIR=$SRC" "DARLING_OVERLAY=$OD" "DARLING_BUILD_DIR=$BD" "DARLING_TEST_BINARY=$T" \
	DARLING_KEEP_LOCAL=1 DARLING_STAGING_TREES=usr/lib:System/Library/Frameworks:System/Library/PrivateFrameworks:private/etc \
	XDG_RUNTIME_DIR="$XR" WAYLAND_DISPLAY="$WD" DARLING_GUEST_EXPOSE="$XR" ${WL_DEBUG:+WAYLAND_DEBUG=1} ${WINDOW_DRAW_ALERT:+WINDOW_DRAW_ALERT=1} DRAW_PROBE_TAKEN="/Volumes/SystemRoot$XR/snapshot-taken" \
	"$BD/launch-dynamic"
sleep "${SNAP:-12}"
SS=$(ls "$XR"/sway-ipc.* 2>/dev/null | head -1)
mapped=n; TREE=$(SWAYSOCK=$SS swaymsg -t get_tree 2>/dev/null)
[ -n "$SS" ] && [ -n "$TREE" ] || mapped=unknown
echo "$TREE" | grep -q "\"shell\"" && mapped=y
XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=$WD grim "$PNG" 2>/dev/null
# a snapshot taken after the guest has gone shows an empty desk, which says nothing about drawing
gone=; case "$(ps -o state= -p "$_pl_pid" 2>/dev/null)" in ""|Z*) gone=" guest-gone-before-the-snapshot";; esac
: > "$XR/snapshot-taken"
color=none
if [ -s "$PNG" ]; then
	color=$(python3 - "$PNG" "$TREE" "$MODE" <<"PY" 2>/dev/null
import sys, json, zlib, struct
d = open(sys.argv[1], "rb").read()
pos = 8; idat = b""
while pos < len(d):
    n, t = struct.unpack(">I4s", d[pos:pos+8]); body = d[pos+8:pos+8+n]
    if t == b"IHDR": w, h, bd, ct = struct.unpack(">IIBB", body[:10])
    if t == b"IDAT": idat += body
    pos += 12 + n
bpp = {2: 3, 6: 4}[ct]; raw = zlib.decompress(idat); st = w * bpp + 1
cx, cy = w // 2, h // 2
try:
    def walk(n):
        if n.get("shell") and n.get("rect"):
            return n["rect"]
        for c in n.get("nodes", []) + n.get("floating_nodes", []):
            r = walk(c)
            if r: return r
    r = walk(json.loads(sys.argv[2]))
    if r:
        # plain: the 400x300 buffer sits at the top left of the view; sway may tile the view larger. alert: the panel is small
        # (478x92), take a point 20,20 inside it
        cx, cy = (r["x"] + 20, r["y"] + 20) if sys.argv[3] == "alert" else (r["x"] + 200, r["y"] + 150)
        ox, oy = r["x"] + r["width"] - 20, r["y"] + r["height"] - 20  # near the far corner of the view
except Exception: pass
try: ox, oy
except NameError: ox, oy = cx, cy
rows = {}; prev = bytes(w * bpp)
for y in range(h):
    f = raw[y*st]; line = bytearray(raw[y*st+1:(y+1)*st])
    for i in range(len(line)):
        a = line[i-bpp] if i >= bpp else 0; b = prev[i]; c = prev[i-bpp] if i >= bpp else 0
        if f == 1: line[i] = (line[i] + a) & 255
        elif f == 2: line[i] = (line[i] + b) & 255
        elif f == 3: line[i] = (line[i] + ((a + b) >> 1)) & 255
        elif f == 4:
            p = a + b - c; pa, pb, pc = abs(p-a), abs(p-b), abs(p-c)
            line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
    prev = bytes(line)
    if y == cy: rows["c"] = prev
    if y == oy: rows["o"] = prev
fmt = lambda r, x: "%d,%d,%d" % tuple(r[x*bpp:x*bpp+3])
print(fmt(rows["c"], cx) + ";" + fmt(rows["o"], ox) + ";%d" % (ox - cx > 200 or oy - cy > 150))
PY
	) || color=none
fi
probe_owned_kill
kill $SWAYPID 2>/dev/null; sleep 1; kill -9 $SWAYPID 2>/dev/null; rm -rf "$RUN"
probe_server_gate "$LOG" "$V fail mode=$MODE"
[ -n "$color" ] || color=none
far=${color#*;}; big=${far#*;}; far=${far%%;*}; color=${color%%;*}
# a tiled view larger than the 400x308 buffer must be filled too: the pixel near its far corner has the same colour
resized=na; if [ "$MODE" = plain ] && [ "$big" = 1 ]; then resized=n; [ "$far" = "$EXP" ] && resized=y; fi
# The guest orders the window out and in again and stops drawing before that, so the snapshot also shows whether the
# window came back by itself. Its CHECKS line (miniaturized window, window closed under the pointer) has to read ok;
# in alert mode the panel blocks before those checks.
checks=ok
if [ "$MODE" = plain ]; then
	checks=$(grep -a "^WINDOW-DRAW-PROBE CHECKS " "$LOG" | tail -1 | sed 's/^WINDOW-DRAW-PROBE CHECKS //')
	[ -n "$checks" ] || checks=none
fi
if [ "$mapped" = y ] && [ "$color" = "$EXP" ] && [ "$resized" != n ] && [ "$checks" = ok ]; then echo "$V pass mode=$MODE mapped=$mapped color=$color expected=$EXP far=$far resized=$resized"; exit 0; fi
why=""; [ "$mapped" = y ] || why="window-not-in-sway-tree"; [ "$color" = "$EXP" ] || why="$why wrong-or-no-pixel"; [ "$resized" != n ] || why="$why buffer-not-resized(far=$far)"; [ "$checks" = ok ] || why="$why checks=$checks"
fail "${why# }$gone log=$LOG png=$PNG" "$mapped" "$color"
