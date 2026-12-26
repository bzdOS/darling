#!/bin/sh
# Rebuild only CoreFoundation.dylib (after editing src/external/corefoundation/*)
# and install it into $OVERLAY. Mirrors the CoreFoundation section of the
# Darling CMakeLists (cf_c_sources + cf_sources, __CFInitialize via cf-init-ctor.s,
# -alias_list, -sectcreate __UNICODE, -reexported_symbols_list).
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
CF="${SRC}/src/external/corefoundation"

CLANG_FLAGS="-target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1"
CLANG_FLAGS="${CLANG_FLAGS} -I${SDK_FLAT}/usr/include -I${SRC}/tests/vendor/fakesdk"
LD_FLAGS="-arch x86_64 -platform_version macos 10.12 10.12 -syslibroot ${STAGED_OVERLAY} -Z"

CF_FLAGS="${CLANG_FLAGS} -fblocks -fconstant-cfstrings -fexceptions -fobjc-runtime=macosx-10.12"
CF_FLAGS="${CF_FLAGS} -include ${CF}/CoreFoundation_Prefix.h -include ${CF}/macros.h"
CF_FLAGS="${CF_FLAGS} -I${SDK_FLAT}/corefoundation-headers"
CF_FLAGS="${CF_FLAGS} -I${CF}/include -I${CF}/src -I${SRC}/src/external/foundation/src -I${SRC}/src/external/foundation/include"
CF_FLAGS="${CF_FLAGS} -I${SRC}/src/frameworks/CoreServices/include"
CF_FLAGS="${CF_FLAGS} -I${SRC}/build-freebsd/cf-stubs/include"
CF_FLAGS="${CF_FLAGS} -F${SDK_FLAT}/Frameworks"
CF_FLAGS="${CF_FLAGS} -include ${SRC}/build-freebsd/cf-stubs/cf-deritem-force.h"
CF_FLAGS="${CF_FLAGS} -DCF_BUILDING_CF -DDEPLOYMENT_TARGET_MACOSX=1 -DU_SHOW_DRAFT_API=1 -DU_SHOW_CPLUSPLUS_API=0"
CF_FLAGS="${CF_FLAGS} -DINCLUDE_OBJC -DDARLING -DDISPATCH_SUPPORT=1 -D__CONSTANT_CFSTRINGS__=1 -D__CONSTANT_STRINGS__=1 -DOBJC_OLD_DISPATCH_PROTOTYPES=1"
CF_FLAGS="${CF_FLAGS} -DCF_PRIVATE="
CF_FLAGS="${CF_FLAGS} -Wno-error=implicit-function-declaration -Wno-error=int-conversion -Wno-error=incompatible-function-pointer-types -w"

. "${HERE}/parallel-compile.sh"

# every object is made again: whether this script runs at all is decided by the inputs of its row in the stage list
rm -rf "${BUILD}/cf-build"
mkdir -p "${BUILD}/cf-build"

# Pull the two source lists out of the CMakeLists.
python3 - "${CF}/CMakeLists.txt" <<'PYEOF' > "${BUILD}/cf_sources.txt"
import re, sys
txt = open(sys.argv[1]).read()
def grab(name):
    m = re.search(r"set\(" + name + r"\n(.*?)\n\)", txt, re.S)
    out = []
    for line in m.group(1).splitlines():
        f = line.split("#")[0].strip()
        if f and not f.startswith("${") and f not in out:
            out.append(f)
    return out
c = grab("cf_c_sources")
# cf_sources = cf_c_sources + explicit .m/.S list after it
m = re.search(r"set\(cf_sources\n(.*?)\n\)", txt, re.S)
seen = set(c)
for line in m.group(1).splitlines():
    f = line.split("#")[0].strip()
    if f and not f.startswith("${") and f not in seen:
        seen.add(f)
        c.append(f)
for f in c:
    print(f)
PYEOF
# CFCalendarConstants.c holds the kCFDateFormatter* constant symbols but is
# not listed in cf_c_sources upstream; include it explicitly.
echo "CFCalendarConstants.c" >> "${BUILD}/cf_sources.txt"

