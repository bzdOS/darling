#!/bin/sh
# usage: imports-check.sh <macho> <overlay> -- prints MISSING <lib> <symbol>; libSystem hits can be false (two reexport levels)
# imports-check.sh <macho> <overlay>: undefined symbols of <macho> not exported by their library (one reexport level)
B="$1"; O="$2"
# Contract: a private mktemp directory holds the intermediate lists, so a stale file named after
# another process's pid can never be read or overwritten; the trap removes only this run's directory.
# START_IMPORTS_CHECK_SCRATCH
IC_TMP=$(mktemp -d "${TMPDIR:-/tmp}/ic-XXXXXXXX") || exit 1
trap 'rm -rf "$IC_TMP"' EXIT
# END_IMPORTS_CHECK_SCRATCH
llvm-objdump --macho --dylibs-used "$B" | sed -n 's/^[[:space:]]*\(\/[^ ]*\) (.*/\1/p' > "$IC_TMP/libs"
llvm-nm -m -u "$B" | sed -n 's/.*external \([^ ]*\) (from \([^)]*\)).*/\2 \1/p' > "$IC_TMP/und"
while read -r lib; do
  short=$(basename "$lib" | sed 's/\..*//')
  f="$O$lib"; [ -f "$f" ] || { echo "NOLIB $lib"; continue; }
  { llvm-nm -gU "$f"; llvm-objdump --macho --dylibs-used "$f" | grep reexport | sed -n 's/^[[:space:]]*\(\/[^ ]*\) (.*/\1/p' | while read -r r; do llvm-nm -gU "$O$r"; done; } 2>/dev/null | awk '{print $NF}' | sort -u > "$IC_TMP/exp"
  awk -v s="$short" '$1==s{print $2}' "$IC_TMP/und" | sort -u | comm -23 - "$IC_TMP/exp" | sed "s|^|MISSING $short |"
done < "$IC_TMP/libs"
