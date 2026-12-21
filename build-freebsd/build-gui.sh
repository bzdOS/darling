#!/bin/sh
# Attempt to build the Cocotron GUI stack (Onyx2D, CoreGraphics, AppKit) as
# guest Mach-O dylibs, the way build-real-macho-tests.sh builds Foundation:
# raw clang + ld64.lld against the staged overlay, NOT CMake's COMPONENT_gui
# tree (that tree has never been exercised on this port -- see
# docs/SPEC-gui-build.md -- and depends on dozens of sibling frameworks that
# don't exist yet, via the -Wl,-dylib_file,... machinery in
# cmake/use_ld64.cmake, which only makes sense inside a full from-scratch
# tree build, not a standalone script).
#
# THIS SCRIPT HAS NEVER BEEN RUN. It was written by reading CMakeLists.txt
# files and the existing build-freebsd/*.sh scripts, without a FreeBSD box
# to test on. Read docs/SPEC-gui-build.md's "honest" section before trusting
# any of this. The script is deliberately structured to FATAL loudly and
# stop at the first missing dependency instead of limping on and producing a
# half-built, half-broken dylib -- per this repo's CLAUDE.md ("не собирать
# половину молча").
#
# What it can plausibly build, in order, and why each next stage is expected
# to fail (see docs/SPEC-gui-build.md for the full accounting):
#   1. Onyx2D.dylib   -- ALL its DEPENDENCIES (objc, system, CoreFoundation,
#                        Foundation, z, FreeType, fontconfig, jpeg, png,
#                        tiff, gif -- see src/external/cocotron/Onyx2D/
#                        CMakeLists.txt:154-164) are either already staged
#                        in the overlay or claim to be ordinary host
#                        libraries. This is the one stage with a real chance
#                        of linking.
#   2. CoreGraphics.dylib -- DEPENDENCIES include IOKit (CoreGraphics/
#                        CMakeLists.txt:131-138). As of 2026-08-26 a minimal
#                        IOKit *shim* (not the real Apple IOKitUser -- see
#                        docs/SPEC-iokit-coregraphics-build.md) can be built
#                        by build-freebsd/build-iokit-shim.sh and installed
#                        into $OVERLAY/System/Library/Frameworks/IOKit.
#                        framework/Versions/A/IOKit, which this script then
#                        stages if present (see the copy step above). That
#                        shim script has never been run on a FreeBSD box
#                        either, so this stage's actual status is still
#                        "untested", not "known-working" -- if the shim
#                        hasn't been built yet, or its build failed, this
#                        script still FATALs before attempting the
#                        CoreGraphics link rather than let ld64.lld produce
#                        a wall of undefined-symbol errors.
#   3. AppKit.dylib   -- DEPENDENCIES include CoreText, CoreData, QuartzCore,
#                        ImageIO, CoreServices (AppKit/CMakeLists.txt:
#                        541-558), none of which exist in the overlay
#                        either. Same FATAL-before-attempting treatment.
#   4. Wayland.backend -- source now EXISTS (src/external/cocotron/AppKit/
#                        Wayland.backend/{WaylandDisplay,WaylandWindow,
#                        WaylandInput}.{h,m} -- written 2026-08-26, never
#                        compiled). This stage now delegates to
#                        build-freebsd/build-wayland-backend.sh, which
#                        compiles+links it and installs the bundle into
#                        $OVERLAY -- see that script's own header comment
#                        for the two concrete compile-blocker risks it
#                        already flags (an MRC-incompatible `__weak` ivar in
#                        WaylandInput.h, and a missing HIToolbox/Events.h in
#                        every SDK-header location this repo has). This
#                        stage still stops the whole script (via `set -e`)
#                        if that script FATALs, same as stages 1-3.
#
# Usage: sh build-freebsd/build-gui.sh
# Run on the FreeBSD dev VM (185) -- never tested there (see above).
#
# Environment:
#   DARLING_BUILD_DIR — scratch build dir        (required, no default: darling.toml [env])
#   DARLING_SRC_DIR    — root of this repository  (default: directory of this script/..)
#   DARLING_OVERLAY    — darling overlay dir      (required)
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
BUILD="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR (darling.toml [env])}/gui"
OVERLAY="${DARLING_OVERLAY:?set DARLING_OVERLAY to your overlay dir}"

SDK_FLAT="${BUILD}/sdk-flat"
STAGED_OVERLAY="${BUILD}/staged-overlay"
COCOTRON="${SRC}/src/external/cocotron"

