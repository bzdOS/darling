#!/bin/sh
# imageio-run.sh - builds and runs tests/imageio-probe-macho in a live darling process with the deployed ImageIO and AppKit.
# Prints two lines:
#   IMAGEIO-DECODE pass|FAIL w= h= want=4x3 count= garbage=<null|obj> nsimage=<0|1>   (8-bit PNG decoded, size matches, garbage
#                                                       gives a NULL source, -[NSImage initWithData:] on the PNG answers an image)
#   IMGREP-NULL pass|FAIL rc=<n> canInit=<0|1>                          (+[NSBitmapImageRep canInitWithData:] on garbage: NO, no crash, rc=0)
# When imageio-png-gen.sh succeeds, the probe FIRST decodes the scenario Chrome icon PNG and a generated
# 1024x1024 8-bit RGBA PNG through the crash chain of the PNG SIGBUS (CGImageSourceCreateImageAtIndex and
# -[NSImage initWithData:]); their "SCEN-R name=... via=..." lines and a PROVENANCE git_head line land in the
# log named below, so a SIGBUS there is attributable by grep.
# START_PAK_LINES_DOC
# Two more lines for the icons of the application's resource pack:
#   IMAGEIO-PAK pass|FAIL images=<n>   size, alpha and every fully opaque or fully transparent pixel match the
#                                      reference, and -[NSImage initWithData:] answers an image; "skipped no-pak"
#                                      without the pack
#   IMAGEIO-PREMULT pass|FAIL semi=<n> bad=<n>   semi-transparent pixels are premultiplied; "skipped
#                                      incomplete" when not every icon was checked (IMAGEIO-PAK is FAIL then)
# A generator that failed is IMAGEIO-PAK FAIL, not "no pack".
# END_PAK_LINES_DOC
# Usage: sh build-freebsd/probes/imageio-run.sh [wait-secs]   Env: DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR
# Only the darlingserver processes this run started are stopped (by pid).
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"; WAIT="${1:-90}"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
SDK_FLAT="$BD/bundle-principal-class-test/sdk-flat"; T=imageio-probe-macho
W=$(mktemp -d "$BD/imageio-probe.XXXXXX") || { echo "FATAL: mktemp workdir failed for imageio-probe" >&2; exit 1; }
cleanup() { rm -rf "$W"; }
trap cleanup EXIT INT TERM HUP
. "$(dirname "$0")/../probe-launch.sh"
F1="IMAGEIO-DECODE FAIL"; F2="IMGREP-NULL FAIL"
[ -d "$SDK_FLAT/usr/include" ] || { echo "$F1 [no flattened SDK]"; echo "$F2 [no flattened SDK]"; exit 1; }
# the generator makes its own directory: run it also in a fresh build directory
PNGGOUT=$(sh "$SRC/build-freebsd/probes/imageio-png-gen.sh" 2>/dev/null) || PNGGOUT=""
clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
	-I"$SRC/tests/vendor/fakesdk" -I"$SDK_FLAT/usr/include" -I"$BD/imageio-png" -c "$SRC/build-freebsd/probes/imageio-probe.c" -o "$W/probe.o" &&
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "$OD" -Z -o "$SRC/tests/$T" "$W/probe.o" \
	"$OD/System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO" \
	"$OD/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" \
	"$OD/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"$OD/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"$OD/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" "$OD/usr/lib/libobjc.A.dylib" \
	"$OD/usr/lib/libicucore.A.dylib" "$OD/usr/lib/libSystem.B.dylib" 2>"$W/link.err" \
	|| { echo "$F1 [build: $(tail -1 "$W/link.err")]"; echo "$F2 [build]"; exit 1; }
LOG="$BD/imageio-probe.log"
{	echo "PROVENANCE git_head=$(cd "$SRC" 2>/dev/null && git rev-parse HEAD 2>/dev/null || echo unknown) onyx2d_overlay=$(md5 -q "$OD/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D" 2>/dev/null || echo unknown)"
	[ -n "$PNGGOUT" ] && echo "$PNGGOUT" | sed 's/^/PROVENANCE /'
} > "$LOG"
PRE=" $(pgrep -x darlingserver | tr '\n' ' ') "
( sudo timeout -k 5 "$WAIT" env "DARLING_SRC_DIR=$SRC" "DARLING_OVERLAY=$OD" "DARLING_BUILD_DIR=$BD" "DARLING_TEST_BINARY=$T" \
	$([ "${STAGE_GATE_KEEP_STAGED:-}" = 1 ] && echo DARLING_KEEP_LOCAL=1 || echo DARLING_SMOKE_REFRESH=1) DARLING_STAGING_TREES=usr/lib:System/Library/Frameworks:System/Library/PrivateFrameworks:private/etc "$BD/launch-dynamic" >> "$LOG" 2>&1 & )
