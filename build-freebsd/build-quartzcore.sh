#!/bin/sh
# build-quartzcore.sh - build the real QuartzCore.framework (cocotron sources) with clang + ld64.lld, the same flags as
# build-gui.sh. This is the only QuartzCore build path; build-gui.sh calls it.
# The guest used to get a stand-in of four empty classes (no +layer, no -setContents:), so nothing that AppKit or an
# application put into a layer could ever reach a window.
# Usage: DARLING_OVERLAY=... DARLING_BUILD_DIR=... [DARLING_SRC_DIR=...] sh build-freebsd/build-quartzcore.sh [--install]
#   without --install: artifact only, $DARLING_BUILD_DIR/quartzcore/QuartzCore
#   --install: the artifact is copied into the overlay; the previous image is kept once in
#              $DARLING_BACKUP_DIR (default: "backup" next to the overlay directory) as QuartzCore.stub
# Needs in the overlay: CoreFoundation, Foundation, CoreGraphics, Onyx2D, IOSurface, libGL, libobjc, libSystem.
# IOSurface must be the real one (build-gui.sh builds it before calling this script): the stand-in has no
# IOSurfaceGetTypeID and the link fails.
set -e
SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
DARLING_BUILD_DIR="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR (darling.toml [env])}"
BUILD="${DARLING_BUILD_DIR}/quartzcore"
OVERLAY="${DARLING_OVERLAY:?set DARLING_OVERLAY to your overlay dir}"
BACKUP_DIR="${DARLING_BACKUP_DIR:-$(dirname "${OVERLAY}")/backup}"
SDK_FLAT="${BUILD}/sdk-flat"
COCOTRON="${SRC}/src/external/cocotron"
QC="${COCOTRON}/QuartzCore"
# classes the applications import; see START_QUARTZCORE_SOURCES for why these replace the cocotron ones
STUBS="${SRC}/build-freebsd/stub-frameworks/behaviors/QuartzCore"
FW=System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore
LINK_LIBS="System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics
System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D
System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface
usr/lib/native/libGL.dylib
usr/lib/libobjc.A.dylib
usr/lib/libSystem.B.dylib"

for tool in clang ld64.lld python3; do
	command -v "${tool}" >/dev/null 2>&1 || { echo "FATAL: ${tool} not found" >&2; exit 1; }
done
libs=""
for f in ${LINK_LIBS}; do
	[ -f "${OVERLAY}/${f}" ] || { echo "FATAL: ${OVERLAY}/${f} missing" >&2; exit 1; }
	libs="${libs} ${OVERLAY}/${f}"
done

# the cocotron tree must be the recorded commit plus patches/series before anything is compiled
DARLING_SRC_DIR="${SRC}" python3 "${SRC}/build-freebsd/submodule-sync.py" cocotron

rm -rf "${BUILD}"
mkdir -p "${SDK_FLAT}" "${BUILD}/obj"
tar xzf "${SRC}/tests/vendor/macosx-sdk-flat.tar.gz" -C "${SDK_FLAT}"
. "${SRC}/build-freebsd/gui-compile.sh"

QC_FLAGS="-I${QC} -I${QC}/include -I${QC}/private-include -I${COCOTRON}/CoreGraphics/include -I${COCOTRON}/CoreText/include"
QC_FLAGS="${QC_FLAGS} -I${COCOTRON}/Onyx2D/include -I${COCOTRON}/AppKit/include"
QC_FLAGS="${QC_FLAGS} -I${SRC}/src/freebsd-shims/missing-headers -I${SRC}/src/frameworks/OpenGL/include"
QC_FLAGS="${QC_FLAGS} -I${SRC}/src/frameworks/IOSurface/include"
# CALayerContext/CARenderer include <CoreVideo/CoreVideo.h>; no CoreVideo symbol is referenced at link time
QC_FLAGS="${QC_FLAGS} -I${SRC}/src/frameworks/CoreVideo/include"
QC_FLAGS="${QC_FLAGS} -I${SRC}/src/frameworks/CoreServices/include -I${SRC}/src/frameworks/ImageIO/include"
QC_FLAGS="${QC_FLAGS} -include math.h -include stdlib.h -include CoreFoundation/CoreFoundation.h -include Foundation/Foundation.h"