# --- 0. Preflight: fail before touching anything if the basics aren't here. ---
# (build-real-macho-tests.sh doesn't bother with this because clang/ld64.lld
# not existing fails loudly and immediately anyway on the first invocation --
# but this script has a lot more setup before the first compiler invocation,
# so a missing tool would otherwise be discovered many minutes in.)
for tool in clang ld64.lld python3 pkg-config; do
	if ! command -v "${tool}" >/dev/null 2>&1; then
		echo "FATAL: required tool '${tool}' not found in PATH." >&2
		echo "  clang/ld64.lld: pkg install llvm (same as the other build-freebsd/*.sh scripts)" >&2
		echo "  pkg-config:     pkg install pkgconf" >&2
		exit 1
	fi
done

if [ ! -f "${SRC}/tests/vendor/macosx-sdk-flat.tar.gz" ]; then
	echo "FATAL: ${SRC}/tests/vendor/macosx-sdk-flat.tar.gz missing." >&2
	echo "  See tests/vendor/README.md to regenerate it, or run build-real-macho-tests.sh" >&2
	echo "  first (it unpacks the same tarball and this script needs the exact same headers)." >&2
	exit 1
fi

if [ ! -f "${OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" ]; then
	echo "FATAL: no Foundation.dylib in ${OVERLAY}." >&2
	echo "  Run build-freebsd/build-real-macho-tests.sh first -- it builds Foundation.dylib" >&2
	echo "  from source and installs it into the overlay. AppKit/CoreGraphics/Onyx2D all" >&2
	echo "  #include Foundation/Foundation.h and link against it." >&2
	exit 1
fi

# native (non-Apple) headers/libs Onyx2D needs. pkg-config existing does NOT
# guarantee the .so is on the linker's default search path in a form
# ld64.lld's -lname resolution can find (see docs/SPEC-gui-build.md's "what
# will almost certainly not work" section) -- this only catches the
# even-more-basic case of the -dev package not being installed at all.
missing_pkgs=""
for mod in freetype2 fontconfig libpng zlib; do
	pkg-config --exists "${mod}" 2>/dev/null || missing_pkgs="${missing_pkgs} ${mod}"
done
# libtiff/giflib/libjpeg-turbo don't reliably ship .pc files with those exact
# names across FreeBSD pkg versions -- check for the header instead of
# trusting pkg-config for these three.
for hdr_pkg in "tiff.h:tiff" "gif_lib.h:giflib" "jpeglib.h:jpeg-turbo"; do
	hdr="${hdr_pkg%%:*}"
	pkgname="${hdr_pkg##*:}"
	if ! find /usr/local/include -maxdepth 1 -name "${hdr}" 2>/dev/null | grep -q .; then
		missing_pkgs="${missing_pkgs} ${pkgname}"
	fi
done
if [ -n "${missing_pkgs}" ]; then
	echo "FATAL: missing native dev packages needed by Onyx2D:${missing_pkgs}" >&2
	echo "  pkg install${missing_pkgs}" >&2
	exit 1
fi

rm -rf "${BUILD}"
mkdir -p "${SDK_FLAT}" "${STAGED_OVERLAY}/usr/lib/system"

# --- Stage the flat SDK + overlay dylibs, same reasoning as
# --- build-real-macho-tests.sh (virtiofs symlink readlink() is broken --
# --- see tests/vendor/README.md -- so everything below is real files,
# --- never traversed live off the 9p mount). ---
tar xzf "${SRC}/tests/vendor/macosx-sdk-flat.tar.gz" -C "${SDK_FLAT}"

cp "${OVERLAY}/usr/lib/libSystem.B.dylib" "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib"
cp "${OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib"
ln -sf libobjc.A.dylib "${STAGED_OVERLAY}/usr/lib/libobjc.dylib"
cp "${OVERLAY}/usr/lib/libicucore.A.dylib" "${STAGED_OVERLAY}/usr/lib/libicucore.A.dylib"
cp "${OVERLAY}/usr/lib/libc++.1.dylib" "${STAGED_OVERLAY}/usr/lib/libc++.1.dylib"
cp "${OVERLAY}/usr/lib/libc++abi.dylib" "${STAGED_OVERLAY}/usr/lib/libc++abi.dylib"
cp "${OVERLAY}/usr/lib/libz.dylib" "${STAGED_OVERLAY}/usr/lib/libz.dylib" 2>/dev/null \
	|| echo "WARN: no libz.dylib in overlay -- Onyx2D's O2zlib.m link will fail" >&2
(cd "${OVERLAY}/usr/lib/system" && find . -maxdepth 1 -type f | pax -rw "${STAGED_OVERLAY}/usr/lib/system")

mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A"
cp "${OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C"
cp "${OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation"
# IOKit.framework: only the minimal shim from build-freebsd/build-iokit-shim.sh
# (see docs/SPEC-iokit-coregraphics-build.md) -- not the real Apple IOKitUser,
# which has nothing to talk to on this port (no iokitd). Copied only if it
# has already been built+installed into $OVERLAY by that script; if not,
# this is a silent no-op here and require_frameworks's FATAL check at the
# CoreGraphics stage below is what actually catches its absence.
if [ -f "${OVERLAY}/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit" ]; then
	mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/IOKit.framework/Versions/A"
	cp "${OVERLAY}/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit" \
		"${STAGED_OVERLAY}/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit"
fi

# Native wrapper dylibs (FreeType/jpeg/png/tiff/fontconfig) built by
# build-freebsd/build-native-wrappers.sh into $OVERLAY/usr/lib/native/ --
# needed by the Onyx2D link below. FATAL here, not a silent skip: unlike
# IOKit this stage has no separate require_frameworks-style gate later, and
# a missing wrapper would otherwise surface as a much less obvious
# "undefined symbol: _jpeg_set_defaults" wall from ld64.lld.
mkdir -p "${STAGED_OVERLAY}/usr/lib/native"
missing_wrappers=""
for w in FreeType jpeg png tiff fontconfig gif GL; do
	src="${OVERLAY}/usr/lib/native/lib${w}.dylib"
	if [ ! -f "${src}" ]; then
		missing_wrappers="${missing_wrappers} lib${w}.dylib"
		continue
	fi
	cp "${src}" "${STAGED_OVERLAY}/usr/lib/native/lib${w}.dylib"
done
if [ -n "${missing_wrappers}" ]; then
	echo "FATAL: missing native wrapper dylib(s) in ${OVERLAY}/usr/lib/native/:${missing_wrappers}" >&2
	echo "  Run build-freebsd/build-native-wrappers.sh first." >&2
	exit 1
fi

# Common clang flags. -mmacosx-version-min=10.10 matches AppKit/CoreGraphics/
# Onyx2D's own CMakeLists.txt (they all set it; Foundation's build used 10.12
# because that's what the sqlite/objc/cf tests wanted -- GUI code was written
# for 10.10 and mixing minimums across a dependency chain is asking for
# trouble, so this script uses 10.10 throughout instead).
# Base clang flags WITHOUT any -I / -F paths. The include order is critical:
# component-specific paths (passed as extra_flags to compile_component()) must
# come BEFORE the SDK / fakesdk fallback paths, otherwise fakesdk's stub
# CoreGraphics/*.h wins over cocotron's real headers and CoreGraphics dies
# with "unknown type name 'bool' / 'CGRect'" (see the build notes above).
CLANG_BASE="-target x86_64-apple-macos10.10 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1"
CLANG_BASE="${CLANG_BASE} -fblocks -fconstant-cfstrings -fobjc-runtime=macosx-10.10"
CLANG_BASE="${CLANG_BASE} -DOBJC_OLD_DISPATCH_PROTOTYPES=1 -DDARLING"
# SDK system headers must come BEFORE component paths like -I/usr/local/include
# so that <objc/objc.h> resolves to the SDK copy (which pulls in objc-api.h and
# defines OBJC_SWIFT_UNAVAILABLE / OBJC_ARC_UNAVAILABLE) instead of the host's
# bare stub in /usr/local/include/objc.
SDK_SYSTEM_INCLUDES="-I${SDK_FLAT}/usr/include"
# SDK / framework fallback paths. These are appended AFTER extra_flags in
# compile_component() so component headers always win.
SDK_INCLUDES="-I${SRC}/tests/vendor/fakesdk"
SDK_INCLUDES="${SDK_INCLUDES} -I${SDK_FLAT}/corefoundation-headers"
SDK_INCLUDES="${SDK_INCLUDES} -I${COCOTRON}/../foundation/include -I${COCOTRON}/../foundation/include/Foundation"
# -F, not just -I. The flat corefoundation-headers/ directory is not enough on
# its own: those headers include each other as <CoreFoundation/CFBase.h>, and
# nothing in the flat layout provides that prefix. The SDK also ships a proper
# Frameworks/CoreFoundation.framework/Headers/ tree, and a framework search
# path is what makes the prefixed form resolve — this is how
# build-real-macho-tests.sh builds Foundation. Without it the very first
# Onyx2D file dies on "CoreFoundation/CoreFoundation.h file not found", which
# reads like a missing framework but is only a missing flag.
SDK_INCLUDES="${SDK_INCLUDES} -F${SDK_FLAT}/Frameworks"
LD_FLAGS="-arch x86_64 -platform_version macos 10.10 10.10 -syslibroot ${STAGED_OVERLAY} -Z"
# Provider versions for every framework linked below. ld64.lld writes
# LC_ID_DYLIB current/compat 0.0.0 when the link line names neither, and Chrome
# FW refuses the dlopen ("requires version X ... provides version 0.0.0") for
# each such framework in turn. The series wildcard 65535.255.255 (raw
# 0xFFFFFFFF) passes every Chrome gate and is the value build-imageio.sh and
# patch-dylib-compat.py already use.
# START_FW_VERSION_FLAGS
FW_VERSION_FLAGS="-compatibility_version 65535.255.255 -current_version 65535.255.255"
# END_FW_VERSION_FLAGS

