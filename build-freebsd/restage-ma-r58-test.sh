#!/bin/sh
# restage-ma-r58-test.sh - guard-case test for restage-ma-r58.sh on a fake overlay/build.
# Tool wrappers on PATH stand in for clang/ld64.lld/llvm-nm/python3, so no real link happens.
# START_RESTAGE_MA_R58_TEST
# Contract: a CGColor=0 build is refused with no overlay write and no baseline entry; a
# CGColor=2 build installs one md5 across overlay/stage/stub-data and records it; a second
# guard --rebuild on that state keeps. Prints RESTAGE-MA-TEST pass|fail and exits 0 on pass.
# END_RESTAGE_MA_R58_TEST
set -e
HERE=$(cd "$(dirname "$0")" && pwd -P)
SCRIPT="$HERE/restage-ma-r58.sh"
GUARD="$HERE/framework-rebuild-guard.sh"
REALPY=$(command -v python3)
FW="System/Library/Frameworks/MediaAccessibility.framework/Versions/A/MediaAccessibility"
SCRATCH="$(cd "$(dirname "$0")/.." && pwd -P)/scratch/rma58-test.$$"
pass() { echo "RESTAGE-MA-TEST pass"; exit 0; }
fail() { echo "RESTAGE-MA-TEST fail: $*"; exit 1; }
trap 'rm -rf "$SCRATCH"' EXIT

for f in "$SCRIPT" "$GUARD"; do [ -f "$f" ] || fail "missing $f"; done
sh -n "$SCRIPT" || fail "sh -n $SCRIPT"
sh -n "$GUARD" || fail "sh -n $GUARD"

OV="$SCRATCH/overlay"; BD="$SCRATCH/build"; SRC="$SCRATCH/src"; FB="$SCRATCH/fakebin"
mkdir -p "$FB" "$OV/usr/lib/system" \
         "$OV/System/Library/Frameworks/CoreFoundation.framework/Versions/A" \
         "$OV/System/Library/Frameworks/Foundation.framework/Versions/C" \
         "$OV/System/Library/Frameworks/CoreGraphics.framework/Versions/A" \
         "$SRC/src/frameworks/MediaAccessibility/src" "$SRC/build-freebsd" "$BD"

# the script and the guard take each other from DARLING_SRC_DIR/build-freebsd, so the fake tree has both
cp "$SCRIPT" "$SRC/build-freebsd/"
"$REALPY" "$HERE/guard_stand.py" --cp "$SRC/build-freebsd/"

