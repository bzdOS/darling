#!/bin/sh
# build-wayland-backend.sh - build AppKit's Wayland backend (the NSDisplay bundle the guest loads) from the
# sources in the tree and install it into the overlay.
#
# Sources: src/external/cocotron/AppKit/Wayland.backend with the series of build-freebsd/patches applied.
# The protocol client code (xdg-shell, cursor-shape) is generated from wayland-protocols; libwayland-client and libxkbcommon are
# reached through the host library wrappers of build-native-wrappers.sh.
#
# Env:
#   DARLING_BUILD_DIR  scratch build dir (required); the work goes to its wayland-backend/
#   DARLING_OVERLAY    darling overlay dir (required)
#   DARLING_SRC_DIR    root of this repository (default: directory of this script/..)
#
# The linked image stays in $DARLING_BUILD_DIR/wayland-backend/Wayland: probes compare the installed one with it.
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
BUILD="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR (darling.toml [env])}/wayland-backend"
OVERLAY="${DARLING_OVERLAY:?set DARLING_OVERLAY to your overlay dir}"

COCOTRON="${SRC}/src/external/cocotron"
AK="${COCOTRON}/AppKit"
BACKEND="${AK}/Wayland.backend"
SDK_FLAT="${BUILD}/sdk-flat"
SDK_TARBALL="${SRC}/tests/vendor/macosx-sdk-flat.tar.gz"
FW="${OVERLAY}/System/Library/Frameworks"
APPKIT_DIR="/System/Library/Frameworks/AppKit.framework/Versions/C"
BUNDLE="${APPKIT_DIR}/Resources/Backends/Wayland.backend/Contents"

fail() { echo "WAYLAND-BACKEND FAIL: $*" >&2; exit 1; }

