#!/bin/sh
# build-stub-data.sh - rebuild every stub framework / stand-in dylib whose data is exported
# as code, then fail the build if any generated stub still does it.
#
#   1. check-data-as-code.py classifies the installed overlay (ObjC classes, constants and
#      block objects bound through non-lazy pointers by the consumers) and writes the data
#      names to $BUILD/stub-data/data-names.txt (its exit status is the old state's).
#   2. rebuild-stub-data.py re-emits each stub image that has such a name: data as zero
#      filled objects, ObjC classes as real root classes, a name a real provider defines
#      as data is not shadowed. The old image is kept as <image>.pre-dataascode.
#   3. the gate runs again and must pass (set -e).
#
# An image which another row of framework-stage-list.txt builds is left to that row.
# The Chrome framework root for the string-constant providers is NULLCONST_CHROME_ROOT, default <overlay>/Frameworks (as null-const-probe.sh).
# Set CHROME_APP so the Chrome framework is a consumer (rule c of the check).
#
# Usage: DARLING_SRC_DIR=... DARLING_OVERLAY=... DARLING_BUILD_DIR=... [CHROME_APP=...] \
#        sh build-freebsd/build-stub-data.sh [--install]
set -e
# submodule trees = recorded commits + patches/series (a tree already in that state is not touched)
python3 "$(dirname "$0")/submodule-sync.py" || exit 1
# START_ONE_OWNER
# the generator rewrites every function of a listed image: none of them may have another builder
python3 "$(dirname "$0")/image_owners.py" --check
# END_ONE_OWNER
SRC="${DARLING_SRC_DIR:?}"; OV="${DARLING_OVERLAY:?}"; BD="${DARLING_BUILD_DIR:?}"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
W="$BD/stub-data"
mkdir -p "$W"
CHK="$SRC/build-freebsd/check-data-as-code.py"
# the exit status is the old state's; the list must be of this run, a list left by an earlier one is not
rm -f "$W/data-names.txt"
python3 "$CHK" --overlay "$OV" --emit-data "$W/data-names.txt" > "$W/check-before.txt" 2>&1 || true
tail -1 "$W/check-before.txt"
[ -f "$W/data-names.txt" ] || { tail -20 "$W/check-before.txt"; echo "FATAL: no data list from check-data-as-code.py"; exit 1; }
python3 "$CHK" --overlay "$OV" --list-stubs > "$W/stubs.txt"
# START_ROW_OWNED
# Contract: an image which another row of the stage list builds is that row's: rewritten here, it would no longer
# be what the row recorded. The real system libraries under usr/lib/system are never rewritten.
awk -F'|' '!/^[[:space:]]*#/ && NF >= 3 && $3 !~ /build-stub-data\.sh/ { n = split($1, s, " ")
	for (i = 1; i <= n; i++) print "/" s[i] "$" }' "$SRC/build-freebsd/framework-stage-list.txt" > "$W/row-owned.txt"
grep -v -e '/usr/lib/system/' -f "$W/row-owned.txt" "$W/stubs.txt" > "$W/images.txt"
# END_ROW_OWNED
# shellcheck disable=SC2046
python3 "$SRC/build-freebsd/rebuild-stub-data.py" --overlay "$OV" --work "$W" \
    --data-list "$W/data-names.txt" --chrome-providers "${NULLCONST_CHROME_ROOT:-$OV/Frameworks}" --skip-owned "$@" \
    $(cat "$W/images.txt")
# the installed darling-extras.dylib is the image this step rebuilt, so the build reference the run
# provenance compares against (chrome-wl-run.sh: CHECK extras_installed==extras_build, stage-gate.sh)
# follows it. Left at the pre-rebuild image, every later run reports "no" and the ladder reads rung 0.
_ext_out="$W/darling_extras_dylib"; _ext_ref="$BD/real-macho/staged-overlay/usr/lib/darling-extras.dylib"
case " $* " in
*" --install "*) if [ -f "$_ext_ref" ] && [ -f "$_ext_out" ] && cmp -s "$_ext_out" "$OV/usr/lib/darling-extras.dylib"; then
                     cmp -s "$_ext_out" "$_ext_ref" || { cp -p "$_ext_out" "$_ext_ref"; echo "build-stub-data: extras build reference follows the rebuilt image"; }
                 fi ;;
esac
# the gate: fails the build and lists the offenders when any stub still exports data as code
# (only meaningful once the rebuilt images are installed)
case " $* " in
*" --install "*) python3 "$CHK" --overlay "$OV"
                 # and no wrapper may export a class/data symbol its reexport target defines:
                 # one source of truth, the defect class cannot come back
                 python3 "$SRC/build-freebsd/nm-audit.py" "$OV" "$SRC" ;;
*) echo "build-stub-data: rebuilt images are in $W only (no --install): gate not run" ;;
esac
