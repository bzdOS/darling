#!/bin/sh
# stage-gate-wiring-test.sh - deterministic temp-fake guard for the gate staged-overlay wiring.
# Covers the marker local-overlay class (no guest/sudo/real staging; every tree is a mktemp fake):
#   (в) images.txt absolute baked prefix is de-prefixed to the runtime overlay; nested Framework
#       paths hash as staged (no staged=none from a missing nested target dir);
#   (б) KEEP_LOCAL: a pre-staged marker tree is the run truth - no overlay->staged downgrade copy,
#       the marker md5 is preserved, and staged==build md5-пара is green while the base overlay is older;
#   (а)/(б) an empty staged tree scans red pre-staging, then a post-STAGE-ONCE re-scan of the populated
#       tree clears it (re-eval);
#   reference: an image without a build reference is red by name; the framework-rebuild-guard record
#       wins over a stub-data copy; the copy is looked up under the name the generator writes;
#   non-keep refresh creates nested target dirs before the copy (mkdir -p), privileged cp overridden
#       to plain cp via STAGE_GATE_SUDO="" so the test needs no sudo.
# Prints one line: STAGE-GATE-WIRING-TEST pass|fail [checks]; exit 0 on pass.
HERE=$(cd "$(dirname "$0")" && pwd); GATE="$HERE/stage-gate.sh"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
T=$(mktemp -d "${TMPDIR:-/tmp}/gate-wiring-test.XXXXXX") || { echo "STAGE-GATE-WIRING-TEST fail mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT
tfail=""; ck() { # name rc-of-the-condition(0 = ok); appends to the TEST accumulator, never the gate `bad`
	[ "$2" = 0 ] || tfail="$tfail $1"
}
m() { [ -f "$1" ] && { md5 -q "$1" 2>/dev/null || md5sum "$1" | cut -d' ' -f1; } || echo none; }

# --- extract the scan function block (definitions only; production calls it after the END anchor)
STAGE_GATE_SUDO=""; export STAGE_GATE_SUDO
sed -n '/^# START_GATE_IMAGE_SCAN/,/^# END_GATE_IMAGE_SCAN/p' "$GATE" >"$T/scan.sh"
[ -s "$T/scan.sh" ]; ck extract $?
. "$T/scan.sh"

OV="$T/overlay"; SO="$T/staged"; BD="$T/build"; W="$BD/stub-data"; REF="$BD/real-macho/staged-overlay"
mkdir -p "$OV/usr/lib" "$OV/System/Library/Frameworks/AVFoundation.framework/Versions/A" \
         "$W" "$REF/usr/lib"
printf 'pre-marker-overlay-bytes' > "$OV/usr/lib/darling-extras.dylib"
printf 'avfoundation-image-bytes' > "$OV/System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation"
printf 'marker-build-bytes-fresh' > "$REF/usr/lib/darling-extras.dylib"
MARK_MD5=$(m "$REF/usr/lib/darling-extras.dylib")
# the build references the generator leaves in stub-data
printf 'pre-marker-overlay-bytes' > "$W/darling_extras_dylib"
printf 'avfoundation-image-bytes' > "$W/AVFoundation"
IMG="$W/images.txt"
{
	echo "$OV/usr/lib/darling-extras.dylib"
	echo "$OV/System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation"
} > "$IMG"
EXTRA_IMAGES=""; export EXTRA_IMAGES
DARLING_OVERLAY="$OV"; W="$W"; DARLING_BUILD_DIR="$BD"; export DARLING_OVERLAY W DARLING_BUILD_DIR
EXTRAS_BUILD_REF="$REF/usr/lib/darling-extras.dylib"; export EXTRAS_BUILD_REF

populate_staged() {
	rm -rf "$SO"
	mkdir -p "$SO/usr/lib" "$SO/System/Library/Frameworks/AVFoundation.framework/Versions/A"
	printf 'marker-build-bytes-fresh' > "$SO/usr/lib/darling-extras.dylib"
	printf 'avfoundation-image-bytes' > "$SO/System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation"
}

# === CASE 1: KEEP_LOCAL aligned, pre-staged marker SO -> green, no downgrade, nested present
populate_staged
DARLING_KEEP_LOCAL=1; STAGE_GATE_KEEP_STAGED=0; export DARLING_KEEP_LOCAL STAGE_GATE_KEEP_STAGED
gate_image_scan
[ -z "$bad" ]; ck kl-green-no-bad $?
case "$bad" in *staged=none*) false;; *) true;; esac; ck kl-no-staged-none $?
[ "$(m "$SO/usr/lib/darling-extras.dylib")" = "$MARK_MD5" ]; ck kl-marker-preserved $?
case "$bad" in *darling-extras*) false;; *) true;; esac; ck kl-extras-not-red $?