# START_QUARTZCORE_SOURCES
# The CMakeLists.txt list, less the two Metal files (no Metal in this tree), CAWindowOpenGLContext.m (CGLRetainContext
# does not exist; only the X11 and Win32 backends use the class) and CAContext, CALayerHost, CAShapeLayer and
# CATransformLayer: nothing here can present them, so the classes of ${STUBS} stand in (+alloc answers nil).
# QuartzCoreExtras has no copy of its own, it re-exports this image.
extract_sources QuartzCore_sources "${QC}/CMakeLists.txt" |
	grep -v -E '^(CAMetalLayer\.mm|CAMetalDrawable\.mm|CAWindowOpenGLContext\.m)$' |
	grep -v -E '^(CAContext|CALayerHost|CAShapeLayer|CATransformLayer)\.m$' > "${BUILD}/sources.txt"
[ -s "${BUILD}/sources.txt" ] || { echo "FATAL: no QuartzCore sources in ${QC}/CMakeLists.txt" >&2; exit 1; }
# END_QUARTZCORE_SOURCES

objs=""
while read -r s; do
	o="${BUILD}/obj/${s%.*}.o"
	# shellcheck disable=SC2086
	clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${QC_FLAGS} ${SDK_INCLUDES} -w -O0 -c "${QC}/${s}" -o "${o}" ||
		{ echo "FATAL: QuartzCore/${s} does not compile" >&2; exit 1; }
	objs="${objs} ${o}"
done < "${BUILD}/sources.txt"
for s in CAContext CAEDRMetadata CALayerHost CAShapeLayer CATransformLayer cametallayer; do
	o="${BUILD}/obj/stub-${s}.o"
	# shellcheck disable=SC2086
	clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${SDK_INCLUDES} -w -O0 -c "${STUBS}/${s}.m" -o "${o}" ||
		{ echo "FATAL: ${STUBS}/${s}.m does not compile" >&2; exit 1; }
	objs="${objs} ${o}"
done

# shellcheck disable=SC2086
ld64.lld -arch x86_64 -platform_version macos 10.10 10.10 -syslibroot "${OVERLAY}" -Z -dylib \
	-install_name "/${FW}" -compatibility_version 65535.255.255 -current_version 65535.255.255 \
	-o "${BUILD}/QuartzCore" ${objs} ${libs}
echo "Built: ${BUILD}/QuartzCore md5=$(md5 -q "${BUILD}/QuartzCore")"

if [ "${1:-}" = "--install" ]; then
	mkdir -p "${BACKUP_DIR}" "${OVERLAY}/$(dirname "${FW}")"
	if [ ! -e "${BACKUP_DIR}/QuartzCore.stub" ] && [ -f "${OVERLAY}/${FW}" ]; then
		cp -p "${OVERLAY}/${FW}" "${BACKUP_DIR}/QuartzCore.stub"
	fi
	cp "${BUILD}/QuartzCore" "${OVERLAY}/${FW}"
	# stage-gate.sh takes stub-data/<image> as the built copy of a gated image when the file exists; one left
	# over from the time QuartzCore was a re-emitted stub would keep the gate red
	if [ -d "${DARLING_BUILD_DIR}/stub-data" ]; then
		cp "${BUILD}/QuartzCore" "${DARLING_BUILD_DIR}/stub-data/QuartzCore"
	fi
	# START_QUARTZCORE_EXTRAS_DATA_PASS
	# Contract: the wrapper has no name that the framework has. The data pass re-emits it against the QuartzCore
	# just installed: a copy left behind is what a binary bound to the wrapper gets instead of the framework.
	# The work directory is the one the stage gate compares the installed image against.
	if [ -f "${OVERLAY}/usr/lib/QuartzCoreExtras.dylib" ]; then
		python3 "${SRC}/build-freebsd/rebuild-stub-data.py" --overlay "${OVERLAY}" \
			--work "${DARLING_BUILD_DIR}/stub-data" --install "${OVERLAY}/usr/lib/QuartzCoreExtras.dylib"
	fi
	# END_QUARTZCORE_EXTRAS_DATA_PASS
	echo "Installed: ${OVERLAY}/${FW}"
fi
