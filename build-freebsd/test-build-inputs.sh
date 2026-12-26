#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/test-build-inputs.sh
# PURPOSE: a failing step makes build-all.sh red and names itself; an image of the stage list is built again when an
#          input of it changed and only then; a build script removes the temporary directory it made.
# INTENT: throwaway trees with stand-in steps and tools; nothing of this tree, of a build tree or of an overlay is
#         written.
# DEPENDENCIES: build-all.sh, framework-rebuild-guard.sh, framework_rebuild_guard.py, parallel-compile.sh,
#               guest-images.sh, build-mldr-only.sh, install-under-canon-lock.sh, build-crash-probe.sh, python3, md5.
# PUBLIC_API: sh build-freebsd/test-build-inputs.sh
# END_AI_HEADER
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/build-inputs.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT
unset DARLING_LOWER_OVERLAY DARLING_BUILD_DIR CHROME_APP FRAMEWORK_LIST FRAMEWORK_MD5 FRAMEWORK_LOG FRAMEWORK_BUILD_MD5 JOBS
fails=0
OUT=""
RC=0
bad() {
	echo "FAIL $*"
	printf '%s\n' "$OUT" | tail -8 | sed 's/^/    /'
	fails=$((fails + 1))
}
has() { printf '%s\n' "$OUT" | grep -qF -- "$1"; }
tool() {
	printf '#!/bin/sh\n%s\n' "$2" >"$1"
	chmod 755 "$1"
}

# START_TEST_FAILING_STEP
# Contract: build-all.sh as it is, with every step it starts replaced by a stand-in: the one named in FAIL_STEP
# prints a diagnostic and exits 3, and the build must end with that status, that diagnostic and the step's name.
A=$T/all
mkdir -p "$A/src/build-freebsd" "$A/src/tests" "$A/bin" "$A/build/real-macho" \
	"$A/build/bundle-principal-class-test/sdk-flat/Frameworks" "$A/overlay/usr/lib"
# the script sets its own PATH: the stand-in tools go in front of it
sed "s|^export PATH=\"|export PATH=\"$A/bin:|" "$HERE/build-all.sh" >"$A/src/build-freebsd/build-all.sh"
grep -qF "export PATH=\"$A/bin:" "$A/src/build-freebsd/build-all.sh" || bad "build-all.sh: no PATH line to prepend to"
cp "$HERE/tree-owner.sh" "$A/src/build-freebsd/"
tool "$A/bin/sudo" 'exec env "$@"'
for t in cc clang ld64.lld; do
	tool "$A/bin/$t" 'while [ $# -gt 1 ]; do [ "$1" != -o ] || : >"$2"; shift; done'
done
STEPS="build-mldr-only.sh|mldr
build-darlingserver.sh|darlingserver
guest-images.sh|guest images
build-foundation-only.sh|stand-in data
framework-rebuild-guard.sh|staged images
framework_links.py|staged images
browser-imports-check.py|staged images
image-coverage.py|staged images
run-smoke.sh|smoke"
printf '%s\n' "$STEPS" | while IFS='|' read -r s _; do
	case "$s" in
	*.py) printf 'import os, sys\nif os.environ.get("FAIL_STEP") == "%s":\n    print("diagnostic of %s", flush=True)\n    sys.exit(3)\n' \
		"$s" "$s" ;;
	*) printf '[ "${FAIL_STEP:-}" != %s ] || { echo "diagnostic of %s"; exit 3; }\n' "$s" "$s" ;;
	esac >"$A/src/build-freebsd/$s"
done
# the other python tools the script starts do nothing here
for s in $(sed 's/#.*//' "$HERE/build-all.sh" | grep -oE '[A-Za-z0-9_-]+\.py' | sort -u); do
	[ -f "$A/src/build-freebsd/$s" ] || : >"$A/src/build-freebsd/$s"
done
: >"$A/src/tests/load-wayland-backend.m" # the default test source: with it the build reaches the smoke step
build_all() {
	OUT=$(cd "$A" && FAIL_STEP=$1 DARLING_SRC_DIR=$A/src DARLING_BUILD_DIR=$A/build DARLING_OVERLAY=$A/overlay \
		sh "$A/src/build-freebsd/build-all.sh" 2>&1 </dev/null)
	RC=$?
}
build_all none
[ "$RC" = 0 ] || bad "build-all.sh is red with no failing step, rc=$RC"
! has BUILD-FAIL || bad "build-all.sh reports a failure with no failing step"
while IFS='|' read -r s step; do
	build_all "$s"
	[ "$RC" = 3 ] || bad "$s fails: build-all.sh rc=$RC, expected 3"
	has "diagnostic of $s" || bad "$s fails: its output is lost"
	[ "$(printf '%s\n' "$OUT" | tail -1)" = "BUILD-FAIL build-all: step=\"$step\" rc=3" ] ||
		bad "$s fails: the last line does not name the step $step"
