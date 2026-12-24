#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/build-ld64.sh
# PURPOSE: the host linker of the guest images, built from the cctools-port of this tree (commit plus patches/series).
# INTENT: the linker is patched like any other submodule, so it is rebuilt like any other image:
#         guest-image-list.txt names it and runs this script when a source changed. A linker built by hand
#         from another tree does not follow a patch of this one.
# DEPENDENCIES: cmake, ninja, the system cc and c++, build-host-tools/ld64-toolchain.cmake.
# PUBLIC_API: build-ld64.sh; installs build-host-tools/ld64/x86_64-apple-darwin20-ld of the tree.
#   Env: DARLING_SRC_DIR, DARLING_BUILD_DIR.
# END_AI_HEADER
set -e
SRC="${DARLING_SRC_DIR:?set DARLING_SRC_DIR}"
W="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR}/host-tools/ld64"
TRIPLET=x86_64-apple-darwin20
OUT="$SRC/build-host-tools/ld64/$TRIPLET-ld"

# START_LINKER_BUILD
# Contract: configured from nothing each time, so no cache of other sources or another toolchain decides it.
# ld64 compiles its build date in (__DATE__). Held still, the same sources give the same bytes.
export SOURCE_DATE_EPOCH=0
cmake --fresh -G Ninja -S "$SRC/src/external/cctools-port/cctools/ld64/src" -B "$W" \
	-DCMAKE_TOOLCHAIN_FILE="$SRC/build-host-tools/ld64-toolchain.cmake" -DCMAKE_BUILD_TYPE=Release \
	-DAPPLE_TARGET_TRIPLET_PRIMARY="$TRIPLET" -DTARGET_x86_64=ON
ninja -C "$W" "$TRIPLET-ld"
# END_LINKER_BUILD

# START_LINKER_INSTALL
# Contract: by rename, so a link that runs beside this keeps a whole linker. The same bytes are left alone:
# their age is what tells guest-images.sh that an output was linked by an older linker.
mkdir -p "${OUT%/*}"
if cmp -s "$W/$TRIPLET-ld" "$OUT"; then
	echo "BUILD-LD64 same $OUT"
else
	cp "$W/$TRIPLET-ld" "$OUT.new"
	chmod 755 "$OUT.new"
	mv -f "$OUT.new" "$OUT"
	echo "BUILD-LD64 installed $OUT"
fi
# END_LINKER_INSTALL