# START_CF_OBJECTS
# Contract: the link line takes, in this order, the constructor stub, one object per listed source, the two C stubs
# and the string alias. The list and the two stubs are compiled together; cf-build holds no other object.
# ___CFInitialize registered as the first __mod_init_func entry (ld64.lld ignores -init; see cf-init-ctor.s).
# The two assembled stubs stay outside cf-build: an assembler leaves no depfile for the coverage check below.
clang -target x86_64-apple-macos10.12 -c "${SRC}/build-freebsd/cf-stubs/cf-init-ctor.s" -o "${BUILD}/cf-init-ctor.o"
cf_objs="${BUILD}/cf-init-ctor.o"
jobs="${BUILD}/cf-build/jobs"
: > "${jobs}"
cf_compile() {
    printf '%s %s -x objective-c -O0\n' "$1" "$2" >> "${jobs}"
    cf_objs="${cf_objs} $1"
}
while IFS= read -r rel; do
    [ -z "${rel}" ] && continue
    obj=${rel}   # the path with _ for /, without two processes a source
    while case ${obj} in */*) : ;; *) false ;; esac; do obj=${obj%%/*}_${obj#*/}; done
    case "${rel}" in
        *.S)
            # preprocessed assembly names its inputs too: the coverage check below reads a depfile per object
            clang -target x86_64-apple-macos10.12 -MD -MF "${BUILD}/cf-build/${obj}.o.d" \
                -c "${CF}/${rel}" -o "${BUILD}/cf-build/${obj}.o"
            cf_objs="${cf_objs} ${BUILD}/cf-build/${obj}.o"
            continue ;;
    esac
    cf_compile "${BUILD}/cf-build/${obj}.o" "${CF}/${rel}"
done < "${BUILD}/cf_sources.txt"
# GC no-op stub (objc_isAuto is absent from this runtime).
cf_compile "${BUILD}/cf-build/cf-gc-stub.o" "${SRC}/build-freebsd/cf-stubs/cf-gc-stub.c"
# Helpers absent from CoreFoundation; the real trampolines are CFForwardingPrep.S and NSInvoke-x86.S above.
cf_compile "${BUILD}/cf-build/cf-forwarding-stub.o" "${SRC}/build-freebsd/cf-stubs/cf-forwarding-stub.c"
CC_FLAGS="${CF_FLAGS}"
parallel_compile "${jobs}"

# ___CFConstantStringClassReference: real alias of the NSCFConstantString class
# (see cf-conststr-alias.s); ld64.lld would otherwise demote -alias results.
clang -target x86_64-apple-macos10.12 -c "${SRC}/build-freebsd/cf-stubs/cf-conststr-alias.s" -o "${BUILD}/cf-conststr-alias.o"
cf_objs="${cf_objs} ${BUILD}/cf-conststr-alias.o"

# a header read from a place the row does not name would never make the image stale
DARLING_SRC_DIR="${SRC}" sh "${HERE}/guest-images.sh" --covered-deps \
    System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation "${BUILD}/cf-build" \
    "${HERE}/framework-stage-list.txt"
# END_CF_OBJECTS

# NOTE: _OBJC_CLASS_$_NSObject / _OBJC_METACLASS_$_NSObject must NOT be
# defined or exported by CF. CF's NSObject.m only builds categories plus
# zero-size "$ld$add$os10.N$" availability markers; the real root class comes
# from libobjc.A.dylib. Aliasing the marker symbols (cf-nsobject-alias.s) put
# a garbage class in a literal pool and crashed libobjc's readClass.

mkdir -p "${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A"
ld64.lld ${LD_FLAGS} -dylib \
    -install_name /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation \
    -compatibility_version 150.0.0 -current_version 255.0.0 \
    -alias_list "${CF}/SymbolAliases" \
    -sectcreate __UNICODE __csbitmaps "${CF}/CFCharacterSetBitmaps.bitmap" \
    -sectcreate __UNICODE __properties "${CF}/CFUniCharPropertyDatabase.data" \
    -sectcreate __UNICODE __data "${CF}/CFUnicodeData-L.mapping" \
    -reexported_symbols_list "${CF}/reexport_x86_64.exp" \
    -o "${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
    ${cf_objs} \
    "${STAGED_OVERLAY}/usr/lib/libobjc.A.dylib" \
    "${STAGED_OVERLAY}/usr/lib/libicucore.A.dylib" \
    "${STAGED_OVERLAY}/usr/lib/system/libdispatch.dylib" \
    "${STAGED_OVERLAY}/usr/lib/libc++.1.dylib" "${STAGED_OVERLAY}/usr/lib/libc++abi.dylib" \
    "${STAGED_OVERLAY}/usr/lib/libSystem.B.dylib" \
    "${STAGED_OVERLAY}/usr/lib/system/libsystem_pthread.dylib" \
    "${STAGED_OVERLAY}/usr/lib/system/libsystem_malloc.dylib" \
    "${STAGED_OVERLAY}/usr/lib/system/libsystem_c.dylib"

mkdir -p "${OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A"
cp "${STAGED_OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation" \
   "${OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
echo "=== CoreFoundation rebuilt and installed to overlay ==="
file "${OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