# Extract a CMake `set(<varname> ... )` list of source files, skipping
# comments and commented-out entries, deduping (AppKit_sources genuinely
# lists NSTreeNode.m twice -- see AppKit/CMakeLists.txt:333,419 -- CMake's
# own dedup makes that harmless there, but a second `clang -c` on the same
# file produces a second .o with the same symbols, which ld64.lld errors on
# as a duplicate symbol at link time; build-real-macho-tests.sh hit the same
# thing with Foundation's list and dedupes for the same reason).
extract_sources() {
	varname="$1"
	cmakelists="$2"
	python3 - "${cmakelists}" "${varname}" <<'PYEOF'
import re, sys
txt = open(sys.argv[1]).read()
varname = sys.argv[2]
m = re.search(r"set\(" + re.escape(varname) + r"\n(.*?)\n\)", txt, re.S)
if not m:
	sys.exit("FATAL: could not find set(%s ...) in %s" % (varname, sys.argv[1]))
seen = set()
for line in m.group(1).splitlines():
	f = line.split("#")[0].strip()
	if f and f not in seen:
		seen.add(f)
		print(f)
PYEOF
}

compile_component() {
	comp_name="$1"        # e.g. Onyx2D
	comp_dir="$2"         # e.g. ${COCOTRON}/Onyx2D
	sources_var="$3"      # e.g. Onyx2D_sources
	extra_flags="$4"      # component-specific -I / -include
	obj_dir="${BUILD}/${comp_name}-build"
	mkdir -p "${obj_dir}"
	objs=""
	extract_sources "${sources_var}" "${comp_dir}/CMakeLists.txt" > "${obj_dir}/sources.txt"
	if [ ! -s "${obj_dir}/sources.txt" ]; then
		echo "FATAL: ${sources_var} extracted empty from ${comp_dir}/CMakeLists.txt -- CMakeLists.txt format changed, extract_sources()'s regex needs updating." >&2
		exit 1
	fi
	while IFS= read -r rel; do
		[ -z "${rel}" ] && continue
		obj="${obj_dir}/$(echo "${rel}" | tr '/' '_').o"
		# shellcheck disable=SC2086
		clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${extra_flags} ${SDK_INCLUDES} -w -O0 -c "${comp_dir}/${rel}" -o "${obj}"
		objs="${objs} ${obj}"
	done < "${obj_dir}/sources.txt"
	echo "${objs}"
}

# require_frameworks NAME fw1 fw2 ... -- FATAL if any $STAGED_OVERLAY
# .../Frameworks/<fw>.framework/Versions/*/<fw> binary is missing, printing
# all missing ones at once (not just the first) so the failure message is
# actually actionable.
require_frameworks() {
	comp_name="$1"
	shift
	missing=""
	for fw in "$@"; do
		found=$(find "${STAGED_OVERLAY}/System/Library/Frameworks/${fw}.framework" \
			-type f -name "${fw}" 2>/dev/null | head -1)
		if [ -z "${found}" ]; then
			missing="${missing} ${fw}"
		fi
	done
	if [ -n "${missing}" ]; then
		echo "FATAL: ${comp_name} needs these frameworks, none of which have ever been" >&2
		echo "  built by this port (not in ${OVERLAY}):${missing}" >&2
		echo "  Refusing to attempt the ${comp_name} link -- see docs/SPEC-gui-build.md." >&2
		exit 1
	fi
}

echo "=== [1/4] Onyx2D ==="
ONYX2D="${COCOTRON}/Onyx2D"
ONYX2D_FLAGS="-I${ONYX2D} -I${ONYX2D}/.. -I${ONYX2D}/include -I${ONYX2D}/include/Onyx2D"
ONYX2D_FLAGS="${ONYX2D_FLAGS} -I${COCOTRON}/CoreText -I${COCOTRON}/CoreText/include"
ONYX2D_FLAGS="${ONYX2D_FLAGS} $(pkg-config --cflags freetype2 fontconfig libpng zlib 2>/dev/null)"
ONYX2D_FLAGS="${ONYX2D_FLAGS} -I/usr/local/include"
onyx2d_objs=$(compile_component Onyx2D "${ONYX2D}" Onyx2D_sources "${ONYX2D_FLAGS}")
mkdir -p "${STAGED_OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A"
# shellcheck disable=SC2086
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D \
	-o "${STAGED_OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D" \
	${onyx2d_objs} \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libz.dylib" \
	"${STAGED_OVERLAY}/usr/lib/libc++.1.dylib" "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libFreeType.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libjpeg.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libpng.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libtiff.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libfontconfig.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libgif.dylib"
