#!/bin/sh
# surface-frame-reader-test.sh - the three CoreFoundation callback structures in
# tests/src/surface-frame-reader.c are loaded by address (LOAD_STRUCT), not dereferenced
# (LOAD_CONSTANT): dlsym returns the address of the structure and its first field
# (version) is 0, so dereferencing it reads NULL and reports "missing constant".
# Parts: (1) source contract; (2) negative control on a mutated copy; (3) dlsym semantics
# on a host-built .so with a version=0 structure. No build, no guest, no real overlay.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="${DARLING_SRC_DIR:-$(cd "$HERE/.." && pwd)}"
SRC="$ROOT/tests/src/surface-frame-reader.c"
CC="${CC:-cc}"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT INT TERM
bad=0
fail() { echo "surface-frame-reader-test: $1" >&2; bad=1; }

# START_CONTRACT
# check_contract FILE: 0 when FILE loads kCFTypeDictionaryKeyCallBacks,
# kCFTypeDictionaryValueCallBacks and kCFTypeArrayCallBacks with LOAD_STRUCT(cf, ...),
# keeps every LOAD_CONSTANT on the kIOSurface string constants, and has no bind-time
# &kCFType reference. Prints the first broken rule and returns 1 otherwise.
check_contract() {
	_f=$1
	[ -f "$_f" ] || { echo "missing source file: $_f"; return 1; }
	grep -q '^#define LOAD_STRUCT(' "$_f" || { echo "no LOAD_STRUCT macro"; return 1; }
	_def=$(awk '/^#define LOAD_STRUCT\(/{f=1} f{print; if (!/\\$/) exit}' "$_f")
	printf '%s\n' "$_def" | grep -q 'dlsym(' || { echo "LOAD_STRUCT does not call dlsym"; return 1; }
	if printf '%s\n' "$_def" | grep -qE 'variable[[:space:]]*=[[:space:]]*\*'; then
		echo "LOAD_STRUCT dereferences the dlsym address"; return 1
	fi
	printf '%s\n' "$_def" | grep -qE 'variable[[:space:]]*=[[:space:]]*address' || {
		echo "LOAD_STRUCT does not assign the dlsym address directly"; return 1; }
	if grep -q 'LOAD_CONSTANT(cf,' "$_f"; then
		echo "a CF callback structure is still loaded with LOAD_CONSTANT(cf, ...)"; return 1
	fi
	for _sym in kCFTypeDictionaryKeyCallBacks kCFTypeDictionaryValueCallBacks kCFTypeArrayCallBacks; do
		grep -qE "^[[:space:]]*LOAD_STRUCT\(cf, [A-Za-z_]+, \"$_sym\"\);" "$_f" || {
			echo "$_sym is not loaded with LOAD_STRUCT(cf, ...)"; return 1; }
	done
	if grep -q '&kCFType' "$_f"; then
		echo "bind-time reference to a CF callback structure (&kCFType)"; return 1
	fi
	_n=$(grep -c '^[[:space:]]*LOAD_CONSTANT(surface,' "$_f" || true)
	[ "$_n" -eq 11 ] || { echo "expected 11 kIOSurface constants via LOAD_CONSTANT(surface, ...), found $_n"; return 1; }
	_m=$(grep -c '^[[:space:]]*LOAD_CONSTANT(' "$_f" || true)
	[ "$_n" -eq "$_m" ] || { echo "LOAD_CONSTANT used outside the kIOSurface constants"; return 1; }
	for _sym in kIOSurfaceWidth kIOSurfaceHeight kIOSurfaceAllocSize kIOSurfacePixelFormat \
		kIOSurfacePlaneInfo kIOSurfacePlaneWidth kIOSurfacePlaneHeight kIOSurfacePlaneBytesPerElement \
		kIOSurfacePlaneBytesPerRow kIOSurfacePlaneElementWidth kIOSurfacePlaneElementHeight; do
		grep -q "\"$_sym\"" "$_f" || { echo "missing kIOSurface constant $_sym"; return 1; }
	done
	return 0
}
# END_CONTRACT

# 1. source contract of the delivered file
out=$(check_contract "$SRC") || fail "source contract: $out"

# 2. negative control: the old LOAD_CONSTANT(cf, ...) form must make the contract red
sed 's/LOAD_STRUCT(cf,/LOAD_CONSTANT(cf,/g' "$SRC" > "$T/old-form.c"
if out=$(check_contract "$T/old-form.c"); then
	fail "negative control: the old LOAD_CONSTANT(cf, ...) form passed the contract"
else
	echo "negative control red: $out"
fi

# 3. host semantics of dlsym on a structure whose first field is version=0
cat > "$T/cb.c" <<'EOF'
struct cb { int version; int pad; void *retain; };
const struct cb kCFTypeSampleCallBacks = { 0, 0, 0 };
EOF
cat > "$T/dlsym.c" <<'EOF'
#include <dlfcn.h>
#include <stdio.h>
struct cb { int version; int pad; void *retain; };
int main(int argc, char **argv)
{
	void *handle, *address, *old, *now;
	if (argc != 2) return 2;
	handle = dlopen(argv[1], RTLD_NOW);
	if (handle == NULL) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 3; }
	address = dlsym(handle, "kCFTypeSampleCallBacks");
	if (address == NULL) { fprintf(stderr, "dlsym: %s\n", dlerror()); return 4; }
	old = *(void **)address;
	now = address;
	printf("HOST-DLSYM old_missing=%d new_missing=%d version=%d\n",
	       address == NULL || old == NULL, address == NULL, ((struct cb *)address)->version);
	if (old != NULL) return 5;
	if (now == NULL) return 6;
	if (((struct cb *)address)->version != 0) return 7;
	return 0;
}
EOF
if ! "$CC" -shared -fPIC -o "$T/libcb.so" "$T/cb.c" >"$T/cc.log" 2>&1; then
	fail "host cc failed to build the sample .so: $(cat "$T/cc.log")"
elif ! "$CC" -o "$T/dlsym" "$T/dlsym.c" >>"$T/cc.log" 2>&1; then
	fail "host cc failed to build the dlsym probe: $(cat "$T/cc.log")"
elif ! out=$("$T/dlsym" "$T/libcb.so" 2>&1); then
	fail "host dlsym semantics: $out"
else
	echo "$out"
	echo "$out" | grep -q '^HOST-DLSYM old_missing=1 new_missing=0 version=0$' || fail "unexpected host dlsym output: $out"
fi

if [ "$bad" = 0 ]; then
	echo "SURFACE-FRAME-READER-TEST pass"
else
	echo "SURFACE-FRAME-READER-TEST fail"
	exit 1
fi
