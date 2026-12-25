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
# START_WINDOW_GATE
# window gate probes: animation-delegate-probe display-mode-probe frame-pacing-probe tracking-area-probe wayland-event-wake-probe key-repeat-probe window-occlusion-probe appkit-window-notes-probe window-resize-animation-probe composite-only-probe window-query-quiet-probe window-size-limits-probe field-editor-probe own-window-activation-probe window-coordinates-probe window-compositor-size-probe wayland-connection-lost-probe pasteboard-probe function-keys-probe window-decoration-probe window-drag-probe window-fullscreen-probe key-bindings-probe sheet-end-probe character-step-probe toolbar-view-probe window-closed-early-probe wayland-drag-probe
if [ "${1:-}" = "--gate" ]; then
	GV=WINDOW-GATE-VERDICT
	GUEST_PROBE="${WINDOW_GATE_GUEST_PROBE:-$SRC/build-freebsd/guest-probe.sh}"
	gate_read_list() { # file
		awk '/^[[:space:]]*(#|$)/{next}{print $1, ($2 ? $2 : 120)}' "$1"
	}
	window_gate_run() { # list-file probe-cmd...
		_list=$1; shift
		_ok=0; _fail=0; _bad=""
		while read -r _p _sec; do
			[ -n "$_p" ] || continue
			_out=$("$@" "$_p" "${_sec:-120}" 2>&1 </dev/null); _rc=$?
			_line=$(printf '%s\n' "$_out" | grep -a '^PROBE-OK\|^PROBE-FAIL\|^PROBE-RAN \|^PROBE-UNTESTED' | tail -1)
			case "$_line" in
			PROBE-OK*) _verdict=pass ;;
			PROBE-FAIL*|PROBE-RAN*|PROBE-UNTESTED*) _verdict=fail ;;
			*) _verdict=no-verdict ;;
			esac
			# rc!=0 is red even if a verdict line says OK
			if [ "$_rc" -ne 0 ] && [ "$_verdict" = pass ]; then _verdict=fail; fi
			case "$_verdict" in
			pass) _ok=$((_ok+1)); echo "$GV item $_p pass" ;;
			fail) _fail=$((_fail+1)); _bad="$_bad ${_p}:fail"; echo "$GV item $_p FAIL" ;;
			*) _fail=$((_fail+1)); _bad="$_bad ${_p}:no-verdict"; echo "$GV item $_p FAIL no-verdict" ;;
			esac
		done < "$_list"
		if [ "$_fail" -eq 0 ]; then echo "$GV pass ok=$_ok fail=0"; return 0; fi
		echo "$GV FAIL ok=$_ok fail=$_fail bad=$_bad"; return 1
	}
	# selftest: pure function/flow check, no sway, no slot dirs, before locks
	if [ "${WINDOW_GATE_SELFTEST:-}" = 1 ]; then
		_t=$(mktemp -d "${TMPDIR:-/tmp}/wg-selftest.XXXXXX") || { echo "$GV FAIL selftest-mktemp"; exit 1; }
		cat > "$_t/list.txt" <<'L'
good-probe 10
bad-probe 10
empty-probe 10
rc-probe 10
L
		cat > "$_t/fake-probe.sh" <<'F'
#!/bin/sh
case "$1" in
  good-probe) echo "PROBE-OK good-probe: ok"; exit 0 ;;
  bad-probe) echo "PROBE-FAIL bad-probe: boom"; exit 1 ;;
  empty-probe) echo "something else"; exit 0 ;;
  rc-probe) echo "PROBE-OK rc-probe: says ok"; exit 7 ;;
  *) echo "PROBE-FAIL $1: unknown"; exit 1 ;;
esac
F
		chmod +x "$_t/fake-probe.sh"
		_o=$(window_gate_run "$_t/list.txt" sh "$_t/fake-probe.sh" 2>&1); _rc=$?
		rm -rf "$_t"
		echo "$_o" | grep -q "^$GV item good-probe pass$" && \
		echo "$_o" | grep -q "^$GV item bad-probe FAIL$" && \
		echo "$_o" | grep -q "^$GV item empty-probe FAIL no-verdict$" && \
		echo "$_o" | grep -q "^$GV item rc-probe FAIL$" && \
		echo "$_o" | grep -q "^$GV FAIL ok=1 fail=3 " && [ "$_rc" -ne 0 ] || {
			echo "$GV SELFTEST FAIL"
			echo "$_o"
			exit 1
		}
		echo "$GV SELFTEST pass no-verdict=red rc-nonzero=red"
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
		rm -f "$_list"; DARLING_LOCK_HELD=1 exec lockf -t 0 "$BD/.darling-run.lock" sh "$0" --gate "$GATE_LIST"
	fi
	RUN=$(mktemp -d /tmp/wg-probe-run.XXXXXX) || { rm -f "$_list"; echo "$GV FAIL mktemp rundir"; exit 1; }
	XR=$RUN/xdg; mkdir -p "$XR" && chmod 700 "$XR"
	SWAYPID=
	cleanup_gate() {
		[ -n "$SWAYPID" ] && kill "$SWAYPID" 2>/dev/null
		[ -n "$SWAYPID" ] && sleep 1 && kill -9 "$SWAYPID" 2>/dev/null
		rm -rf "$RUN"; rm -f "$_list"
	}
	trap cleanup_gate EXIT INT TERM HUP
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

	XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=wayland-wg WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
		sway -c "$GATE_SWAY_CONF" --unsupported-gpu > "$RUN/sway.log" 2>&1 &
	SWAYPID=$!
	i=0; while [ ! -S "$XR/wayland-1" ] && [ $i -lt 30 ]; do sleep 1; i=$((i+1)); done
	WD=$(ls "$XR" | grep -E "^wayland-[0-9]+$" | head -1)
	[ -n "$WD" ] || { echo "$GV FAIL sway did not start"; exit 1; }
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
	sudo -n timeout -k 5 "${WAIT:-60}" env "DARLING_SRC_DIR=$SRC" "DARLING_OVERLAY=$OD" "DARLING_BUILD_DIR=$BD" "DARLING_TEST_BINARY=$T" \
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
