#!/bin/sh
# Generates the darlingserver RPC wrappers into a temporary directory and drives them on the host: the client
# wrappers through unix datagram sockets (rpc-own-reply-check.c), the server class that returns the frame token
# with stand-ins for the server (rpc-own-reply-server-check.cpp). RPC_WRAPPER_GENERATOR selects another
# generator. Exit: 0 pass, 1 a case failed, 2 the check could not run.
D="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
S="$D/src/external/darlingserver"
GEN="${RPC_WRAPPER_GENERATOR:-$S/scripts/generate-rpc-wrappers.py}"
T=$(mktemp -d /tmp/rpc-check.XXXXXX) || exit 2
trap 'rm -rf "$T"' EXIT
python3 "$GEN" "$T/rpc.h" "$T/rpc.internal.h" "$T/rpc.c" '"rpc.h"' || exit 2
${CC:-clang} -O1 -I"$T" -I"$S/include" -o "$T/chk-client" "$D/build-freebsd/rpc-own-reply-check.c" || exit 2
# the InterruptEnter class, out of the macro that holds all server classes
awk '/^\tclass Call::InterruptEnter:/ { take = 1 } take { line = $0; sub(/ *\\$/, "", line); print line } take && /^\t}; \\$/ { exit }' \
	"$T/rpc.internal.h" > "$T/interrupt_enter.inc"
[ -s "$T/interrupt_enter.inc" ] || exit 2
${CXX:-clang++} -std=c++17 -O1 -I"$T" -I"$S/include" -o "$T/chk-server" "$D/build-freebsd/rpc-own-reply-server-check.cpp" || exit 2
rc=0
"$T/chk-client" "$T" || rc=1
"$T/chk-server" "$T" || rc=1
exit $rc