done <<EOF
$STEPS
EOF
# END_TEST_FAILING_STEP

# START_TEST_ROW_INPUTS
# Contract: one row with a tree source, a source under the build tree and a tool; each change of an input or of
# the installed image rebuilds it, nothing else does, and an input that is not there is red.
G=$T/row
mkdir -p "$G/src/build-freebsd" "$G/build/inc" "$G/overlay/lib" "$G/bin"
python3 "$HERE/guard_stand.py" --cp "$G/src/build-freebsd/"
tool "$G/bin/fakecc" 'echo "fakecc 1"'
echo 'int a;' >"$G/src/a.c"
echo '#define H 1' >"$G/build/inc/h.h"
row() { printf 'lib/One | a.c build:inc/ tool:%s | %s\n' "$1" "$2" >"$G/src/build-freebsd/framework-stage-list.txt"; }
MAKE='cat a.c "$BUILD/inc/h.h" >"$OVERLAY/lib/One"'
row fakecc "$MAKE"
guard() {
	OUT=$(DARLING_SRC_DIR=$G/src OVERLAY=$G/overlay BUILD=$G/build FRAMEWORK_TOOL_PATH=$G/bin:/usr/bin:/bin \
		sh "$G/src/build-freebsd/framework-rebuild-guard.sh" "$1" 2>&1)
	RC=$?
}
built() { guard --rebuild; [ "$RC" = 0 ] && has "rebuilt fw=One" || bad "$1: not rebuilt, rc=$RC"; }
kept() { guard --rebuild; [ "$RC" = 0 ] && has "keep fw=One" || bad "$1: not kept, rc=$RC"; }
built "first run"
kept "unchanged inputs"
echo '#define H 2' >"$G/build/inc/h.h"
built "changed header"
grep -q 'H 2' "$G/overlay/lib/One" || bad "changed header: the image is the old one"
kept "after the changed header"
touch "$G/build/inc/h.h" "$G/src/a.c"
kept "touched files with the same content"
echo '#define N' >"$G/build/inc/new.h"
built "new header"
tool "$G/bin/fakecc" 'echo "fakecc 2"'
built "changed tool"
echo other >>"$G/overlay/lib/One"
built "replaced installed image"
guard --check
[ "$RC" = 0 ] || bad "--check after the rebuild, rc=$RC"
row fakecc 'echo why-it-broke; exit 4'
echo 'int b;' >"$G/src/a.c"
guard --rebuild
[ "$RC" != 0 ] && has why-it-broke && has "framework-rebuild=FAIL" || bad "failing row command: rc=$RC"
row nothere "$MAKE"
printf 'lib/Two | a.c tool:fakecc | cat a.c "$BUILD/inc/h.h" >"$OVERLAY/lib/Two"\n' >>"$G/src/build-freebsd/framework-stage-list.txt"
guard --rebuild
[ "$RC" != 0 ] && has "STAGECHK FAIL framework=One no such source: tool:nothere" ||
	bad "missing tool not named with its framework, rc=$RC"
has "rebuilt fw=Two" || bad "row after a missing tool was not checked, rc=$RC"
row fakecc "$MAKE"
rm -rf "$G/build/inc"
guard --rebuild
[ "$RC" != 0 ] && has "no such source: build:inc/" || bad "missing input tree accepted, rc=$RC"
# END_TEST_ROW_INPUTS

# START_TEST_PARALLEL_COMPILE
# Contract: every object is compiled; one that fails makes the whole call fail and is named with what was said.
P=$T/compile
mkdir -p "$P/bin" "$P/obj"
tool "$P/bin/clang" 'while [ $# -gt 0 ]; do
	case "$1" in -c) src=$2; shift ;; -o) obj=$2; shift ;; -MF) dep=$2; shift ;; esac
	shift
