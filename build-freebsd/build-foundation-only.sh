#!/bin/sh
# Rebuild only Foundation.dylib (after editing src/external/foundation/src/*)
# and install it into $OVERLAY. Mirrors the Foundation section of
# build-real-macho-tests.sh. With --stand-ins it only refreshes the stand-in images that depend on Foundation.
set -e
# the compiler and linker of the gate build, whoever runs this: another clang would make another image
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
HERE="$(cd "$(dirname "$0")" && pwd)"
SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
BUILD="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR to your build dir}/real-macho"
OVERLAY="${DARLING_OVERLAY:?set DARLING_OVERLAY to your overlay dir}"
STAGED_OVERLAY="${BUILD}/staged-overlay"
SDK_FLAT="${DARLING_BUILD_DIR}/bundle-principal-class-test/sdk-flat"
FOUND="${SRC}/src/external/foundation"
CF="${SRC}/src/external/corefoundation"

# START_STAND_IN_DATA_PASS
# Contract: a stand-in image carries a class only while no real image defines it, and a behaviour
# source takes effect only through this pass; nothing else runs it for these two. FoundationExtras
# drops the classes the Foundation just installed defines; AuthenticationServices takes its
# behaviours. The work directory is the one the stage gate compares the installed images against.
# No script installs these images. If one starts to, the pass refuses it and this script fails.
stand_in_data_pass() {
	for img in usr/lib/FoundationExtras.dylib \
		System/Library/Frameworks/AuthenticationServices.framework/Versions/A/AuthenticationServices; do
		[ -f "${OVERLAY}/${img}" ] || continue
		python3 "${SRC}/build-freebsd/rebuild-stub-data.py" --overlay "${OVERLAY}" \
			--work "${DARLING_BUILD_DIR}/stub-data" --install "${OVERLAY}/${img}"
	done
}
# END_STAND_IN_DATA_PASS
if [ "${1:-}" = --stand-ins ]; then
	stand_in_data_pass
	exit 0
fi

CLANG_FLAGS="-target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1"
CLANG_FLAGS="${CLANG_FLAGS} -I${SDK_FLAT}/usr/include -I${SRC}/tests/vendor/fakesdk"
LD_FLAGS="-arch x86_64 -platform_version macos 10.12 10.12 -syslibroot ${STAGED_OVERLAY} -Z"

FOUND_FLAGS="${CLANG_FLAGS} -fblocks -fconstant-cfstrings -fexceptions -fobjc-runtime=macosx-10.12"
FOUND_FLAGS="${FOUND_FLAGS} -include ${CF}/CoreFoundation_Prefix.h -include ${CF}/macros.h"
FOUND_FLAGS="${FOUND_FLAGS} -I${SDK_FLAT}/corefoundation-headers"
FOUND_FLAGS="${FOUND_FLAGS} -I${FOUND}/include -I${FOUND}/include/Foundation -I${FOUND}/src"
FOUND_FLAGS="${FOUND_FLAGS} -DNSBUILDINGFOUNDATION=1 -DINCLUDE_OBJC -DDEPLOYMENT_TARGET_MACOSX=1"
FOUND_FLAGS="${FOUND_FLAGS} -D__CONSTANT_CFSTRINGS__=1 -D__CONSTANT_STRINGS__=1 -DOBJC_OLD_DISPATCH_PROTOTYPES=1"
FOUND_FLAGS="${FOUND_FLAGS} -DPAGE_SIZE=4096 -DDARLING -F${SDK_FLAT}/Frameworks"
FOUND_FLAGS="${FOUND_FLAGS} -Wno-error=implicit-function-declaration -Wno-error=int-conversion"

. "${HERE}/parallel-compile.sh"

# every object is made again: whether this script runs at all is decided by the inputs of its row in the stage list
rm -rf "${BUILD}/found-build"
mkdir -p "${BUILD}/found-build"
python3 - "${FOUND}/CMakeLists.txt" <<'PYEOF' > "${BUILD}/foundation_sources.txt"
import re, sys
txt = open(sys.argv[1]).read()
m = re.search(r"set\(foundation_sources\n(.*?)\n\)", txt, re.S)
excluded = {"src/NSTask.m", "src/NSNetServices.m"}
seen = set()
for line in m.group(1).splitlines():
	f = line.split("#")[0].strip()
	if f and f not in excluded and f not in seen:
		seen.add(f)
		print(f)
