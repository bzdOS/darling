#!/bin/sh
# A broken .defs must fail run_mig with its name; stubs of an earlier run must not survive it.
# Usage: DARLING_BUILD_DIR=<build with a built dtape> sh build-freebsd/dtape-mig-fail-test.sh
#   MIGCOM overrides the migcom binary.
set -u
HERE=$(cd "$(dirname "$0")" && pwd -P)
MIGCOM="${MIGCOM:-${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR or MIGCOM}/dtape/mig-build/migcom}"
[ -x "$MIGCOM" ] || { echo "FAIL no migcom at $MIGCOM"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/dtape-mig-test.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT
CPP_MIGFLAGS="-P"

fn=$(sed -n '/^# START_RUN_MIG$/,/^# END_RUN_MIG$/p' "$HERE/build-dtape.sh")
case "$fn" in *'run_mig()'*) ;; *) echo "FAIL run_mig anchors not found in build-dtape.sh"; exit 1 ;; esac
eval "$fn"

decl='type mach_port_t = MACH_MSG_TYPE_COPY_SEND;'
printf 'subsystem migtest 4000;\n%s\nroutine migtest_ok(port : mach_port_t);\n' "$decl" >"$T/good.defs"
printf 'subsystem migtest 4000;\n%s\nroutine migtest_bad(port : ;\n' "$decl" >"$T/syntax.defs"
printf 'subsystem migtest 4000;\n#include "no-such-file.defs"\n' >"$T/include.defs"

rc=0
# START_CASES
# Contract: "good" must pass; every other case must return non-zero, name its .defs and leave no stub.
if (run_mig "$T/good.defs" "$T" good _server _user) >"$T/out" 2>&1 && [ -s "$T/good_server.c" ]; then
    echo "PASS good.defs"
else
    echo "FAIL good.defs was rejected"; cat "$T/out"; rc=1
fi
for bad in syntax include absent; do
    for f in "${bad}_server.c" "${bad}_user.c" "${bad}.h" "${bad}_server.h"; do
        echo "stub of an earlier run" >"$T/$f"
    done
    (run_mig "$T/$bad.defs" "$T" "$bad" _server _user) >"$T/out" 2>&1
    got=$?
    left=$(cat "$T/${bad}_server.c" "$T/${bad}_user.c" "$T/${bad}.h" "$T/${bad}_server.h" 2>/dev/null |
        grep -c 'stub of an earlier run')
    if [ "$got" -ne 0 ] && grep -q "BUILD-FAIL dtape: mig failed for $T/$bad.defs" "$T/out" && [ "$left" = 0 ]; then
        echo "PASS $bad.defs rc=$got"
    else
        echo "FAIL $bad.defs rc=$got stale_stubs=$left"; cat "$T/out"; rc=1
    fi
done
# END_CASES
exit "$rc"
