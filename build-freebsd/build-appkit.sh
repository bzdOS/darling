#!/bin/sh
# build-appkit.sh - rebuild ONLY AppKit.dylib (step [4/4] of build-gui.sh) against the CURRENT overlay dylibs.
#
# build-gui.sh is the only other script that builds AppKit, but it wipes its whole build dir and rebuilds Onyx2D,
# CoreGraphics, the stub frameworks and ImageIO first. This script does none of that: it compiles the AppKit sources
# with the same flags, links against the dylibs that are in $DARLING_OVERLAY right now (no staged copy of the overlay),
# and installs AppKit.framework/Versions/C/AppKit and the resources beside it (framework-resources.py). The compile step is
# gui-compile.sh for both; AK_FLAGS and the link line are copies, build-appkit-sync-test.sh fails if they drift apart.
#
# Sources: src/external/cocotron as submodule-sync.py leaves it (recorded commit + patches/series).
#
# It only deletes inside "$DARLING_BUILD_DIR/appkit-only".
#
# Usage: DARLING_SRC_DIR=... DARLING_BUILD_DIR=... DARLING_OVERLAY=... sh build-freebsd/build-appkit.sh
# Environment:
#   DARLING_BUILD_DIR - build dir root  (default: /opt/darling/build); scratch is <it>/appkit-only
#   DARLING_SRC_DIR   - repository root (default: directory of this script/..)
#   DARLING_OVERLAY   - overlay dir     (required)
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
BUILD_ROOT="${DARLING_BUILD_DIR:-/opt/darling/build}"
BUILD="${BUILD_ROOT}/appkit-only"
OVERLAY="${DARLING_OVERLAY:?set DARLING_OVERLAY to your overlay dir}"

SDK_FLAT="${BUILD}/sdk-flat"
COCOTRON="${SRC}/src/external/cocotron"
AK_DEST="${OVERLAY}/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit"

# --- 0. Preflight: nothing is touched before this passes. ---
for tool in clang ld64.lld python3 pkg-config git md5; do
	if ! command -v "${tool}" >/dev/null 2>&1; then
		echo "FATAL: required tool '${tool}' not found in PATH." >&2
		exit 1
	fi
done
if [ ! -f "${SRC}/tests/vendor/macosx-sdk-flat.tar.gz" ]; then
	echo "FATAL: ${SRC}/tests/vendor/macosx-sdk-flat.tar.gz missing." >&2
	exit 1
fi
if [ ! -f "${AK_DEST}" ]; then
	echo "FATAL: no current AppKit at ${AK_DEST} (nothing to replace; refusing to create a new framework)." >&2
	exit 1
fi
missing=""
for lib in \
	System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation \
	System/Library/Frameworks/Foundation.framework/Versions/C/Foundation \
	System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics \
	System/Library/Frameworks/CoreData.framework/Versions/A/CoreData \
	System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore \
	System/Library/Frameworks/CoreText.framework/Versions/A/CoreText \
	System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO \
	System/Library/Frameworks/LaunchServices.framework/Versions/A/LaunchServices \
	System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D \
	usr/lib/libobjc.A.dylib usr/lib/libSystem.B.dylib \
	usr/lib/system/libdispatch.dylib usr/lib/system/libunwind.dylib \
	usr/lib/native/libGL.dylib usr/lib/native/libFreeType.dylib usr/lib/native/libfontconfig.dylib; do
	[ -f "${OVERLAY}/${lib}" ] || missing="${missing} ${lib}"
done
if [ -n "${missing}" ]; then
	echo "FATAL: missing in ${OVERLAY}:${missing}" >&2
	exit 1
fi

# --- 1. The cocotron sources: recorded commit + patches/series. ---
python3 "${SCRIPT_DIR}/build-freebsd/submodule-sync.py" cocotron || exit 1

# --- 2. Clean ONLY our own scratch dir. ---
case "${BUILD}" in
"${BUILD_ROOT}/appkit-only") ;;
*) echo "FATAL: refusing to clean '${BUILD}': not ${BUILD_ROOT}/appkit-only" >&2; exit 1 ;;
esac
case "${BUILD_ROOT}" in
""|/) echo "FATAL: unsafe DARLING_BUILD_DIR '${BUILD_ROOT}'" >&2; exit 1 ;;
esac
rm -rf "${BUILD}"
mkdir -p "${SDK_FLAT}"
tar xzf "${SRC}/tests/vendor/macosx-sdk-flat.tar.gz" -C "${SDK_FLAT}"

. "${SCRIPT_DIR}/build-freebsd/gui-compile.sh"
# Differs from build-gui.sh on purpose: the sysroot is the current overlay, not a staged copy.
LD_FLAGS="-arch x86_64 -platform_version macos 10.10 10.10 -syslibroot ${OVERLAY} -Z"

