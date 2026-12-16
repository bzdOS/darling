#!/bin/sh
# libsystem-pair-test.sh - runs the PROV_LIBSYSTEM block of chrome-wl-run.sh against fake trees:
# no gate, no Chrome run. Cases: equal pair -> no GUARD-FAIL and both pair lines printed;
# staged != overlay -> GUARD-FAIL; overlay != build -> GUARD-FAIL; a pending full stage reports the
# staged delta without a GUARD-FAIL; a MISSING file -> GUARD-FAIL unverified.
# With DARLING_BUILD_DIR set it also reads a real Mach-O: the printed identity carries its LC_UUID.
# Prints one line: LIBSYSTEM-PAIR-TEST pass|fail [failed checks]      exit 0 on pass.
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d /tmp/libsys-pair.XXXXXX) || { echo "LIBSYSTEM-PAIR-TEST fail mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT
sed -n '/# START_PROV_LIBSYSTEM/,/# END_PROV_LIBSYSTEM/p' "$HERE/chrome-wl-run.sh" >"$T/block.sh"
[ -s "$T/block.sh" ] || { echo "LIBSYSTEM-PAIR-TEST fail extract"; exit 1; }
bad=""; ck() { [ "$2" = 0 ] || { bad="$bad $1"; echo "FAIL $1"; }; }
mk() { mkdir -p "$(dirname "$1")" && printf '%s\n' "$2" >"$1"; }
LS_B=usr/lib/libSystem.B.dylib
LS_C=usr/lib/system/libsystem_c.dylib
tree() { # dir: overlay, staged and build output all agree
	mk "$1/overlay/$LS_B" ov-b; mk "$1/overlay/$LS_C" ov-c
	mk "$1/local/$LS_B" ov-b;  mk "$1/local/$LS_C" ov-c
	mk "$1/build/cmake/src/external/libsystem/libSystem.B.dylib" ov-b
	mk "$1/build/cmake/src/external/libc/libsystem_c.dylib" ov-c
}
run() { # tree full_stage
	DARLING_OVERLAY="$1/overlay" _LOCAL="$1/local" DARLING_BUILD_DIR="$1/build" _FULL_STAGE="$2" \
		sh -c '. "$1/block.sh"' sh "$T"
}
# 1. equal everywhere: both pairs printed, nothing red
tree "$T/eq"; out=$(run "$T/eq" 0)
[ "$(printf '%s\n' "$out" | grep -c '^PROVENANCE libsystem ')" = 2 ]; ck equal-two-pairs $?
printf '%s\n' "$out" | grep -q '^GUARD-FAIL'; [ $? != 0 ]; ck equal-not-red $?
printf '%s\n' "$out" | grep -q 'libsystem_c overlay=.* staged=.* build=.*'; ck equal-ident-format $?
# 2. staged copy differs from the overlay the build made: red
printf 'other\n' >"$T/eq/local/$LS_C"; out=$(run "$T/eq" 0)
printf '%s\n' "$out" | grep -q '^GUARD-FAIL libsystem libsystem_c staged '; ck staged-delta-red $?
# 3. a pending full stage replaces the staged copy: reported, not red
out=$(run "$T/eq" 1)
printf '%s\n' "$out" | grep -q '^GUARD-FAIL'; [ $? != 0 ]; ck restage-not-red $?
printf '%s\n' "$out" | grep -q 'staged_delta=pre-restage'; ck restage-reported $?
# 4. overlay differs from the build output: red
printf 'other\n' >"$T/eq/build/cmake/src/external/libsystem/libSystem.B.dylib"; out=$(run "$T/eq" 0)
printf '%s\n' "$out" | grep -q '^GUARD-FAIL libsystem libSystem.B overlay .* != build '; ck build-delta-red $?
# 5. a file that cannot be named: red, unverified
rm -f "$T/eq/build/cmake/src/external/libc/libsystem_c.dylib"; out=$(run "$T/eq" 0)
printf '%s\n' "$out" | grep -q '^GUARD-FAIL libsystem libsystem_c unverified'; ck missing-red $?
# 6. real Mach-O: LC_UUID lands in the identity (only when a build tree is given)
if [ -n "${DARLING_BUILD_DIR:-}" ] && [ -f "$DARLING_BUILD_DIR/cmake/src/external/libsystem/libSystem.B.dylib" ]; then
	id=$(DARLING_OVERLAY=/none _LOCAL=/none DARLING_BUILD_DIR=/none \
		sh -c '. "$1/block.sh"; prov_ident "$2"' sh "$T" "$DARLING_BUILD_DIR/cmake/src/external/libsystem/libSystem.B.dylib")
	printf '%s\n' "$id" | grep -Eq '^[0-9a-f]+/[0-9A-F]{8}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{4}-[0-9A-F]{12}$'; ck real-uuid $?
else
	echo "note: no DARLING_BUILD_DIR Mach-O, UUID check skipped"
fi
[ -z "$bad" ] && { echo "LIBSYSTEM-PAIR-TEST pass"; exit 0; }
echo "LIBSYSTEM-PAIR-TEST fail$bad"; exit 1