# === CASE 2: empty staged pre-staging -> red staged=none; STAGE-ONCE populate + re-scan -> green
rm -rf "$SO"; mkdir -p "$SO"
gate_image_scan
case "$bad" in *staged=none*) true;; *) false;; esac; ck empty-early-red $?
populate_staged
gate_image_scan
[ -z "$bad" ]; ck reeval-green-after-stageonce $?
case "$bad" in *staged=none*) false;; *) true;; esac; ck reeval-no-staged-none $?
[ "$(m "$SO/usr/lib/darling-extras.dylib")" = "$MARK_MD5" ]; ck reeval-marker-preserved $?

# === CASE 3: non-keep refresh, nested target missing -> mkdir -p + plain cp populates, no sudo
rm -rf "$SO"; mkdir -p "$SO/usr/lib"
DARLING_KEEP_LOCAL=0; unset STAGE_GATE_KEEP_STAGED; export DARLING_KEEP_LOCAL
gate_image_scan
[ -f "$SO/System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation" ]; ck refresh-nested-mkdir-cp $?
[ -f "$SO/usr/lib/darling-extras.dylib" ]; ck refresh-extras-cp $?
case "$bad" in *AVFoundation*|*darling-extras*) false;; *) true;; esac; ck refresh-clears-mismatch $?

# === CASE 4: images.txt baked under a DIFFERENT (generation) overlay root -> de-prefix + runtime hash
RUN4="$T/run-overlay"; SO4="$T/run-staged"; W4="$T/w4"
mkdir -p "$RUN4/usr/lib" "$SO4/usr/lib" "$W4"
printf 'runtime-lib-bytes' > "$RUN4/usr/lib/libSystem.B.dylib"
printf 'runtime-lib-bytes' > "$SO4/usr/lib/libSystem.B.dylib"
BAKED_ROOT="/images-generation/overlay"
echo "$BAKED_ROOT/usr/lib/libSystem.B.dylib" > "$W4/images.txt"
printf 'runtime-lib-bytes' > "$W4/libSystem_B_dylib"
DARLING_OVERLAY="$RUN4"; SO="$SO4"; W="$W4"
DARLING_KEEP_LOCAL=1; STAGE_GATE_KEEP_STAGED=0; export DARLING_OVERLAY SO W DARLING_KEEP_LOCAL STAGE_GATE_KEEP_STAGED
gate_image_scan
[ -z "$bad" ]; ck deprefix-any-overlay-green $?
case "$bad" in *images-generation*) false;; *) true;; esac; ck deprefix-no-baked-abspath $?

# === CASE 5: no reference for an image -> red by name, staged == overlay or not
DARLING_OVERLAY="$OV"; SO="$T/staged"; W="$BD/stub-data"; export DARLING_OVERLAY SO W
AV=System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation
AV_MD5=$(m "$OV/$AV")
populate_staged
rm "$W/AVFoundation"
for kl in 1 0; do
	DARLING_KEEP_LOCAL=$kl; export DARLING_KEEP_LOCAL
	gate_image_scan
	case "$bad" in *"$AV(built=none "*) true;; *) false;; esac; ck "noref-red-keep$kl" $?
done

# === CASE 6: the guard record is the reference; a stub-data copy left from an older build does not count
printf 'left-from-an-older-build' > "$W/AVFoundation"
echo "$AV $AV_MD5 sources" > "$BD/framework-build-md5.txt"
gate_image_scan
case "$bad" in *AVFoundation*) false;; *) true;; esac; ck record-over-stale-copy $?
printf 'avfoundation-image-bytes' > "$W/AVFoundation"
echo "$AV 00000000000000000000000000000000 sources" > "$BD/framework-build-md5.txt"
gate_image_scan
case "$bad" in *"$AV(built=00000000000000000000000000000000 "*) true;; *) false;; esac; ck record-mismatch-red $?
rm "$BD/framework-build-md5.txt"

# === CASE 7: the copy of a dashed name is darling_extras_dylib: one that differs from the overlay is red
printf 'another-build' > "$W/darling_extras_dylib"
printf 'pre-marker-overlay-bytes' > "$SO/usr/lib/darling-extras.dylib"
gate_image_scan
case "$bad" in *"darling-extras.dylib(built=$(m "$W/darling_extras_dylib") "*) true;; *) false;; esac; ck dashed-name-reference $?

sh -n "$GATE"; ck syntax-gate $?
sh -n "$HERE/chrome-sr-batch.sh"; ck syntax-batch $?
sh -n "$HERE/chrome-wl-run.sh"; ck syntax-wlrun $?
sh -n "$HERE/stage-gate-wiring-test.sh"; ck syntax-selftest $?

if [ -z "$tfail" ]; then echo "STAGE-GATE-WIRING-TEST pass"; exit 0; fi
echo "STAGE-GATE-WIRING-TEST fail$tfail"; exit 1