echo "=== AppKit (only) ==="
AK="${COCOTRON}/AppKit"
AK_FLAGS="-I${AK} -I${AK}/.. -I${AK}/include -I${AK}/include/AppKit"
AK_FLAGS="${AK_FLAGS} -I${AK}/nib.subproj -I${AK}/NSColorPicker.subproj -I${AK}/NSMenu.subproj"
AK_FLAGS="${AK_FLAGS} -I${AK}/NSTextView.subproj -I${AK}/NSEvent.subproj -I${AK}/NSColor.subproj"
AK_FLAGS="${AK_FLAGS} -I${AK}/RTF.subproj -I${AK}/NSToolbar.subproj -I${AK}/NSDrawer.subproj"
AK_FLAGS="${AK_FLAGS} -I${AK}/X11.backend -I${COCOTRON}/CoreText -I${COCOTRON}/CoreText/include -I${COCOTRON}/CoreGraphics/include"
AK_FLAGS="${AK_FLAGS} -I${COCOTRON}/Onyx2D/include"
AK_FLAGS="${AK_FLAGS} -I${COCOTRON}/QuartzCore/include"
AK_FLAGS="${AK_FLAGS} -I${SRC}/src/freebsd-shims/missing-headers"
AK_FLAGS="${AK_FLAGS} -I${SRC}/src/frameworks/OpenGL/include"
AK_FLAGS="${AK_FLAGS} -I${COCOTRON}/CoreData/include"
AK_FLAGS="${AK_FLAGS} -I${SRC}/src/frameworks/CoreServices/include"
AK_FLAGS="${AK_FLAGS} -I${SRC}/src/frameworks/ImageIO/include"
AK_FLAGS="${AK_FLAGS} -I${AK}/private-include"
AK_FLAGS="${AK_FLAGS} -include CoreGraphics/CGGeometry.h"
AK_FLAGS="${AK_FLAGS} -include math.h -include stdlib.h -include CoreFoundation/CoreFoundation.h -include Foundation/Foundation.h"
AK_FLAGS="${AK_FLAGS} $(pkg-config --cflags freetype2 fontconfig 2>/dev/null)"
ak_objs=$(compile_component AppKit "${AK}" AppKit_sources "${AK_FLAGS}")
AK_NEW="${BUILD}/AppKit.new"
# START_FW_VERSION_FLAGS
FW_VERSION_FLAGS="-compatibility_version 65535.255.255 -current_version 65535.255.255"
# END_FW_VERSION_FLAGS
# shellcheck disable=SC2086
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/AppKit.framework/Versions/C/AppKit \
	-o "${AK_NEW}" \
	${ak_objs} \
	"${OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"${OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"${OVERLAY}/System/Library/Frameworks/CoreData.framework/Versions/A/CoreData" \
	"${OVERLAY}/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore" \
	"${OVERLAY}/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText" \
	"${OVERLAY}/System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO" \
	"${OVERLAY}/System/Library/Frameworks/CoreImage.framework/Versions/A/CoreImage" \
	"${OVERLAY}/System/Library/Frameworks/LaunchServices.framework/Versions/A/LaunchServices" \
	"${OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D" \
	"${OVERLAY}/usr/lib/libobjc.A.dylib" "${OVERLAY}/usr/lib/libSystem.B.dylib" \
	"${OVERLAY}/usr/lib/system/libdispatch.dylib" \
	"${OVERLAY}/usr/lib/system/libunwind.dylib" \
	"${OVERLAY}/usr/lib/native/libGL.dylib" \
	"${OVERLAY}/usr/lib/native/libFreeType.dylib" \
	"${OVERLAY}/usr/lib/native/libfontconfig.dylib"

# --- Stage exactly one file. Copy next to the target, then rename over it (a new inode: a process that has the old
# --- AppKit mapped keeps its bytes). The temp name is gone after the mv. ---
BUILT_MD5=$(md5 -q "${AK_NEW}")
echo "BUILT AppKit md5=${BUILT_MD5}"
cp "${AK_NEW}" "${AK_DEST}.new-$$"
mv -f "${AK_DEST}.new-$$" "${AK_DEST}"
STAGED_MD5=$(md5 -q "${AK_DEST}")
echo "STAGED ${AK_DEST} md5=${STAGED_MD5}"
if [ "${BUILT_MD5}" != "${STAGED_MD5}" ]; then
	echo "FATAL: staged AppKit md5 differs from the built one." >&2
	exit 1
fi
# the key bindings, images and nibs AppKit's CMakeLists.txt lists
python3 "${SRC}/build-freebsd/framework-resources.py" --install --src "${SRC}" --overlay "${OVERLAY}" AppKit
echo "BUILD-APPKIT done md5=${STAGED_MD5}"