cat >"$FB/clang" <<'EOF'
#!/bin/sh
out=""; prev=""
for a in "$@"; do [ "$prev" = "-o" ] && out="$a"; prev="$a"; done
[ -n "$out" ] && : >"$out"
exit 0
EOF
cat >"$FB/ld64.lld" <<'EOF'
#!/bin/sh
out=""; prev=""
for a in "$@"; do [ "$prev" = "-o" ] && out="$a"; prev="$a"; done
[ -n "$out" ] || exit 1
: >"$out"
i=0; while [ "$i" -lt "${FAKE_CGCOLOR:-0}" ]; do echo CGColorCreateGenericGray >>"$out"; i=$((i+1)); done
echo _kMACaptionAppearanceSettingsChangedNotification >>"$out"
exit 0
EOF
cat >"$FB/llvm-nm" <<'EOF'
#!/bin/sh
for a in "$@"; do last="$a"; done
[ -f "$last" ] && cat "$last"
exit 0
EOF
cat >"$FB/python3" <<'EOF'
#!/bin/sh
case "${1:-}" in
 -) exec "$REALPY" "$@" ;;
 *check-data-as-code.py*)
      emit=""; prev=""
      for a in "$@"; do [ "$prev" = "--emit-data" ] && emit="$a"; prev="$a"; done
      [ -n "$emit" ] && echo fake_data_name >"$emit"
      echo "check-data-as-code: fake"; exit 0 ;;
 *rebuild-stub-data.py*)
      work=""; ov=""; in=""; prev=""
      for a in "$@"; do
          [ "$prev" = "--work" ] && work="$a"; [ "$prev" = "--overlay" ] && ov="$a"; prev="$a"; in="$a"
      done
      # the generator's input is made by the script: a clean overlay has no framework to read
      case "$in" in "$ov"/*) echo "generator input taken from the overlay: $in" >&2; exit 1 ;; esac
      grep -q _kMACaptionAppearanceSettingsChangedNotification "$in" || { echo "no data name in $in" >&2; exit 1; }
      mkdir -p "$work"
      printf '.section __TEXT,__cstring\n_kMACaptionAppearanceSettingsChangedNotification\n' >"$work/ma.s"
      echo "rebuild-stub-data: fake"; exit 0 ;;
 *) exec "$REALPY" "$@" ;;
esac
EOF
chmod 755 "$FB/clang" "$FB/ld64.lld" "$FB/llvm-nm" "$FB/python3"

echo "fake cf" >"$OV/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
echo "fake ns" >"$OV/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation"
echo "fake cg" >"$OV/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"
echo "CGColorCreateGenericGray" >"$SRC/src/frameworks/MediaAccessibility/src/MediaAccessibility.c"
# the row of the image, with the only sources the fake tree has
awk -F ' [|] ' -v fw="$FW" '$1 == fw { print $1 " | src/frameworks/MediaAccessibility/ build-freebsd/restage-ma-r58.sh | " $3 }' \
	"$HERE/framework-stage-list.txt" >"$SRC/build-freebsd/framework-stage-list.txt"
[ -s "$SRC/build-freebsd/framework-stage-list.txt" ] || fail "no MA line in stage list"

run_restage() {
	FAKE_CGCOLOR="$1" PATH="$FB:$PATH" REALPY="$REALPY" \
		DARLING_SRC_DIR="$SRC" DARLING_OVERLAY="$OV" DARLING_BUILD_DIR="$BD" \
		sh "$SCRIPT"
}

set +e
run_restage 0 >"$SCRATCH/refuse.log" 2>&1
refuse_rc=$?
set -e
[ "$refuse_rc" -ne 0 ] || fail "refuse case exited 0"
grep -q 'REFUSE' "$SCRATCH/refuse.log" || fail "refuse case has no REFUSE line: $(tail -8 "$SCRATCH/refuse.log")"
[ ! -f "$BD/framework-build-md5.txt" ] || fail "refuse case wrote a baseline"
[ ! -e "$OV/$FW" ] || fail "refuse case wrote the image"

run_restage 2 >"$SCRATCH/success.log" 2>&1 || fail "success case exited nonzero: $(tail -3 "$SCRATCH/success.log")"
[ "$(grep -ac CGColorCreateGenericGray "$OV/$FW")" -eq 2 ] || fail "success case CGColor != 2"
[ -f "$BD/framework-build-md5.txt" ] || fail "success case wrote no baseline"
grep -q "^$FW " "$BD/framework-build-md5.txt" || fail "success case baseline lacks MA entry"
[ "$(md5 -q "$OV/$FW")" = "$(md5 -q "$BD/real-macho/staged-overlay/$FW")" ] || fail "stage copy md5 mismatch"
[ "$(md5 -q "$OV/$FW")" = "$(md5 -q "$BD/stub-data/MediaAccessibility")" ] || fail "stub-data copy md5 mismatch"

set +e
FAKE_CGCOLOR=2 PATH="$FB:$PATH" REALPY="$REALPY" \
	DARLING_SRC_DIR="$SRC" OVERLAY="$OV" BUILD="$BD" \
	sh "$GUARD" --rebuild >"$SCRATCH/guard.log" 2>&1
guard_rc=$?
set -e
[ "$guard_rc" -eq 0 ] || fail "guard rc=$guard_rc: $(tail -3 "$SCRATCH/guard.log")"
grep -q 'FRAMEWORK-REBUILD keep fw=MediaAccessibility' "$SCRATCH/guard.log" || fail "guard did not keep on repeat"
pass
