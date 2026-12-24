#!/bin/sh
# build-suppl-stubs.sh — build and install SystemConfigurationExtras.dylib and the two supplement
# wrappers that re-export it (suppl.dylib and cg-supl.dylib). The only builder of the three: they
# are linked against each other, so they are always built and installed together. The wrappers come
# from their current export lists with build-freebsd/gen-cg-supl.py; what they re-export is the list
# WRAPPER_REEXPORTS there. framework-stage-list.txt rebuilds them when one of the sources changes.
#
# The export list of the installed dylib is the generator's input, so a rebuild
# keeps every symbol it had and changes only how the generator types them (the
# forwarding table: ___bzero -> _bzero, _bzero -> __platform_bzero).
#
# Install names are the ones the installed dylibs carry: suppl.dylib calls
# itself /usr/lib/supl.dylib, cg-supl.dylib calls itself /usr/lib/suppl.dylib.
# The CFString constants bind their isa two-level to CoreFoundation (-needed_library; -syslibroot
# lets the linker find what CoreFoundation re-exports by install name).
# -undefined dynamic_lookup is required: the forwarding stubs jump to symbols
# that a real image (libsystem_c/libsystem_platform) must provide.
#
# Every linked image is run through check-suppl-bodies.py; an outward pc-relative
# call/jump/RIP-relative reference in any body fails the build (set -e).
#
# Data is never emitted as code: check-data-as-code.py runs first over the installed
# overlay and writes the names it finds to be data (ObjC classes, block isa objects,
# constants bound through non-lazy pointers) to a list the generator reads; the linked
# images are then run through the same check, and a symbol exported as a code stub that
# is really data fails the build (set -e). ObjC classes come out of the generator as a
# real Objective-C source (<name>.s.m) linked into the image.
#
# Nothing but SystemConfigurationExtras.dylib (hand written answers, no configd) is installed before
# both wrappers pass their checks. The guest root is refreshed by the launcher, not from here.
#
# Usage: DARLING_OVERLAY= DARLING_BUILD_DIR= sh build-freebsd/build-suppl-stubs.sh [outdir]
set -e
set -o pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
OVERLAY="${DARLING_OVERLAY:?set DARLING_OVERLAY to your overlay dir}"
BUILD="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR to your build dir}"
OUT="${1:-${BUILD}/suppl-stubs}"

PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
export PATH

# START_STUB_RETURNS_GUARD
# a stub typed wrong hands its caller garbage: refuse the sources before anything is built
python3 "${SRC}/build-freebsd/check-stub-returns.py" --root "${SRC}"
# END_STUB_RETURNS_GUARD

mkdir -p "$OUT" "${BUILD}/stub-data"
CFW="${OVERLAY}/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
install_image() { cp "$1" "$2.new" && mv -f "$2.new" "$2"; }

# START_SC_EXTRAS
# Contract: the hand written SystemConfiguration answers, built first because both wrappers link to
# the installed copy; stub-data keeps the build reference stage-gate.sh compares the overlay with.
SCX=SystemConfigurationExtras
clang -target x86_64-apple-macos10.12 -O1 -w -fconstant-cfstrings \
    -c "${SRC}/build-freebsd/stub-frameworks/${SCX}.c" -o "${OUT}/${SCX}.o"
ld64.lld -dylib -arch x86_64 -platform_version macos 10.12 10.12 \
    -undefined dynamic_lookup -syslibroot "$OVERLAY" \
    -install_name "/usr/lib/${SCX}.dylib" \
    -compatibility_version 65535.255.255 -current_version 65535.255.255 \
    -o "${OUT}/${SCX}.dylib" "${OUT}/${SCX}.o" "$CFW" "${OVERLAY}/usr/lib/libSystem.B.dylib"
install_image "${OUT}/${SCX}.dylib" "${OVERLAY}/usr/lib/${SCX}.dylib"
install_image "${OUT}/${SCX}.dylib" "${BUILD}/stub-data/${SCX}_dylib"
# END_SC_EXTRAS

