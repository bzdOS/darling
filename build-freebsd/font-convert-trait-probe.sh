#!/bin/sh
# font-convert-trait-probe.sh - the guest calls -convertFont:toHaveTrait: on the shared NSFontManager, and the AppKitExtras
# font shim must answer it (never nil) and print its one-shot '[appkit-font]' marker. This is the cheap dispatch check to run
# BEFORE a 120s Chrome run: marker present here, absent in the run => the selector is called before try_add registers it.
# tests/src/font-convert-trait-probe.c is built into tests/font-convert-trait-probe-macho (links the same images as
# font-resolve-probe.sh, darling-extras injected via DARLING_INSERT_EXTRA the way Chrome runs).
# Usage: sh build-freebsd/font-convert-trait-probe.sh [wait-secs]    Env: DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR
# One verdict line: FONT-CONVERT-VERDICT pass|fail mgr=<..> ret=<..> marker=<0|1>; exit 0 on pass.
# Only the darlingserver processes this run started are stopped (by pid).
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"; WAIT="${1:-90}"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
SDK_FLAT="$BD/bundle-principal-class-test/sdk-flat"; T=font-convert-trait-probe-macho
W=$(mktemp -d "$BD/font-convert-trait-probe.XXXXXX") || { echo "FONT-CONVERT-VERDICT fail [mktemp-workdir]"; exit 1; }
cleanup() { [ -n "${_pl_pid:-}" ] && probe_owned_kill; rm -rf "$W"; }
trap cleanup EXIT INT TERM HUP
F0="FONT-CONVERT-VERDICT fail"
[ -d "$SDK_FLAT/usr/include" ] || { echo "$F0 [no flattened SDK]"; exit 1; }
clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
	-I"$SRC/tests/vendor/fakesdk" -I"$SDK_FLAT/usr/include" -c "$SRC/tests/src/font-convert-trait-probe.c" -o "$W/probe.o" 2>"$W/compile.err" \
	|| { echo "$F0 [compile: $(tail -1 "$W/compile.err" 2>/dev/null)]"; exit 1; }
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "$OD" -Z -o "$SRC/tests/$T" "$W/probe.o" \
	"$OD/usr/lib/AppKitExtras.dylib" "$OD/usr/lib/CoreTextExtras.dylib" \
	"$OD/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" \
	"$OD/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText" \
	"$OD/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"$OD/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"$OD/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" "$OD/usr/lib/libobjc.A.dylib" \
	"$OD/usr/lib/libicucore.A.dylib" "$OD/usr/lib/libSystem.B.dylib" 2>"$W/link.err" \
	|| { echo "$F0 [build: $(tail -1 "$W/link.err")]"; exit 1; }
LOG="$BD/font-convert-trait-probe.log"
. "$(dirname "$0")/probe-launch.sh"
probe_launch "$LOG" "$WAIT" "FONTCVT-DONE" sudo timeout -k 5 "$(probe_outer_limit "$WAIT")" env "DARLING_SRC_DIR=$SRC" "DARLING_OVERLAY=$OD" "DARLING_BUILD_DIR=$BD" "DARLING_TEST_BINARY=$T" \
	DARLING_INSERT_EXTRA=/usr/lib/darling-extras.dylib \
	$([ "${STAGE_GATE_KEEP_STAGED:-}" = 1 ] && echo DARLING_KEEP_LOCAL=1 || echo DARLING_SMOKE_REFRESH=1) DARLING_STAGING_TREES=usr/lib:System/Library/Frameworks:System/Library/PrivateFrameworks:private/etc "$BD/launch-dynamic"
probe_owned_kill
probe_server_gate "$LOG" "FONT-CONVERT-VERDICT fail"
L=$(grep -a "^FONTCVT-R " "$LOG" | tail -1)
if [ -z "$L" ]; then echo "$F0 [no result] log=$LOG"; exit 1; fi
r=${L#FONTCVT-R }
marker=$(grep -ac "\[appkit-font\]" "$LOG")
case "$r" in
*"mgr=nonnil ret=nonnil"*)
	if [ "$marker" -ge 1 ]; then echo "FONT-CONVERT-VERDICT pass $r marker=$marker"; exit 0; fi
	echo "FONT-CONVERT-VERDICT fail $r marker=0 [selector answered but no marker: called before try_add]"; exit 1;;
esac
echo "FONT-CONVERT-VERDICT fail $r marker=$marker"; exit 1