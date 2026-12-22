#!/bin/sh
# layer-draw-probe.sh - CALayer contents on the Wayland backend (tests/src/layer-draw-probe.c, no Chrome), run like
# window-draw-probe.sh (own headless sway in a private 0700 XDG_RUNTIME_DIR, launch-dynamic under sudo,
# DARLING_GUEST_EXPOSE). After SNAP seconds: grim snapshot of the headless output, then count the pixels of the
# colours the guest uses and place the red square inside the green area.
# Needs DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR. Env: WAIT (default 40), SNAP (default 12).
# Output, one line: LAYER-DRAW-VERDICT pass|fail green=<n> red=<n> blue=<n> surface=<n>
# square=<lower-left|elsewhere|none> ; rc 0 on pass. green is the contents set after the first frame, blue the
# contents before it, surface the pixels of the IOSurface backed layer (it needs a working IOSurface).
V=LAYER-DRAW-VERDICT
fail() { echo "$V fail ${2:-green=0 red=0 blue=0 surface=0 square=none} [$1]"; exit 1; }
SRC=$DARLING_SRC_DIR; BD=$DARLING_BUILD_DIR; OD=$DARLING_OVERLAY
[ -n "$SRC" ] && [ -n "$BD" ] && [ -n "$OD" ] || fail "env not set"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
if [ -z "$DARLING_LOCK_HELD" ]; then
	DARLING_LOCK_HELD=1 lockf -t 0 "$BD/.darling-run.lock" sh "$0" "$@"; rc=$?
	[ $rc -eq 75 ] && fail "lock busy"; exit $rc
fi
SDK_FLAT="$BD/bundle-principal-class-test/sdk-flat"; T=layer-draw-probe-macho
# (the window-draw name keeps a leftover work dir within what the build tree audit expects)
W=$(mktemp -d "$BD/window-draw-probe.layer.XXXXXX") || fail "mktemp workdir"
cleanup() { [ -n "${_pl_pid:-}" ] && probe_owned_kill; rm -rf "$W"; }
trap cleanup EXIT INT TERM HUP
[ -d "$SDK_FLAT/usr/include" ] || fail "no flattened SDK"
clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
	-I"$SRC/tests/vendor/fakesdk" -I"$SDK_FLAT/usr/include" -c "$SRC/tests/src/layer-draw-probe.c" -o "$W/probe.o" &&
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "$OD" -Z -o "$SRC/tests/$T" "$W/probe.o" \
	"$OD/usr/lib/AppKitExtras.dylib" \
	"$OD/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" \
	"$OD/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"$OD/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"$OD/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" "$OD/usr/lib/libobjc.A.dylib" \
	"$OD/usr/lib/libicucore.A.dylib" "$OD/usr/lib/libSystem.B.dylib" 2>"$W/link.err" || fail "build: $(tail -1 "$W/link.err")"
RUN=$(mktemp -d /tmp/ld-probe-run.XXXXXX) || fail "mktemp rundir"; chmod 700 "$RUN"
XR=$RUN/xdg; mkdir -p "$XR" && chmod 700 "$XR"
XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=wayland-ld WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 WLR_RENDERER=pixman \
	sway --unsupported-gpu > "$RUN/sway.log" 2>&1 &
SWAYPID=$!
i=0; while [ ! -S "$XR/wayland-1" ] && [ $i -lt 30 ]; do sleep 1; i=$((i+1)); done
WD=$(ls "$XR" | grep -E "^wayland-[0-9]+$" | head -1)
[ -n "$WD" ] || { kill $SWAYPID; rm -rf "$RUN"; fail "sway did not start"; }
LOG=$BD/layer-draw-probe.log; PNG=${LOG%.log}.png; rm -f "$LOG" "$PNG"
. "$(dirname "$0")/probe-launch.sh"
probe_sweep_run_dirs
: > "$LOG"
( sudo -n timeout -k 5 "${WAIT:-40}" env "DARLING_SRC_DIR=$SRC" "DARLING_OVERLAY=$OD" "DARLING_BUILD_DIR=$BD" "DARLING_TEST_BINARY=$T" \
	DARLING_KEEP_LOCAL=1 DARLING_STAGING_TREES=usr/lib:System/Library/Frameworks:System/Library/PrivateFrameworks:private/etc \
	XDG_RUNTIME_DIR="$XR" WAYLAND_DISPLAY="$WD" DARLING_GUEST_EXPOSE="$XR" \
	"$BD/launch-dynamic" 2>&1 | head -c 52428800 >> "$LOG" ) &
_pl_pid=$!
i=0; while [ $i -lt 40 ]; do grep -qa "LAYER-DRAW-PROBE READY" "$LOG" 2>/dev/null && break; sleep 1; i=$((i+1)); done
sleep "${SNAP:-12}"
XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=$WD grim "$PNG" 2>/dev/null
result=
if [ -s "$PNG" ]; then
	result=$(python3 - "$PNG" <<"PY" 2>/dev/null
import sys, zlib, struct
d = open(sys.argv[1], "rb").read()
pos = 8; idat = b""
while pos < len(d):
    n, t = struct.unpack(">I4s", d[pos:pos+8]); body = d[pos+8:pos+8+n]
    if t == b"IHDR": w, h, bd, ct = struct.unpack(">IIBB", body[:10])
    if t == b"IDAT": idat += body
    pos += 12 + n
bpp = {2: 3, 6: 4}[ct]; raw = zlib.decompress(idat); st = w * bpp + 1
colours = {"green": (0x20, 0xc0, 0x40), "red": (0xff, 0, 0), "blue": (0x20, 0x40, 0xc0),
           "surface": (0xc0, 0xc0, 0x20)}
found = {k: [0, 0, 0] for k in colours}  # pixels, sum of x, sum of y
prev = bytes(w * bpp)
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
    for x in range(w):
        px = prev[x*bpp:x*bpp+3]
        for k, v in colours.items():
            if abs(px[0]-v[0]) <= 2 and abs(px[1]-v[1]) <= 2 and abs(px[2]-v[2]) <= 2:
                s = found[k]; s[0] += 1; s[1] += x; s[2] += y
                break
g, r = found["green"], found["red"]
square = "none"
if g[0] and r[0]:
    # view coordinates go up, so the square at 50,50 sits left of and below the centre of the green area
    square = "lower-left" if r[1]/r[0] < g[1]/g[0] and r[2]/r[0] > g[2]/g[0] else "elsewhere"
s = found["surface"]
ok = g[0] > 40000 and 4000 < r[0] < 20000 and 4000 < s[0] < 20000 and found["blue"][0] < 500 and square == "lower-left"
print("%s green=%d red=%d blue=%d surface=%d square=%s" % ("pass" if ok else "fail", g[0], r[0], found["blue"][0], s[0], square))
PY
	)
fi
probe_owned_kill
kill $SWAYPID 2>/dev/null; sleep 1; kill -9 $SWAYPID 2>/dev/null; rm -rf "$RUN"
[ -n "$result" ] || fail "no snapshot log=$LOG"
case $result in
pass*) echo "$V $result"; exit 0;;
*) echo "$V $result [log=$LOG png=$PNG]"; exit 1;;
esac
