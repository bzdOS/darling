#!/bin/sh
# restage-ma-r58.sh - reproduce the accepted r58 MediaAccessibility artifact from the tree.
# The stage-list MA command used to run build-stub-data.sh --install, which reinstalls the
# pre-r57 plain stub (f594356c, CGColor=0) and records it as a fresh baseline. This script
# rebuilds the data objects through the stub machinery and links them with the object built
# from the CURRENT tree source, then gates the proof BEFORE touching the overlay or baseline.
# Usage (same env as framework-rebuild-guard.sh / build-stub-data.sh):
#   DARLING_SRC_DIR=... DARLING_OVERLAY=... DARLING_BUILD_DIR=... sh build-freebsd/restage-ma-r58.sh
# START_RESTAGE_MA_R58
# Contract: one installable MediaAccessibility image is built from the current tree's build
# output plus the machinery-generated data-object tail; CGColorCreateGenericGray==2 and at
# least one data object must gate true before any overlay write or baseline record. A refusal
# exits nonzero leaving neither a broken binary nor a new baseline entry.
# END_RESTAGE_MA_R58
set -e

SRC="${DARLING_SRC_DIR:-${SRC:-$(cd "$(dirname "$0")/.." && pwd -P)}}"
OVERLAY="${DARLING_OVERLAY:-${OVERLAY:-}}"
BUILD="${DARLING_BUILD_DIR:-${BUILD:-}}"
FW="System/Library/Frameworks/MediaAccessibility.framework/Versions/A/MediaAccessibility"
MA="$SRC/src/frameworks/MediaAccessibility"
COCOTRON="$SRC/src/external/cocotron"
W="$BUILD/ma-stage"
SO="$W/staged-overlay"
SRC_OBJ="$W/MediaAccessibility.o"
DN="$W/data-names.txt"
PLAIN="$W/plain-stub"
DATA=_kMACaptionAppearanceSettingsChangedNotification
SRCREL="src/frameworks/MediaAccessibility/src/MediaAccessibility.c"
log() { printf '%s %s\n' "$(date -u '+%H:%M:%SZ')" "$*"; }

[ -n "$OVERLAY" ] && [ -n "$BUILD" ] || { log "FATAL OVERLAY/BUILD unset"; exit 1; }
log "=== RESTAGE-MA-R58 START $(date -u '+%Y-%m-%dT%H:%M:%SZ') ==="
log "SRC=$SRC OVERLAY=$OVERLAY BUILD=$BUILD"
log "git_head=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || echo unknown) branch=$(git -C "$SRC" branch --show-current 2>/dev/null || echo unknown)"
log "source md5=$(md5 -q "$SRC/$SRCREL")"

for t in clang ld64.lld llvm-nm md5 python3 pax; do
	command -v "$t" >/dev/null 2>&1 || { log "FATAL no tool $t"; exit 1; }
done
[ -f "$SRC_OBJ" ] || [ -f "$SRC/$SRCREL" ] || { log "FATAL no source $SRC/$SRCREL"; exit 1; }

# taken before the compile: an edit made during it leaves the image stale
INPUTS=$(DARLING_SRC_DIR="$SRC" sh "$SRC/build-freebsd/framework-rebuild-guard.sh" --inputs "$FW") ||
	{ log "FATAL $INPUTS"; exit 1; }

rm -rf "$W"
mkdir -p "$W/stub" "$SO/$(dirname "$FW")" "$SO/usr/lib/system"

# the generator's input, made here and not taken from the overlay (a clean one has no such framework):
# an image that exports the framework's data name as code
printf '.globl %s\n%s:\n\tretq\n' "$DATA" "$DATA" >"$W/plain.s"
clang -target x86_64-apple-macos10.10 -c "$W/plain.s" -o "$W/plain.o" &&
	ld64.lld -arch x86_64 -platform_version macos 10.10 10.10 -dylib -install_name "/$FW" -o "$PLAIN" "$W/plain.o" ||
	{ log "FATAL plain stub rc=$?"; exit 2; }

# (1) data-names from the installed overlay via the machinery classifier
python3 "$SRC/build-freebsd/check-data-as-code.py" --overlay "$OVERLAY" --emit-data "$DN" > "$W/check-data-names.txt" 2>&1 || true
[ -f "$DN" ] || { tail -20 "$W/check-data-names.txt"; log "FATAL no data list from check-data-as-code.py"; exit 2; }
log "data-names lines=$(grep -c . "$DN" || echo 0)"

# (2) rebuild the stub data through the machinery by data-names (no install: writes to $W/stub)
python3 "$SRC/build-freebsd/rebuild-stub-data.py" --overlay "$OVERLAY" --work "$W/stub" \
	--data-list "$DN" "$PLAIN" > "$W/rebuild-stub.log" 2>&1 || { log "FATAL rebuild-stub-data.py rc=$?"; tail -20 "$W/rebuild-stub.log"; exit 2; }
log "rebuild-stub-data: $(tail -1 "$W/rebuild-stub.log")"
ASM=$(find "$W/stub" -name '*.s' | head -1)
[ -n "$ASM" ] || { log "FATAL no generated asm"; exit 2; }
log "generated asm=$ASM"

# (3) stage syslibroot dylibs from the slot overlay (virtiofs-safe real files)
for f in usr/lib/libSystem.B.dylib usr/lib/libobjc.A.dylib usr/lib/libicucore.A.dylib \
         usr/lib/libc++.1.dylib usr/lib/libc++abi.dylib; do
	[ -f "$OVERLAY/$f" ] && cp "$OVERLAY/$f" "$SO/$f"
