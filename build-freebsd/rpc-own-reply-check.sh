#!/bin/sh
# Generates the darlingserver RPC client wrappers into a temporary directory and drives them on the host
# through unix datagram sockets (see rpc-own-reply-check.c). RPC_WRAPPER_GENERATOR selects another
# generator. Exit: 0 pass, 1 a case failed, 2 the check could not run.
D="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
S="$D/src/external/darlingserver"
GEN="${RPC_WRAPPER_GENERATOR:-$S/scripts/generate-rpc-wrappers.py}"
T=$(mktemp -d /tmp/rpc-check.XXXXXX) || exit 2
python3 "$GEN" "$T/rpc.h" "$T/rpc.internal.h" "$T/rpc.c" '"rpc.h"' || { rm -rf "$T"; exit 2; }
${CC:-clang} -O1 -I"$T" -I"$S/include" -o "$T/chk" "$D/build-freebsd/rpc-own-reply-check.c" || { rm -rf "$T"; exit 2; }
"$T/chk" "$T"
rc=$?
rm -rf "$T"
exit $rc