done
case "$src" in *broken*) echo "error: in $src"; exit 1 ;; esac
echo "$src" >"$obj"
echo "$obj: $src" >"$dep"'
compile() {
	rm -f "$P"/obj/*
	: >"$P/jobs"
	for n in "$@"; do printf '%s %s -O0\n' "$P/obj/$n.o" "$P/$n.c" >>"$P/jobs"; done
	OUT=$(PATH="$P/bin:$PATH" sh -c '. "$1"; CC_FLAGS=-w; parallel_compile "$2"' sh \
		"$HERE/parallel-compile.sh" "$P/jobs" 2>&1)
	RC=$?
}
compile one two three
[ "$RC" = 0 ] && [ -s "$P/obj/one.o" ] && [ -s "$P/obj/three.o" ] || bad "compile of three good files, rc=$RC"
compile one broken three
[ "$RC" != 0 ] && has "not compiled: broken.c" && has "error: in" && [ -s "$P/obj/three.o" ] ||
	bad "one broken file: rc=$RC"
# END_TEST_PARALLEL_COMPILE

# START_TEST_COVERAGE
# Contract: a file of the tree that a compile read and the row does not name is red.
C=$T/cover
mkdir -p "$C/src/inc" "$C/src/other" "$C/build/obj"
echo >"$C/src/inc/x.h"
echo >"$C/src/other/y.h"
echo 'lib/One | inc/ | true' >"$C/list"
: >"$C/build/obj/a.o"
covered() {
	echo "a.o: $*" >"$C/build/obj/a.o.d"
	OUT=$(DARLING_SRC_DIR=$C/src DARLING_BUILD_DIR=$C/build \
		sh "$HERE/guest-images.sh" --covered-deps lib/One "$C/build/obj" "$C/list" 2>&1)
	RC=$?
}
covered "$C/src/inc/x.h"
[ "$RC" = 0 ] || bad "a header the row names is refused, rc=$RC"
covered "$C/src/inc/x.h" "$C/src/other/y.h"
[ "$RC" != 0 ] && has "reads other/y.h" || bad "a header the row does not name is accepted, rc=$RC"
# END_TEST_COVERAGE

# START_TEST_SCRATCH_DIRS
# Contract: the temporary directory a build script makes is gone after success; after a failure it stays and the
# script says where it is.
S=$T/scratch
mkdir -p "$S/src/build-freebsd" "$S/src/tests" "$S/bin" "$S/overlay/usr/lib" "$S/build"
cp "$HERE/build-mldr-only.sh" "$HERE/install-under-canon-lock.sh" "$HERE/tree-owner.sh" "$S/src/build-freebsd/"
echo 'exit 0' >"$S/src/build-freebsd/guest-images.sh"
echo 'exit 0' >"$S/src/build-freebsd/xlate-table-check.sh"
# build-crash-probe.sh sets its own PATH: the stand-in tools go in front of it
sed "s|^PATH=\"|PATH=\"$S/bin:|" "$HERE/build-crash-probe.sh" >"$S/src/build-freebsd/build-crash-probe.sh"
grep -qF "PATH=\"$S/bin:" "$S/src/build-freebsd/build-crash-probe.sh" || bad "build-crash-probe.sh: no PATH line"
: >"$S/overlay/usr/lib/libSystem.B.dylib"
for t in python3 cmake tar; do tool "$S/bin/$t" 'exit 0'; done
tool "$S/bin/sysctl" 'echo 1'
tool "$S/bin/make" '[ -z "${FAIL_STEP:-}" ] || exit 3; : >mldr'
for t in clang ld64.lld; do
	tool "$S/bin/$t" '[ -z "${FAIL_STEP:-}" ] || exit 3
while [ $# -gt 1 ]; do [ "$1" != -o ] || : >"$2"; shift; done'
done
scratch_run() { # <script> <FAIL_STEP> [VAR=value ...]
	rm -rf "$S/tmp"
	mkdir -p "$S/tmp"
	_script=$1 _fail=$2
	shift 2
	OUT=$(cd "$S" && env "$@" PATH="$S/bin:$PATH" TMPDIR="$S/tmp" FAIL_STEP="$_fail" DARLING_SRC_DIR="$S/src" \
		DARLING_OVERLAY="$S/overlay" sh "$S/src/build-freebsd/$_script" 2>&1 </dev/null)
	RC=$?
}
for s in build-mldr-only.sh build-crash-probe.sh; do
	case $s in
	build-mldr-only.sh) set -- DARLING_BUILD_DIR="$S/build" DARLING_INSTALLED_LIBEXEC="$S/installed" \
		INSTALL_CANON_LOCK="$S/install.lock" ;;
	*) set -- ;;
	esac
	scratch_run "$s" "" "$@"
	[ "$RC" = 0 ] || bad "$s with stand-in tools, rc=$RC"
	[ -z "$(ls "$S/tmp")" ] || bad "$s: its temporary directory is left after success"
	scratch_run "$s" yes "$@"
	[ "$RC" = 3 ] || bad "$s with a failing tool, rc=$RC, expected 3"
	kept=$(ls "$S/tmp")
	[ -n "$kept" ] && has "kept: $S/tmp/$kept" || bad "$s fails: its directory is not kept and named"
	[ "$s" != build-mldr-only.sh ] || grep -qF -- -Werror=implicit-function-declaration "$S/tmp/$kept/CMakeLists.txt" ||
		bad "$s: a call to an undeclared function is not an error"
done
# END_TEST_SCRATCH_DIRS

OUT=""
[ "$fails" = 0 ] || { echo "BUILD-INPUTS FAIL checks=$fails"; exit 1; }
echo "BUILD-INPUTS pass"