done
(cd "$OVERLAY/usr/lib/system" && find . -maxdepth 1 -type f | pax -rw "$SO/usr/lib/system")
for f in System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation \
         System/Library/Frameworks/Foundation.framework/Versions/C/Foundation \
         System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics; do
	mkdir -p "$SO/$(dirname "$f")"; cp "$OVERLAY/$f" "$SO/$f"
done

# (4) keep only the machinery-generated data-object tail; the generated function stubs would
# duplicate the real implementations carried by the source object
python3 - "$ASM" "$W/ma-data.s" <<'PY'
import sys
txt = open(sys.argv[1]).read()
marker = ".section __TEXT,__cstring"
tail = txt[txt.index(marker):]
open(sys.argv[2], "w").write("# data objects from rebuild-stub-data.py (by data-names)\n" + tail)
print("data-asm bytes", len(tail))
PY
clang -target x86_64-apple-macos10.12 -c "$W/ma-data.s" -o "$W/ma-data.o" || { log "FATAL asm rc=$?"; exit 3; }

# (5) source object from the CURRENT tree's build output: same compile step the MA build uses,
# saved into $BUILD so a clean tree is reproducible (no slot-local ma-r57 reference)
SDK_FLAT="$BUILD/gui/sdk-flat"
CLANG_BASE="-target x86_64-apple-macos10.10 -nostdinc -D__DARLING_ONLY_UNIX_CONFORMANCE=1"
CLANG_BASE="$CLANG_BASE -fblocks -fconstant-cfstrings -fobjc-runtime=macosx-10.10"
CLANG_BASE="$CLANG_BASE -DOBJC_OLD_DISPATCH_PROTOTYPES=1 -DDARLING"
INC="-I$MA/include -I$COCOTRON/CoreGraphics/include -I$SRC/src/freebsd-shims/missing-headers"
INC="$INC -I$SDK_FLAT/usr/include -I$SDK_FLAT/corefoundation-headers"
INC="$INC -I$COCOTRON/../foundation/include -I$COCOTRON/../foundation/include/Foundation"
INC="$INC -F$SDK_FLAT/Frameworks -I$SRC/tests/vendor/fakesdk"
# shellcheck disable=SC2086
clang $CLANG_BASE $INC -w -O0 -c "$SRC/$SRCREL" -o "$SRC_OBJ" || { log "FATAL source compile rc=$?"; exit 3; }
log "source object saved in build output: $SRC_OBJ"

LD_FLAGS="-arch x86_64 -platform_version macos 10.10 10.10 -syslibroot $SO -Z"
FWV="-compatibility_version 65535.255.255 -current_version 65535.255.255"
# shellcheck disable=SC2086
ld64.lld $LD_FLAGS -dylib -install_name "/$FW" $FWV -o "$SO/$FW" \
	"$SRC_OBJ" "$W/ma-data.o" \
	"$SO/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"$SO/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"$SO/usr/lib/libSystem.B.dylib" 2>/dev/null || { log "FATAL link rc=$?"; exit 4; }

BMD5=$(md5 -q "$SO/$FW")
CN=$(grep -ac CGColorCreateGenericGray "$SO/$FW" || true)
NM=$(llvm-nm -m "$SO/$FW" 2>/dev/null | grep -c '_kMACaptionAppearanceSettingsChangedNotification' || true)
log "BUILD md5=$BMD5 CGColorCreateGenericGray=$CN dataobj=$NM"

# (6) proof gate BEFORE touching the overlay and BEFORE recording the baseline
[ "$CN" -eq 2 ] && [ "$NM" -ge 1 ] || { log "REFUSE proof gate failed (CN=$CN NM=$NM): no install, no baseline"; exit 5; }

# (7) install: overlay + real-macho stage + stub-data, all the same md5
mkdir -p "$(dirname "$OVERLAY/$FW")" "$(dirname "$BUILD/real-macho/staged-overlay/$FW")" "$(dirname "$BUILD/stub-data/MediaAccessibility")"
cp "$SO/$FW" "$OVERLAY/$FW"
cp "$SO/$FW" "$BUILD/real-macho/staged-overlay/$FW"
cp "$SO/$FW" "$BUILD/stub-data/MediaAccessibility"
chmod 755 "$OVERLAY/$FW" "$BUILD/real-macho/staged-overlay/$FW" "$BUILD/stub-data/MediaAccessibility"

# (8) record the rebuilt baseline, under the sources of its row
MD5F="$BUILD/framework-build-md5.txt"
DARLING_SRC_DIR="$SRC" OVERLAY="$OVERLAY" BUILD="$BUILD" sh "$SRC/build-freebsd/framework-rebuild-guard.sh" \
	--record "$FW" "$INPUTS" || { log "FATAL baseline record"; exit 6; }

IMD5=$(md5 -q "$OVERLAY/$FW"); LMD5=$(md5 -q "$BUILD/real-macho/staged-overlay/$FW"); SMD5=$(md5 -q "$BUILD/stub-data/MediaAccessibility")
log "installed md5=$IMD5 build md5=$LMD5 stub-data md5=$SMD5 baseline md5=$(awk -v k="$FW" '$1==k{print $2}' "$MD5F")"
log "install CGColorCreateGenericGray=$(grep -ac CGColorCreateGenericGray "$OVERLAY/$FW" || true)"
log "install dataobj=$(llvm-nm -m "$OVERLAY/$FW" 2>/dev/null | grep -c '_kMACaptionAppearanceSettingsChangedNotification' || true)"
log "=== RESTAGE-MA-R58 DONE ==="
[ "$IMD5" = "$LMD5" ] && [ "$LMD5" = "$SMD5" ] && [ "$IMD5" = "$BMD5" ] && [ "$(grep -ac CGColorCreateGenericGray "$OVERLAY/$FW")" -eq 2 ]