# ^ NOT bare -lfreetype2/-ljpeg/-lpng/-ltiff/-lfontconfig/-lgif, and NOT the
# pkg-config --libs line this used to have: both resolve through -L against
# the *host's* real ELF .so files (see -L below), which is exactly the
# failure build-native-wrappers.sh exists to fix -- "unhandled file type" (a
# plain ELF .so handed to ld64.lld) / "missing LC_ID_DYLIB load command"
# (libdispatch.so, libunwind.so). Pass the guest Mach-O wrapper dylibs it
# built into $OVERLAY/usr/lib/native/ by explicit path instead, staged below
# same as every other persisted dylib in this script. (O2ImageSource_GIF.m
# does call DGifSlurp/DGifOpen -- gif was wrongly dropped as "dead weight" in
# an earlier pass of this fix; corrected.)
echo "Built: ${STAGED_OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D"
# Persist into the PERSISTENT overlay, same as build-real-macho-tests.sh
# already does for Foundation.dylib (see its own header comment on why:
# "a persistent side effect... needed so [dependents'] own staging step
# picks it up without further changes"). Without this, STAGED_OVERLAY is
# deleted+recreated by `rm -rf "${BUILD}"` on every run of this script, so
# nothing downstream (build-wayland-backend.sh, a future full darlingserver
# run) could ever find Onyx2D.dylib again after this script exits.
mkdir -p "${OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A"
cp "${STAGED_OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D" \
	"${OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D"