# classification pass over the installed state; its exit status is the old state's, not ours. It must write its list
# in this run: a list left by an earlier one would type the new wrappers after an older overlay.
rm -f "${OUT}/data-names.txt"
python3 "${SRC}/build-freebsd/check-data-as-code.py" --overlay "$OVERLAY" \
    --emit-data "${OUT}/data-names.txt" > "${OUT}/check-before.txt" 2>&1 || true
tail -1 "${OUT}/check-before.txt"
[ -f "${OUT}/data-names.txt" ] || { tail -20 "${OUT}/check-before.txt" >&2; echo "FATAL: no data list from check-data-as-code.py" >&2; exit 1; }
for pair in "suppl:/usr/lib/supl.dylib" "cg-supl:/usr/lib/suppl.dylib"; do
    name="${pair%%:*}"
    install="${pair#*:}"
    src_dylib="${OVERLAY}/usr/lib/${name}.dylib"
    [ -f "$src_dylib" ] || { echo "FATAL: ${src_dylib} missing" >&2; exit 1; }

    llvm-objdump --macho --exports-trie "$src_dylib" \
        | awk '$1 ~ /^0x/ {print $2}' > "${OUT}/${name}.names.txt"
    # the wrapper is generated from these names and installed over the old one: none means they were not read
    [ -s "${OUT}/${name}.names.txt" ] || { echo "FATAL: no export read from ${src_dylib}" >&2; exit 1; }

    echo "=== ${name} (install_name ${install}, $(wc -l < "${OUT}/${name}.names.txt") symbols)"
    python3 "${SRC}/build-freebsd/gen-cg-supl.py" "${OUT}/${name}.names.txt" "${OUT}/${name}.s" \
        "$install" "$OVERLAY" "$name" --data-list "${OUT}/data-names.txt"
    clang -target x86_64-apple-macos10.12 -c "${OUT}/${name}.s" -o "${OUT}/${name}.o"
    OBJS="${OUT}/${name}.o"
    if [ -f "${OUT}/${name}.s.m" ]; then
        clang -target x86_64-apple-macos10.12 -fobjc-runtime=macosx-10.12 \
            -c "${OUT}/${name}.s.m" -o "${OUT}/${name}.m.o"
        OBJS="${OBJS} ${OUT}/${name}.m.o"
    fi
    # START_REEXPORTS
    # Contract: link every image the generator dropped stubs for (one list, gen-cg-supl.py). The
    # framework's imports are two-level and name suppl: dyld looks a name up here first and then
    # follows the re-exports.
    LINKED="$(python3 "${SRC}/build-freebsd/gen-cg-supl.py" --reexports "$name" "$OVERLAY")"
    REEXPORTS=""
    for prov in $LINKED; do REEXPORTS="${REEXPORTS} -reexport_library ${prov}"; done
    # END_REEXPORTS
    NEEDCF="-needed_library $CFW"
    [ "$name" = cg-supl ] && NEEDCF=""
    # Set compatibility/current versions past Chrome's gate; 0.0.0 was the
    # cause of dyld rejecting dlopen ("requires version 45.0.0 ... provides 0.0.0").
    # 65535.255.255 (0xFFFFFFFF) is the series' provider convention.
    ld64.lld -dylib -arch x86_64 -platform_version macos 10.12 10.12 \
        -undefined dynamic_lookup \
        ${NEEDCF} \
        -syslibroot "${OVERLAY}" \
        ${REEXPORTS} \
        -install_name "$install" \
        -compatibility_version 65535.255.255 \
        -current_version 65535.255.255 \
        -o "${OUT}/${name}.dylib" ${OBJS}
    file "${OUT}/${name}.dylib"
    # Fail the build if any body has a pc-relative reference that leaves it.
    python3 "${SRC}/build-freebsd/check-suppl-bodies.py" "${OUT}/${name}.dylib"
    # Fail the build if data is exported as a code stub (symbols, consumers: see the check).
    python3 "${SRC}/build-freebsd/check-data-as-code.py" --overlay "$OVERLAY" --no-discover \
        --stub "${OUT}/${name}.dylib=/usr/lib/${name}.dylib"
done
for name in suppl cg-supl; do install_image "${OUT}/${name}.dylib" "${OVERLAY}/usr/lib/${name}.dylib"; done
echo "build-suppl-stubs: installed ${SCX}, suppl and cg-supl into ${OVERLAY}/usr/lib"
