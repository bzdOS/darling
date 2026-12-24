#!/bin/sh
# START_AI_HEADER
# MODULE: build-freebsd/cpu-times-check.sh
# PURPOSE: host check of the CPU time darlingserver tells of tasks and threads: user and system time add up to the
#         time spent and neither goes back. No guest.
# INTENT: the server's own code is compiled, cut out by its anchors, over a model of the host (cpu-times-check.cpp).
# DEPENDENCIES: cpu-times-check.cpp; internal-include/darlingserver/process.hpp and src/process.cpp of darlingserver.
# PUBLIC_API: cpu-times-check.sh   Env: DARLING_SRC_DIR, CPU_TIMES_SERVER_SOURCES (another darlingserver tree), CXX.
#         One last line CPU-TIMES-CHECK pass|FAIL. Exit: 0 pass, 1 a rule is broken, 2 the check could not run.
# END_AI_HEADER
HERE=$(cd "$(dirname "$0")" && pwd -P)
D="${DARLING_SRC_DIR:-$HERE/..}"
S="${CPU_TIMES_SERVER_SOURCES:-$D/src/external/darlingserver}"
T=$(mktemp -d "${TMPDIR:-/tmp}/cpu-times.XXXXXX") || exit 2
trap 'rm -rf "$T"' EXIT
block() { awk "/START_$1([^A-Z_]|\$)/ { take = 1 } take { print } take && /END_$1([^A-Z_]|\$)/ { exit }" "$2"; }
block PROCESS_CPU_USAGE_TYPES "$S/internal-include/darlingserver/process.hpp" > "$T/types.inc"
block PROCESS_CPU_TIMES_KEPT "$S/internal-include/darlingserver/process.hpp" > "$T/kept.inc"
block PROCESS_CPU_USAGE "$S/src/process.cpp" > "$T/usage.inc"
for part in types kept usage; do
	[ -s "$T/$part.inc" ] || { echo "CPU-TIMES-CHECK FAIL no block $part in $S"; exit 2; }
done
${CXX:-clang++} -std=c++17 -O1 -DDARLING_FREEBSD -I"$T" -I"$S/internal-include" -o "$T/check" "$HERE/cpu-times-check.cpp" || exit 2
"$T/check"
