#!/bin/sh
# xlate-table-check.sh - compile and run the consistency check of the host<->guest translation table and
#   of the raw system call mldr makes. build-mldr-only.sh runs it before it compiles anything.
# Output: XLATE-TABLE-CHECK pass|FAIL n=.. bad=.. [..]
D="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
T=$(mktemp -d /tmp/xlate-check.XXXXXX) || exit 2
clang -O2 -I"$D/src/startup/xlate" -I"$D/src/startup/mldr" -o "$T/chk" "$D/build-freebsd/xlate-table-check.c" || { rm -rf "$T"; exit 2; }
"$T/chk"; rc=$?
rm -rf "$T"; exit $rc
