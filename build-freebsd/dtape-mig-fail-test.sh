#!/bin/sh
# A broken .defs must fail run_mig with its name; stubs of an earlier run must not survive it. The stubs of a good one
# fill in every field of an out-of-line descriptor.
# Usage: sh build-freebsd/dtape-mig-fail-test.sh
#   MIGCOM overrides the migcom binary (default: the one build-mig.sh installs in the tree).
set -u
HERE=$(cd "$(dirname "$0")" && pwd -P)
MIGCOM="${MIGCOM:-$HERE/../build-host-tools/migcom/migcom}"
[ -x "$MIGCOM" ] || { echo "FAIL no migcom at $MIGCOM"; exit 1; }
T=$(mktemp -d "${TMPDIR:-/tmp}/dtape-mig-test.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT
CPP_MIGFLAGS="-P"

fn=$(sed -n '/^# START_RUN_MIG$/,/^# END_RUN_MIG$/p' "$HERE/build-dtape.sh")
case "$fn" in *'run_mig()'*) ;; *) echo "FAIL run_mig anchors not found in build-dtape.sh"; exit 1 ;; esac
eval "$fn"

decl='type mach_port_t = MACH_MSG_TYPE_COPY_SEND;'
printf 'subsystem migtest 4000;\n%s\nroutine migtest_ok(port : mach_port_t);\n' "$decl" >"$T/good.defs"
cat >"$T/descriptors.defs" <<EOF
subsystem migtest 4000;
$decl
type ports_t = ^array[] of mach_port_t;
type bytes_t = ^array[] of MACH_MSG_TYPE_BYTE;
type packs_t = array[*:4] of ports_t;
routine migtest_ool(port : mach_port_t; inports : ports_t; inbytes : bytes_t; inpacks : packs_t;
    out outports : ports_t; out outbytes : bytes_t);
EOF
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
# Contract: a stub sets the copy field of each out-of-line descriptor it sends. Left at 0 it is no copy option for
# an array of ports, and the kernel answers MACH_SEND_INVALID_TYPE.
if (run_mig "$T/descriptors.defs" "$T" descriptors _server _user) >"$T/out" 2>&1; then
    n=$(cat "$T/descriptors_user.c" "$T/descriptors_server.c" | grep -cE 'type = MACH_MSG_OOL(_PORTS)?_DESCRIPTOR;')
    bare=$(for f in user server; do
        awk -v f="$f" '
            /type = MACH_MSG_OOL(_PORTS)?_DESCRIPTOR;/ { d = $1; sub(/type$/, "", d); typed[d] = 1 }
            $2 == "=" && $1 ~ /copy$/ { d = $1; sub(/copy$/, "", d); copied[d] = 1 }
            END { for (d in typed) if (!(d in copied)) print f ":" d }' "$T/descriptors_$f.c"
    done)
    if [ "$n" -ge 5 ] && [ -z "$bare" ]; then
        echo "PASS descriptors.defs descriptors=$n"
    else
        echo "FAIL descriptors.defs descriptors=$n, no copy option in:" $bare; rc=1
    fi
else
    echo "FAIL descriptors.defs was rejected"; cat "$T/out"; rc=1
fi
# END_CASES
if [ "$rc" = 0 ]; then echo "DTAPE-MIG-VERDICT pass"; else echo "DTAPE-MIG-VERDICT fail"; fi
exit "$rc"
