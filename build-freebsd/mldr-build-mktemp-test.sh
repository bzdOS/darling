#!/bin/sh
# mldr-build-mktemp-test.sh - host-only check that scratch paths come from mktemp and a stale
# directory or file named after another process's pid cannot stop or capture a build, and that the random name of the
# scratch directory does not get into what is built. No guest, no real build.
# Prints one line: MLDR-BUILD-MKTEMP-TEST pass|fail   exit 0 on pass.
# START_MLDR_MKTEMP_TEST
# Contract: every scratch path in build-mldr-only.sh and imports-check.sh is created privately for
# this run; a foreign unwritable path named after this shell's pid is never reused, the EXIT trap
# removes only its own directory, and stubbed compiler steps run inside the private directory.
D=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/mldr-mktemp-test.XXXXXX") || { echo "MLDR-BUILD-MKTEMP-TEST fail mktemp"; exit 1; }
trap 'chmod -R u+rwX "$T" 2>/dev/null; rm -rf "$T"' EXIT
v=pass; bad() { v=fail; echo "  $*"; }
mkdir -p "$T/tmp" "$T/bin" "$T/overlay/usr/lib"
export TMPDIR="$T/tmp"

cat >"$T/bin/cmake" <<'EOF'
#!/bin/sh
echo "cmake stub: $(pwd)"
EOF
cat >"$T/bin/make" <<'EOF'
#!/bin/sh
printf 'stub mldr\n' > mldr
EOF
cat >"$T/bin/llvm-objdump" <<'EOF'
#!/bin/sh
echo "/usr/lib/libSystem.B.dylib (compatibility version 1.0.0)"
EOF
cat >"$T/bin/llvm-nm" <<'EOF'
#!/bin/sh
:
EOF
chmod +x "$T/bin/cmake" "$T/bin/make" "$T/bin/llvm-objdump" "$T/bin/llvm-nm"
PATH="$T/bin:$PATH"; export PATH

# a foreign run left an unwritable scratch directory under this shell's pid
mkdir -p "$T/tmp/mldr-build-$$"
echo foreign >"$T/tmp/mldr-build-$$/leftover"
chmod 000 "$T/tmp/mldr-build-$$"

grep '^MLDR_TMP_BUILD=' "$D/build-mldr-only.sh" >"$T/assign.sh" || :
[ -s "$T/assign.sh" ] || bad "no MLDR_TMP_BUILD assignment"
grep -q 'mktemp -d' "$T/assign.sh" || bad "MLDR_TMP_BUILD must come from mktemp -d"
if grep -q '^rm -rf "\${MLDR_TMP_BUILD}"$' "$D/build-mldr-only.sh"; then
  sed -n '/^rm -rf "\${MLDR_TMP_BUILD}"$/,/^# *END_MLDR_SCRATCH$/p' "$D/build-mldr-only.sh" >"$T/scratch.sh"
else
  sed -n '/^# *START_MLDR_SCRATCH$/,/^# *END_MLDR_SCRATCH$/p' "$D/build-mldr-only.sh" >"$T/scratch.sh"
fi

(
  set -e
  . "$T/assign.sh"
  . "$T/scratch.sh"
  cd "$MLDR_TMP_BUILD"
  cmake .
  make -j2
  [ -f mldr ]
  echo "used=$MLDR_TMP_BUILD" >"$T/used"
) >"$T/run.out" 2>&1
_rc=$?
[ "$_rc" -eq 0 ] || bad "foreign scratch stopped the build: $(tail -n 2 "$T/run.out" | tr '\n' '|')"
chmod 700 "$T/tmp/mldr-build-$$" 2>/dev/null || :
[ -f "$T/tmp/mldr-build-$$/leftover" ] || bad "foreign scratch was touched"
_used=$(sed -n 's/^used=//p' "$T/used" 2>/dev/null)
[ -n "$_used" ] && [ "$_used" != "$T/tmp/mldr-build-$$" ] || bad "build did not use a private directory"
[ ! -d "$_used" ] || bad "success trap did not remove its own directory"
rm -rf "$T/tmp/mldr-build-$$"

# a failed build keeps its own scratch directory for inspection
(
  set -e
  . "$T/assign.sh"
  . "$T/scratch.sh"
  echo "used=$MLDR_TMP_BUILD" >"$T/failused"
  exit 1
) >"$T/fail.out" 2>&1 || :
_failused=$(sed -n 's/^used=//p' "$T/failused" 2>/dev/null)
[ -d "$_failused" ] || bad "failed build's scratch directory was removed"
rm -rf "$_failused"

# the flags of the build, taken from the script, give the same object in two scratch directories
sed -n '/^cat > CMakeLists.txt << MLDR_EOF$/,/^MLDR_EOF$/p' "$D/build-mldr-only.sh" >"$T/lists.sh"
for _n in 1 2; do
  (
    set -e
    . "$T/assign.sh"
    cd "$MLDR_TMP_BUILD"
    SRC=/src DS=/ds DRPC=/drpc
    . "$T/lists.sh"
    _flags=$(sed -n 's/^set(CMAKE_C_FLAGS ".*CMAKE_C_FLAGS} \(.*\)")$/\1/p' CMakeLists.txt)
    [ -n "$_flags" ]
    echo 'int main(void) { return 0; }' >a.c
    cc $_flags -c a.c -o "$T/same$_n.o"
    rm -rf "$MLDR_TMP_BUILD"
  ) >"$T/same.out" 2>&1 || bad "the flags of the build do not compile: $(tail -n 2 "$T/same.out" | tr '\n' '|')"
done
cmp -s "$T/same1.o" "$T/same2.o" || bad "two scratch directories give two different objects of one source"

# foreign read-only files named after the child process's pid must not stop imports-check.sh
_i=1
while [ "$_i" -le 40 ]; do
  for _suf in libs und exp; do
    _f="$T/tmp/ic-$(($$+_i)).$_suf"
    echo foreign >"$_f" 2>/dev/null || :
    chmod 444 "$_f" 2>/dev/null || :
  done
  _i=$((_i+1))
done
grep -q 'mktemp -d' "$D/imports-check.sh" || bad "imports-check.sh must use mktemp -d"
printf 'stub macho\n' >"$T/a.macho"
printf 'stub lib\n' >"$T/overlay/usr/lib/libSystem.B.dylib"
sh "$D/imports-check.sh" "$T/a.macho" "$T/overlay" >"$T/ic.out" 2>"$T/ic.err"
_icrc=$?
[ "$_icrc" -eq 0 ] || bad "imports-check failed beside foreign files: $(tail -n 2 "$T/ic.err" | tr '\n' '|')"
[ ! -s "$T/ic.out" ] || bad "imports-check wrote unexpected output: $(tail -n 2 "$T/ic.out" | tr '\n' '|')"
[ "$(find "$T/tmp" -maxdepth 1 -type d -name 'ic-*' | wc -l | tr -d ' ')" = 0 ] || bad "imports-check left its temp directory"

[ "$v" = pass ] || { echo "MLDR-BUILD-MKTEMP-TEST $v"; exit 1; }
echo "MLDR-BUILD-MKTEMP-TEST pass"
# END_MLDR_MKTEMP_TEST