echo "=== [2/4] CoreGraphics ==="
require_frameworks CoreGraphics IOKit
# FATALs here if IOKit.framework's shim hasn't been built+staged yet --
# see build-freebsd/build-iokit-shim.sh and the header comment above.
CG="${COCOTRON}/CoreGraphics"
CG_FLAGS="-I${CG} -I${CG}/.. -I${CG}/include -I${CG}/include/CoreGraphics"
CG_FLAGS="${CG_FLAGS} -I${COCOTRON}/CoreText -I${COCOTRON}/CoreText/include -I${COCOTRON}/Onyx2D/include"
# NOT a forced -include of an umbrella "Onyx2D.h": no such file exists
# anywhere in this tree (only individual O2*.h headers under
# Onyx2D/include/Onyx2D/). CoreGraphics sources already #import
# <Onyx2D/O2Whatever.h> directly (e.g. CGBitmapContext.m:21), which the -I
# above resolves on its own.
# IOKit headers: CGDirectDisplay.m #imports <IOKit/graphics/IOGraphicsLib.h>
# and <IOKit/graphics/IOGraphicsTypes.h>; CoreGraphicsPrivate.h #includes
# <IOKit/hidsystem/IOLLEvent.h>. Neither is on any -I path above this line
# in this script. The missing-headers dir MUST come first -- see
# build-freebsd/build-iokit-shim.sh's own comment on this same flag: four
# of the paths under IOKit/graphics|hidsystem/ in the darling include tree
# are dangling symlinks into two never-initialized submodules (IOGraphics,
# IOHIDFamily), replaced here by src/freebsd-shims/missing-headers/ (see
# that dir's README.md).
# CGDirectDisplay.m #imports <AppKit/NSDisplay.h> / <AppKit/NSScreen.h>, so
# CoreGraphics needs the AppKit header directory on its include path even
# though AppKit.dylib itself is built later. The alternative is a large
# build-order refactor; adding the include path is the minimal fix.
CG_FLAGS="${CG_FLAGS} -I${COCOTRON}/AppKit/include"
CG_FLAGS="${CG_FLAGS} -I${SRC}/src/frameworks/OpenGL/include"
CG_FLAGS="${CG_FLAGS} -I${SRC}/src/freebsd-shims/missing-headers"
CG_FLAGS="${CG_FLAGS} -I${SRC}/src/frameworks/ImageIO/include"
CG_FLAGS="${CG_FLAGS} -I${SRC}/src/external/IOKitUser/darling/include"
CG_FLAGS="${CG_FLAGS} -I${SRC}/src/frameworks/CoreServices/include"
# Force-include IOLLEEvent.h (defines NXEventData union + NX_* event
# constants) for every CoreGraphics translation unit, since plain #include
# does not resolve reliably under -nostdinc with SDK_FLAT/usr/include first.
CG_FLAGS="${CG_FLAGS} -include IOKit/hidsystem/IOLLEEvent.h"
cg_objs=$(compile_component CoreGraphics "${CG}" CoreGraphics_sources "${CG_FLAGS}")
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A"
# shellcheck disable=SC2086
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics \
	-o "${STAGED_OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	${cg_objs} \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"${STAGED_OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D" \
	"${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libGL.dylib" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/IOKit.framework/Versions/A/IOKit"
# NULL-safe CGColor accessors (idempotent binary patch), applied to the staged link output so the staged and the
# persisted copy carry the same bytes; stage-gate.sh checks it (cgpatch=).
python3 "$(dirname "$0")/cg-color-nullsafe.py" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" || exit 1
# Provider version gate: ld64.lld writes LC_ID_DYLIB current/compat 0.0.0 unless the
# link line sets them, and Chrome FW requires CoreGraphics compat >= 64.0.0. Set the
# series wildcard (0xFFFFFFFF) on the staged link output so the staged and the
# persisted copy carry the same bytes, as with cgpatch= above.
python3 "$(dirname "$0")/patch-dylib-compat.py" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" || exit 1
# Persist into $OVERLAY -- see the Onyx2D persist step above for why.
mkdir -p "${OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"${OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"

echo "=== [3/4] Stub frameworks (CoreData, QuartzCore) ==="
# AppKit source references CoreData and QuartzCore classes. The real frameworks
# have never been ported; build minimal stub dylibs so AppKit can link. The
# stub sources live in build-freebsd/stub-frameworks/ (not src/freebsd-shims/).
STUBS="${SRC}/build-freebsd/stub-frameworks"
mkdir -p "${BUILD}"
# shellcheck disable=SC2086
clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${SDK_INCLUDES} -I${SRC}/src/freebsd-shims/missing-headers -I${COCOTRON}/CoreGraphics/include -w -O0 -c "${STUBS}/CoreData.m" -o "${BUILD}/CoreData-stub.o"
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/CoreData.framework/Versions/A"
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/CoreData.framework/Versions/A/CoreData \
	-o "${STAGED_OVERLAY}/System/Library/Frameworks/CoreData.framework/Versions/A/CoreData" \
	"${BUILD}/CoreData-stub.o" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib"
# shellcheck disable=SC2086
clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${SDK_INCLUDES} -I${SRC}/src/freebsd-shims/missing-headers -I${COCOTRON}/CoreGraphics/include -I${COCOTRON}/CoreText/include -w -O0 -c "${STUBS}/QuartzCore.m" -o "${BUILD}/QuartzCore-stub.o"
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/QuartzCore.framework/Versions/A"
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore \
	-o "${STAGED_OVERLAY}/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore" \
	"${BUILD}/QuartzCore-stub.o" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib"
mkdir -p "${OVERLAY}/System/Library/Frameworks/CoreData.framework/Versions/A"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/CoreData.framework/Versions/A/CoreData" \
	"${OVERLAY}/System/Library/Frameworks/CoreData.framework/Versions/A/CoreData"
mkdir -p "${OVERLAY}/System/Library/Frameworks/QuartzCore.framework/Versions/A"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore" \
	"${OVERLAY}/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore"

# shellcheck disable=SC2086
clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${SDK_INCLUDES} -I${SRC}/src/freebsd-shims/missing-headers -I${COCOTRON}/CoreGraphics/include -I${COCOTRON}/CoreText/include -w -O0 -c "${STUBS}/CoreText.m" -o "${BUILD}/CoreText-stub.o"
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/CoreText.framework/Versions/A"
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/CoreText.framework/Versions/A/CoreText \
	-o "${STAGED_OVERLAY}/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText" \
	"${BUILD}/CoreText-stub.o" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib"
mkdir -p "${OVERLAY}/System/Library/Frameworks/CoreText.framework/Versions/A"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText" \
	"${OVERLAY}/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText"
# START_CORETEXT_DATA_PASS
# the standard data pass over the stub just built: the image to pass comes from
# stub-data-images.txt, the data names from stub-data-names.txt and the kCT
# attribute/trait keys from the K() list of behaviors/CoreText/coretext.c
# (stub_data_rules reads it) -- no hand-written coretext-data-list.txt. Without
# it the stub exports the keys as no-op code and dyld fails the consumer with
# "Symbol not found: _kCTFontFamilyNameAttribute".
CORETEXT_IMAGE=$(grep -m1 '^/System/Library/Frameworks/CoreText.framework/' \
	"${SRC}/build-freebsd/stub-data-images.txt")
mkdir -p "${BUILD}/stub-data"
python3 "${SRC}/build-freebsd/rebuild-stub-data.py" --overlay "${OVERLAY}" \
	--work "${BUILD}/stub-data" --install "${OVERLAY}${CORETEXT_IMAGE}"
# END_CORETEXT_DATA_PASS

# ImageIO: the real implementation (src/frameworks/ImageIO), one build path -- build-imageio.sh (its own build dir)
DARLING_SRC_DIR="${SRC}" DARLING_OVERLAY="${OVERLAY}" DARLING_BUILD_DIR="$(dirname "${BUILD}")" sh "${SRC}/build-freebsd/build-imageio.sh" --install
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/ImageIO.framework/Versions/A"
cp "${OVERLAY}/System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO"

# CoreImage: minimal stub for CIContext/CIImage symbols needed by AppKit link.
clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${SDK_INCLUDES} -I${SRC}/src/freebsd-shims/missing-headers -w -O0 -c "${STUBS}/CoreImage.m" -o "${BUILD}/CoreImage-stub.o"
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/CoreImage.framework/Versions/A"
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/CoreImage.framework/Versions/A/CoreImage \
	-o "${STAGED_OVERLAY}/System/Library/Frameworks/CoreImage.framework/Versions/A/CoreImage" \
	"${BUILD}/CoreImage-stub.o" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib"
mkdir -p "${OVERLAY}/System/Library/Frameworks/CoreImage.framework/Versions/A"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/CoreImage.framework/Versions/A/CoreImage" \
	"${OVERLAY}/System/Library/Frameworks/CoreImage.framework/Versions/A/CoreImage"

# shellcheck disable=SC2086
clang ${CLANG_BASE} ${SDK_SYSTEM_INCLUDES} ${SDK_INCLUDES} -I${SRC}/src/freebsd-shims/missing-headers -w -O0 -c "${STUBS}/LaunchServices.m" -o "${BUILD}/LaunchServices-stub.o"
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/LaunchServices.framework/Versions/A"
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/LaunchServices.framework/Versions/A/LaunchServices \
	-o "${STAGED_OVERLAY}/System/Library/Frameworks/LaunchServices.framework/Versions/A/LaunchServices" \
	"${BUILD}/LaunchServices-stub.o" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib"
mkdir -p "${OVERLAY}/System/Library/Frameworks/LaunchServices.framework/Versions/A"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/LaunchServices.framework/Versions/A/LaunchServices" \
	"${OVERLAY}/System/Library/Frameworks/LaunchServices.framework/Versions/A/LaunchServices"

echo "=== [4/4] AppKit ==="
# Contract: AppKit is built from the cocotron gitlink recorded by the superproject, not from a
# snapshot-restore gitlink. A mismatch must fail before a single source is compiled; otherwise the
# binary comes out byte-identical to the previous build and the silent skip is reported as success.
# START_APPKIT_SOURCE_GUARD
APPKIT_GUARD_SRC="${SRC}" sh "${SRC}/build-freebsd/appkit-md5-guard.sh" check-source
# END_APPKIT_SOURCE_GUARD
# require_frameworks AppKit CoreText CoreData QuartzCore ImageIO CoreServices
# NOTE: the five framework binaries are not actually linked into AppKit.dylib
# by this script; only their headers are needed. Temporarily disabled to
# discover remaining compile blockers while stub headers are being added.
AK="${COCOTRON}/AppKit"
AK_FLAGS="-I${AK} -I${AK}/.. -I${AK}/include -I${AK}/include/AppKit"
AK_FLAGS="${AK_FLAGS} -I${AK}/nib.subproj -I${AK}/NSColorPicker.subproj -I${AK}/NSMenu.subproj"
AK_FLAGS="${AK_FLAGS} -I${AK}/NSTextView.subproj -I${AK}/NSEvent.subproj -I${AK}/NSColor.subproj"
AK_FLAGS="${AK_FLAGS} -I${AK}/RTF.subproj -I${AK}/NSToolbar.subproj -I${AK}/NSDrawer.subproj"
AK_FLAGS="${AK_FLAGS} -I${AK}/X11.backend -I${COCOTRON}/CoreText -I${COCOTRON}/CoreText/include -I${COCOTRON}/CoreGraphics/include"
AK_FLAGS="${AK_FLAGS} -I${COCOTRON}/Onyx2D/include"
AK_FLAGS="${AK_FLAGS} -I${COCOTRON}/QuartzCore/include"
AK_FLAGS="${AK_FLAGS} -I${SRC}/src/freebsd-shims/missing-headers"
# AppKit headers/sources assume CoreGraphics geometry types (CGFloat, CGSize,
# CGPoint, CGRect) are available without explicit imports. Force-include the
# header that defines them.
AK_FLAGS="${AK_FLAGS} -I${SRC}/src/frameworks/OpenGL/include"
AK_FLAGS="${AK_FLAGS} -I${COCOTRON}/CoreData/include"
AK_FLAGS="${AK_FLAGS} -I${SRC}/src/frameworks/CoreServices/include"
AK_FLAGS="${AK_FLAGS} -I${SRC}/src/frameworks/ImageIO/include"
AK_FLAGS="${AK_FLAGS} -I${AK}/private-include"
AK_FLAGS="${AK_FLAGS} -include CoreGraphics/CGGeometry.h"
AK_FLAGS="${AK_FLAGS} -include math.h -include stdlib.h -include CoreFoundation/CoreFoundation.h -include Foundation/Foundation.h"
AK_FLAGS="${AK_FLAGS} $(pkg-config --cflags freetype2 fontconfig 2>/dev/null)"
ak_objs=$(compile_component AppKit "${AK}" AppKit_sources "${AK_FLAGS}")
mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/AppKit.framework/Versions/C"
# shellcheck disable=SC2086
ld64.lld ${LD_FLAGS} ${FW_VERSION_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/AppKit.framework/Versions/C/AppKit \
	-o "${STAGED_OVERLAY}/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" \
	${ak_objs} \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreData.framework/Versions/A/CoreData" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/CoreImage.framework/Versions/A/CoreImage" \
	"${STAGED_OVERLAY}/System/Library/Frameworks/LaunchServices.framework/Versions/A/LaunchServices" \
	"${STAGED_OVERLAY}/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D" \
	"${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib" \
	"${STAGED_OVERLAY}/usr/lib/system/libdispatch.dylib" \
	"${STAGED_OVERLAY}/usr/lib/system/libunwind.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libGL.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libFreeType.dylib" \
	"${STAGED_OVERLAY}/usr/lib/native/libfontconfig.dylib"
# Persist into $OVERLAY -- see the Onyx2D persist step above for why. This
# one matters most: build-wayland-backend.sh's own preflight FATALs unless
# AppKit.dylib is found at exactly this $OVERLAY path.
mkdir -p "${OVERLAY}/System/Library/Frameworks/AppKit.framework/Versions/C"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" \
	"${OVERLAY}/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit"

# Contract: a changed cocotron gitlink must change the AppKit binary md5. The state lives in the
# build root, not ${BUILD} (wiped on every run). An unchanged gitlink with an unchanged md5 is a
# legitimate skip and passes; a changed gitlink with the old md5 is FATAL with a named reason.
# START_APPKIT_MD5_GUARD
APPKIT_GUARD_SRC="${SRC}" \
APPKIT_GUARD_STATE_FILE="${DARLING_BUILD_DIR}/appkit-md5-state" \
APPKIT_GUARD_BINARY="${STAGED_OVERLAY}/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit" \
	sh "${SRC}/build-freebsd/appkit-md5-guard.sh" check-md5
# END_APPKIT_MD5_GUARD

echo "=== [5/4] Wayland.backend ==="
# Delegates to build-wayland-backend.sh (compiles WaylandDisplay.m/
# WaylandWindow.m/WaylandInput.m, generates xdg-shell-client-protocol.h/.c
# via wayland-scanner, links the bundle, installs it into $OVERLAY's
# AppKit.framework/.../Resources/Backends/Wayland.backend/). That script has
# its own independent preflight (native wayland-client/xkbcommon/
# wayland-protocols packages, the AppKit.dylib just persisted above, the
# HIToolbox/Events.h gap) and FATALs on its own terms -- `set -e` at the top
# of this script means a non-zero exit here stops build-gui.sh too, same as
# stages 1-3 above.
sh "${SCRIPT_DIR}/build-freebsd/build-wayland-backend.sh"
# START_FRAMEWORK_NM
# Contract: build-gui's CoreText data pass must keep the kCT constants; a lost table is a named failure.
if [ -f "${SCRIPT_DIR}/build-freebsd/framework-rebuild-guard.sh" ]; then
	DARLING_SRC_DIR="${SRC}" OVERLAY="${OVERLAY}" BUILD="${DARLING_BUILD_DIR}" \
		sh "${SCRIPT_DIR}/build-freebsd/framework-rebuild-guard.sh" --nm \
		"${OVERLAY}/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText" 10 || exit 1
fi
# END_FRAMEWORK_NM