# START_PREFLIGHT
# Contract: every missing input is named at once, before anything is written.
LINK_INPUTS="${OVERLAY}${APPKIT_DIR}/AppKit
	${FW}/CoreGraphics.framework/Versions/A/CoreGraphics
	${OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D
	${FW}/CoreFoundation.framework/Versions/A/CoreFoundation
	${FW}/Foundation.framework/Versions/C/Foundation
	${OVERLAY}/usr/lib/libobjc.A.dylib
	${OVERLAY}/usr/lib/libSystem.B.dylib
	${OVERLAY}/usr/lib/native/libwayland-client.dylib
	${OVERLAY}/usr/lib/native/libxkbcommon.dylib"

missing=""
for t in clang ld64.lld wayland-scanner pkg-config; do
	command -v "${t}" >/dev/null 2>&1 || missing="${missing} ${t}"
done
for p in wayland-client wayland-protocols xkbcommon; do
	pkg-config --exists "${p}" 2>/dev/null || missing="${missing} pkg:${p}"
done
# cursor-shape names the tablet tool interface, so the tablet protocol comes with it
PROTOCOLS="stable/xdg-shell/xdg-shell stable/tablet/tablet-v2 staging/cursor-shape/cursor-shape-v1 staging/xdg-activation/xdg-activation-v1 unstable/xdg-decoration/xdg-decoration-unstable-v1"
WP="$(pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null || true)"
PROTOCOL_XMLS=""
for p in ${PROTOCOLS}; do
	PROTOCOL_XMLS="${PROTOCOL_XMLS} ${WP}/${p}.xml"
done
for f in "${SDK_TARBALL}" "${BACKEND}/Info.plist" ${PROTOCOL_XMLS} ${LINK_INPUTS}; do
	[ -f "${f}" ] || missing="${missing} ${f}"
done
[ -z "${missing}" ] || fail "missing:${missing}"
# END_PREFLIGHT

rm -rf "${BUILD}"
mkdir -p "${SDK_FLAT}" "${BUILD}/inc/xkbcommon" "${BUILD}/gen" "${BUILD}/obj"
tar xzf "${SDK_TARBALL}" -C "${SDK_FLAT}"

# START_HOST_HEADERS
# Contract: only these host headers are copied. -I of the host include directory would bring the host's
# objc and libc headers into a guest compile.
WL_INC="$(pkg-config --variable=includedir wayland-client)"
XKB_INC="$(pkg-config --variable=includedir xkbcommon)"
cp "${WL_INC}"/wayland-client*.h "${WL_INC}/wayland-util.h" "${WL_INC}/wayland-version.h" "${BUILD}/inc/"
cp "${XKB_INC}"/xkbcommon/*.h "${BUILD}/inc/xkbcommon/"
for p in ${PROTOCOLS}; do
	n="$(basename "${p}")"
	wayland-scanner client-header "${WP}/${p}.xml" "${BUILD}/gen/${n}-client-protocol.h"
	wayland-scanner private-code "${WP}/${p}.xml" "${BUILD}/gen/${n}-protocol.c"
done
# END_HOST_HEADERS

. "${SRC}/build-freebsd/gui-compile.sh"

# START_COMPILE
# Contract: __weak references under manual reference counting need -fobjc-weak. The diagnostics that stay
# errors are those that crash at run time: a method nobody declares, a wrong pointer or integer type.
BACKEND_INCLUDES="-I${BUILD}/inc -I${BUILD}/gen -I${AK}/.. -I${AK}/include -I${AK}/include/AppKit
	-I${COCOTRON}/CoreText/include -I${COCOTRON}/CoreGraphics/include -I${COCOTRON}/Onyx2D/include
	-I${SRC}/src/freebsd-shims/missing-headers -I${SRC}/src/frameworks/OpenGL/include
	-I${SRC}/src/frameworks/CoreServices/include -I${SRC}/src/frameworks/ImageIO/include"
PREFIX_HEADERS="-include CoreGraphics/CGGeometry.h -include math.h -include stdlib.h
	-include CoreFoundation/CoreFoundation.h -include Foundation/Foundation.h"
OBJC_FLAGS="-fobjc-weak -O0 -Wno-everything -Werror=implicit-function-declaration -Werror=int-conversion
	-Werror=incompatible-pointer-types -Werror=objc-method-access -Werror=return-type"

OBJS=""
for p in ${PROTOCOLS}; do
	n="$(basename "${p}")"
	o="${BUILD}/obj/${n}-protocol.o"
	clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} -I"${BUILD}/inc" ${SDK_INCLUDES} -O0 -w \
		-c "${BUILD}/gen/${n}-protocol.c" -o "${o}" || fail "${n}-protocol.c does not compile"
	OBJS="${OBJS} ${o}"
done
for m in "${BACKEND}"/*.m; do
	o="${BUILD}/obj/$(basename "${m}" .m).o"
	clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${BACKEND_INCLUDES} ${SDK_INCLUDES} ${PREFIX_HEADERS} ${OBJC_FLAGS} \
		-c "${m}" -o "${o}" || fail "$(basename "${m}") does not compile"
	OBJS="${OBJS} ${o}"
done
# END_COMPILE

ld64.lld -arch x86_64 -platform_version macos 10.10 10.10 -syslibroot "${OVERLAY}" -Z \
	-compatibility_version 65535.255.255 -current_version 65535.255.255 -dylib \
	-install_name "${BUNDLE}/MacOS/Wayland" -o "${BUILD}/Wayland" ${OBJS} ${LINK_INPUTS} ||
	fail "link failed"

# START_INSTALL
# Contract: each file is replaced by rename, so a process that has the old image mapped keeps it whole.
mkdir -p "${OVERLAY}${BUNDLE}/MacOS"
cp "${BUILD}/Wayland" "${OVERLAY}${BUNDLE}/MacOS/Wayland.new"
mv -f "${OVERLAY}${BUNDLE}/MacOS/Wayland.new" "${OVERLAY}${BUNDLE}/MacOS/Wayland"
cp "${BACKEND}/Info.plist" "${OVERLAY}${BUNDLE}/Info.plist.new"
mv -f "${OVERLAY}${BUNDLE}/Info.plist.new" "${OVERLAY}${BUNDLE}/Info.plist"
# END_INSTALL
echo "WAYLAND-BACKEND ok: built from the tree sources and installed at ${OVERLAY}${BUNDLE}/MacOS/Wayland"
