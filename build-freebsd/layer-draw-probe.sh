#!/bin/sh
# layer-draw-probe.sh - CALayer output as a browser's software path uses it, on the Wayland backend
# (tests/src/layer-draw-probe.c, no Chrome), run like window-draw-probe.sh (own headless sway in a private 0700
# XDG_RUNTIME_DIR, launch-dynamic under sudo, DARLING_GUEST_EXPOSE). The guest is linked against QuartzCoreExtras,
# as Chrome is:
# every CA name is bound two level to the wrapper (-no_implicit_dylibs; the linker would otherwise record QuartzCore),
# and the build fails when it is not. After SNAP seconds: grim snapshot of the headless output, then count the pixels of the colours the
# guest uses, place the red square inside the green area and the two halves of the picture of the flipped layer
# against each other and against the square; the guest's own checks come from its CHECKS line, the redisplay of a
# view marked during a display pass from its REMARK line.
# Needs DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR. Env: WAIT (default 60), SNAP (default 12).
# Output, one line: LAYER-DRAW-VERDICT pass|fail green=<n> red=<n> blue=<n> surface=<n> stale=<n> magenta=<n>
# cyan=<n> inner=<n> outer=<n> square=<lower-left|elsewhere|none> picture=<upright|misplaced|none>
# checks=<ok|failed=...|none> remark=<ok|lost|undrawn|none> ;
# rc 0 on pass. inner is the colour a layer gets while the layers are being composited, outer the one it had. green is the contents set after the first frame, blue the contents before it, surface the refilled
# pixels of the IOSurface backed layer and stale the ones it had before (it needs a working IOSurface).
V=LAYER-DRAW-VERDICT
fail() { echo "$V fail ${2:-green=0 red=0 blue=0 surface=0 stale=0 magenta=0 cyan=0 inner=0 outer=0 square=none picture=none checks=none remark=none} [$1]"; exit 1; }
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
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "$OD" -Z -no_implicit_dylibs -o "$SRC/tests/$T" "$W/probe.o" \
	"$OD/usr/lib/QuartzCoreExtras.dylib" "$OD/usr/lib/AppKitExtras.dylib" \
	"$OD/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" \
	"$OD/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"$OD/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"$OD/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" "$OD/usr/lib/libobjc.A.dylib" \
	"$OD/usr/lib/libicucore.A.dylib" "$OD/usr/lib/libSystem.B.dylib" 2>"$W/link.err" || fail "build: $(tail -1 "$W/link.err")"
llvm-nm -m --undefined-only "$SRC/tests/$T" | grep -q '_OBJC_CLASS_\$_CALayer (from QuartzCoreExtras)' ||
	fail "build: CA names are not bound to the wrapper"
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
# the guest writes straight to the log: a filter in between holds READY back until its buffer is full, and the
# snapshot is then taken after the guest has gone. The guest keeps its window until the snapshot is reported taken
probe_launch "$LOG" 40 "LAYER-DRAW-PROBE READY" \
	sudo -n timeout -k 5 "$(probe_outer_limit "${WAIT:-60}")" env "DARLING_SRC_DIR=$SRC" "DARLING_OVERLAY=$OD" "DARLING_BUILD_DIR=$BD" "DARLING_TEST_BINARY=$T" \
	DARLING_KEEP_LOCAL=1 DARLING_STAGING_TREES=usr/lib:System/Library/Frameworks:System/Library/PrivateFrameworks:private/etc \
	XDG_RUNTIME_DIR="$XR" WAYLAND_DISPLAY="$WD" DARLING_GUEST_EXPOSE="$XR" DRAW_PROBE_TAKEN="/Volumes/SystemRoot$XR/snapshot-taken" \
	"$BD/launch-dynamic"
sleep "${SNAP:-12}"
XDG_RUNTIME_DIR=$XR WAYLAND_DISPLAY=$WD grim "$PNG" 2>/dev/null
# a snapshot taken after the guest has gone shows an empty desk, which says nothing about drawing
gone=; case "$(ps -o state= -p "$_pl_pid" 2>/dev/null)" in ""|Z*) gone=" guest-gone-before-the-snapshot";; esac
: > "$XR/snapshot-taken"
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
           "surface": (0xff, 0x80, 0), "stale": (0xc0, 0xc0, 0x20), "magenta": (0xc0, 0x20, 0x80),
           "cyan": (0x20, 0xc0, 0xc0), "inner": (0x60, 0, 0xa0), "outer": (0x80, 0x40, 0)}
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
s, m, c = found["surface"], found["magenta"], found["cyan"]
picture = "none"
if r[0] and m[0] and c[0]:
    mx, my, cx, cy = m[1]/m[0], m[2]/m[0], c[1]/c[0], c[2]/c[0]
    # image rows go down: magenta over cyan by half the picture; the picture hangs 40 from the top of a 300 high
    # flipped container, which puts its upper half 150 above the centre of the square and 10 to the left of it
    upright = abs(cx - mx) <= 3 and 30 <= cy - my <= 50 and 7 <= r[1]/r[0] - mx <= 13 and 145 <= r[2]/r[0] - my <= 155
    picture = "upright" if upright else "misplaced"
ok = (g[0] > 40000 and 4000 < r[0] < 20000 and 4000 < s[0] < 20000 and found["blue"][0] < 500 and
      found["stale"][0] < 500 and 3500 < m[0] < 4500 and 3500 < c[0] < 4500 and square == "lower-left" and
      picture == "upright" and found["inner"][0] > 1000 and found["outer"][0] < 500)
print("%s green=%d red=%d blue=%d surface=%d stale=%d magenta=%d cyan=%d inner=%d outer=%d square=%s picture=%s" % (
      "pass" if ok else "fail", g[0], r[0], found["blue"][0], s[0], found["stale"][0], m[0], c[0],
      found["inner"][0], found["outer"][0], square, picture))
PY
	)
fi
probe_owned_kill
kill $SWAYPID 2>/dev/null; sleep 1; kill -9 $SWAYPID 2>/dev/null; rm -rf "$RUN"
probe_server_gate "$LOG" "$V fail"
[ -n "$result" ] || fail "no snapshot log=$LOG$gone"
checks=$(grep -a "^LAYER-DRAW-PROBE CHECKS " "$LOG" | tail -1 | sed 's/^LAYER-DRAW-PROBE CHECKS //')
[ "$checks" = ok ] || case $result in pass*) result="fail${result#pass}";; esac
remark=$(grep -a "^LAYER-DRAW-PROBE REMARK " "$LOG" | tail -1 | sed 's/^LAYER-DRAW-PROBE REMARK //')
[ "$remark" = ok ] || case $result in pass*) result="fail${result#pass}";; esac
result="$result checks=${checks:-none} remark=${remark:-none}"
case $result in
pass*) echo "$V $result"; exit 0;;
*) echo "$V $result [log=$LOG png=$PNG$gone]"; exit 1;;
esac