i=0; while [ $i -lt "$WAIT" ]; do grep -qa "IMAGEIO-PROBE-DONE\|FATAL signal" "$LOG" 2>/dev/null && break; grep -qa "IMGREP-BEGIN" "$LOG" 2>/dev/null && [ $i -gt 20 ] && break; sleep 1; i=$((i+1)); done
sleep 2
for p in $(pgrep -x darlingserver); do case "$PRE" in *" $p "*) ;; *) sudo kill -9 "$p" 2>/dev/null;; esac; done
# START_PAK_VERDICT
if _cr=$(probe_server_crash "$LOG"); then echo "$F1 server crashed: $_cr log=$LOG"; echo "$F2 server crashed"; exit 1; fi
RP=0
want=$(sed -n 's/^PROVENANCE PNG-GEN pak_n=\([0-9]*\).*/\1/p' "$LOG" | head -1)
if [ -z "$PNGGOUT" ]; then RP=1; echo "IMAGEIO-PAK FAIL images=0 [png-gen failed]"
elif [ "${want:-0}" -gt 0 ]; then
	got=$(grep -ac "^PAK-R .* read=1 alpha_bad=0 opaque_bad=0 " "$LOG"); ns=$(grep -ac "^PAK-NS .* ok=1" "$LOG")
	if [ "$got" = "$want" ] && [ "$ns" = "$want" ]; then echo "IMAGEIO-PAK pass images=$want"
	else
		RP=1; line=$(grep -a "^PAK-R " "$LOG" | grep -v " read=1 alpha_bad=0 opaque_bad=0 " | head -1)
		echo "IMAGEIO-PAK FAIL images=$got/$want nsimage=$ns/$want [${line:-$(grep -a "^PAK-" "$LOG" | tail -1)}]"
	fi
	semi=$(sed -n 's/^PAK-R .* semi=\([0-9]*\) semi_bad=.*/\1/p' "$LOG" | awk '{s+=$1} END {print s+0}')
	bad=$(sed -n 's/^PAK-R .* semi_bad=\([0-9]*\).*/\1/p' "$LOG" | awk '{s+=$1} END {print s+0}')
	if [ "$(grep -ac "^PAK-R " "$LOG")" != "$want" ]; then echo "IMAGEIO-PREMULT skipped incomplete"
	# no semi-transparent pixel seen: nothing was checked, which is not a pass
	elif [ "$semi" = 0 ]; then echo "IMAGEIO-PREMULT skipped incomplete [semi=0]"
	elif [ "$bad" = 0 ]; then echo "IMAGEIO-PREMULT pass semi=$semi bad=$bad"
	else RP=1; echo "IMAGEIO-PREMULT FAIL semi=$semi bad=$bad"; fi
else echo "IMAGEIO-PAK skipped no-pak"; fi
# END_PAK_VERDICT
L=$(grep -a "^IMAGEIO-R " "$LOG" | tail -1)
N=$(grep -a "^IMAGEIO-NSIMAGE " "$LOG" | tail -1); N=${N#*ok=}
if [ -z "$L" ]; then echo "$F1 [no result] log=$LOG"; echo "$F2 [no result]"; exit 1; fi
w=${L#*w=}; w=${w%% *}; h=${L#*h=}; h=${h%% *}; c=${L#*count=}; c=${c%% *}; g=${L#*garbage=}
if [ "$w" = 4 ] && [ "$h" = 3 ] && [ "$c" -ge 1 ] && [ "$g" = null ] && [ "$N" = 1 ]; then R1=0; echo "IMAGEIO-DECODE pass w=$w h=$h want=4x3 count=$c garbage=$g nsimage=$N"
else R1=1; echo "$F1 w=$w h=$h want=4x3 count=$c garbage=$g nsimage=${N:-none}"; fi
K=$(grep -a "^IMGREP-R " "$LOG" | tail -1)
if [ -n "$K" ] && grep -qa "IMAGEIO-PROBE-DONE" "$LOG" && [ "${K#*canInit=}" = 0 ]; then echo "IMGREP-NULL pass rc=0 canInit=0"
else echo "$F2 rc=crash canInit=${K#*canInit=} [$(grep -a 'FATAL signal\|SIGILL\|SIGTRAP\|int3' "$LOG" | tail -1)]"; fi
[ "$RP" = 0 ] || R1=1
exit $R1
