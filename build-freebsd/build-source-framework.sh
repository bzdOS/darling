#!/bin/sh
# build-source-framework.sh - rebuild one in-tree macOS framework from its sources
# (src/frameworks/<Name>) and stage the dylib into DARLING_OVERLAY. The source list is
# read from the framework's CMakeLists.txt. Compile/link flags are the tree's own from
# build-freebsd/gui-compile.sh (START_GUI_COMPILE_FLAGS), the same flags the GUI stack
# builds with. The new image must export every name the installed image did; a lost
# export fails the build. Modeled on build-opendirectory-stub.sh.
#
# Usage: DARLING_SRC_DIR=... DARLING_OVERLAY=... DARLING_BUILD_DIR=... sh build-freebsd/build-source-framework.sh <Name>
set -e
# the tools the stage list records as tool:<name> are the ones of this PATH
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH

NAME="${1:?framework name, e.g. CoreWLAN}"
SRC="${DARLING_SRC_DIR:?}"; OV="${DARLING_OVERLAY:?}"; BD="${DARLING_BUILD_DIR:?}"

FW_REL="src/frameworks/$NAME"
FW_DIR="$SRC/$FW_REL"
CMAKE="$FW_DIR/CMakeLists.txt"
SDK="$BD/bundle-principal-class-test/sdk-flat"
STAGED="$BD/real-macho/staged-overlay"
WORK="$BD/source-framework/$NAME"
OBJDIR="$WORK/objs"
INSTALL_DIR="$OV/System/Library/Frameworks/$NAME.framework/Versions/A"
INSTALL_IMAGE="$INSTALL_DIR/$NAME"
STAGED_IMAGE="$STAGED/System/Library/Frameworks/$NAME.framework/Versions/A/$NAME"

[ -d "$FW_DIR" ] || { echo "no framework sources: $FW_DIR" >&2; exit 1; }
[ -f "$CMAKE" ] || { echo "no CMakeLists.txt: $CMAKE" >&2; exit 1; }
[ -d "$SDK" ] || { echo "no SDK flat dir: $SDK" >&2; exit 1; }
mkdir -p "$OBJDIR" "$INSTALL_DIR"

# Tree compile flags: CLANG_BASE, SDK_SYSTEM_INCLUDES, SDK_INCLUDES. gui-compile.sh is
# sourced, not run; the caller sets SRC, COCOTRON, SDK_FLAT, BUILD first.
COCOTRON="$SRC/src/external/cocotron"
SDK_FLAT="$SDK"
BUILD="$BD"
. "$SRC/build-freebsd/gui-compile.sh"

# Sources are the src/*.m / *.c tokens the framework's CMakeLists.txt lists.
SOURCES=$(grep -oE 'src/[A-Za-z0-9_./+-]+\.(m|c|mm|cc|cpp)' "$CMAKE" | sort -u)
[ -n "$SOURCES" ] || { echo "no .m/.c sources found in $CMAKE" >&2; exit 1; }

OBJS=""
LIST="$WORK/sources.txt"
: > "$LIST"
for rel in $SOURCES; do
	[ -f "$FW_DIR/$rel" ] || { echo "listed source missing: $rel" >&2; exit 1; }
	echo "$rel" >> "$LIST"
	# the object name compile_list gives: the path with _ for /
	obj=$rel
	while case $obj in */*) : ;; *) false ;; esac; do obj=${obj%%/*}_${obj#*/}; done
	OBJS="$OBJS $OBJDIR/$obj.o"
done
# every source at once; each one that does not compile is named, and nothing is linked then
compile_list "$FW_DIR" "$OBJDIR" "$LIST" "$CLANG_BASE $SDK_SYSTEM_INCLUDES -I$FW_DIR/include $SDK_INCLUDES -w -O0" ||
	exit 1

# -syslibroot/-Z: resolve libSystem.B.dylib re-exports inside the staged overlay, not the host.
# Provider versions 65535.255.255, as build-gui.sh sets them: a binary linked against this framework may require
# any compatibility version of it.
ld64.lld -dylib -arch x86_64 -platform_version macos 10.12 10.12 \
	-syslibroot "$STAGED" -Z \
	-compatibility_version 65535.255.255 -current_version 65535.255.255 \
	-install_name "/System/Library/Frameworks/$NAME.framework/Versions/A/$NAME" \
	-o "$WORK/$NAME" $OBJS \
	"$STAGED/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"$STAGED/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"$STAGED/usr/lib/libobjc.A.dylib" \
	"$STAGED/usr/lib/libSystem.B.dylib"

# Export floor: every name the old image exported must still be exported.
OLD_IMAGE=""
if [ -n "${DARLING_OLD_IMAGE:-}" ] && [ -f "$DARLING_OLD_IMAGE" ]; then
	OLD_IMAGE="$DARLING_OLD_IMAGE"
elif [ -f "$INSTALL_IMAGE" ]; then
	OLD_IMAGE="$INSTALL_IMAGE"
elif [ -f "$STAGED_IMAGE" ]; then
	OLD_IMAGE="$STAGED_IMAGE"
fi
if [ -n "$OLD_IMAGE" ]; then
	if ! llvm-nm -gU "$OLD_IMAGE" > "$WORK/old.nm" 2>"$WORK/old.nm.err"; then
		echo "build-source-framework: llvm-nm failed on $OLD_IMAGE" >&2
		cat "$WORK/old.nm.err" >&2
		exit 1
	fi
	awk '{print $NF}' "$WORK/old.nm" | sort -u > "$WORK/old.exports"
	if [ ! -s "$WORK/old.exports" ]; then
		echo "build-source-framework: empty export list from $OLD_IMAGE" >&2
		exit 1
	fi
	if ! llvm-nm -gU "$WORK/$NAME" > "$WORK/new.nm" 2>"$WORK/new.nm.err"; then
		echo "build-source-framework: llvm-nm failed on $WORK/$NAME" >&2
		cat "$WORK/new.nm.err" >&2
		exit 1
	fi
	awk '{print $NF}' "$WORK/new.nm" | sort -u > "$WORK/new.exports"
	if [ ! -s "$WORK/new.exports" ]; then
		echo "build-source-framework: empty export list from $WORK/$NAME" >&2
		exit 1
	fi
	lost=$(comm -23 "$WORK/old.exports" "$WORK/new.exports")
	if [ -n "$lost" ]; then
		echo "lost exported names vs $OLD_IMAGE:" >&2
		echo "$lost" >&2
		exit 1
	fi
	echo "exports: $(wc -l < "$WORK/new.exports") names, none lost vs $OLD_IMAGE ($(wc -l < "$WORK/old.exports") old)"
else
	echo "no previous image to compare exports; new image exports $(llvm-nm -gU "$WORK/$NAME" | wc -l) names"
fi

cp "$WORK/$NAME" "$INSTALL_IMAGE"
echo "staged $INSTALL_IMAGE"