PYEOF

# START_FOUNDATION_OBJECTS
# Contract: the link line takes one object per listed source, then the URL stubs, then the behaviours, in this order.
# All are compiled together; found-build holds no other object.
found_objs=""
jobs="${BUILD}/found-build/jobs"
: > "${jobs}"
found_compile() {
	printf '%s %s %s\n' "$1" "$2" "$3" >> "${jobs}"
	found_objs="${found_objs} $1"
}
while IFS= read -r rel; do
	[ -z "${rel}" ] && continue
	flags="-w -O0"
	case "${rel}" in
		*.c) flags="-x objective-c -w -O0" ;;
	esac
	found_compile "${BUILD}/found-build/$(echo "${rel}" | tr '/' '_').o" "${FOUND}/${rel}" "${flags}"
done < "${BUILD}/foundation_sources.txt"
# URL loading class placeholders (NSURLRequest, NSURLSession, ...): macOS binaries bind them to Foundation
found_compile "${BUILD}/found-build/freebsd-shims_foundation_url_stubs.o" \
	"${SRC}/src/freebsd-shims/foundation_url_stubs.m" "-w -O0"
# START_FOUNDATION_BEHAVIOR
# Contract: stub-frameworks/behaviors/Foundation/*.m are classes a consumer binds two-level to
# Foundation.framework (NSConstantIntegerNumber); the copy in FoundationExtras.dylib is not consulted
# for that bind. They are linked into the real Foundation image here, never through
# rebuild-stub-data.py: Foundation is a real implementation, and that tool re-emits every export as a
# stub (measured on the installed image: 263 functions, 685 data objects and 247 ObjC classes
# replaced, 2664072 -> 468912 bytes).
for b in "${SRC}/build-freebsd/stub-frameworks/behaviors/Foundation"/*.m; do
	[ -f "$b" ] || continue
	found_compile "${BUILD}/found-build/behavior_$(basename "$b").o" "$b" "-w -O1"
done
# END_FOUNDATION_BEHAVIOR
CC_FLAGS="${FOUND_FLAGS}"
parallel_compile "${jobs}"
# a header read from a place the row does not name would never make the image stale
DARLING_SRC_DIR="${SRC}" sh "${HERE}/guest-images.sh" --covered-deps \
	System/Library/Frameworks/Foundation.framework/Versions/C/Foundation "${BUILD}/found-build" \
	"${HERE}/framework-stage-list.txt"
# END_FOUNDATION_OBJECTS

mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C"
# Foundation reexports CoreFoundation (as src/external/foundation/CMakeLists.txt does): macOS binaries bind
# classes such as NSPropertyListSerialization to Foundation, while here they live in CoreFoundation.
# The reexported library must stay LAST: ld64.lld 19 writes both LC_LOAD_DYLIB and LC_REEXPORT_DYLIB for it but
# counts one library ordinal, so any library after it would get shifted bind ordinals.
# Versions match the Foundation that apps were linked against.
# shellcheck disable=SC2086
ld64.lld ${LD_FLAGS} -dylib \
	-install_name /System/Library/Frameworks/Foundation.framework/Versions/C/Foundation \
	-compatibility_version 300.0.0 -current_version 300.0.0 \
	-o "${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" \
	${found_objs} \
	"${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" "${STAGED_OVERLAY}/usr/lib/libicucore.A.dylib" \
	"${STAGED_OVERLAY}/usr/lib/libc++.1.dylib" "${STAGED_OVERLAY}/usr/lib/libc++abi.dylib" \
	"${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib" \
	-reexport_library "${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"

mkdir -p "${OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C"
FDEST="${OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" "${FDEST}.new-$$"
mv -f "${FDEST}.new-$$" "${FDEST}"

stand_in_data_pass
echo "=== Foundation rebuilt and installed to overlay ==="
file "${OVERLAY}/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation"
