#!/bin/sh
# Host test of darlingserver's message class and its send queue: the server's own message.cpp, real unix sockets,
# no guest. A reply whose descriptors were handed on, a message the kernel refuses, a peer that does not read and a
# peer that has gone must cost at most their own messages, never the server. No signal is ignored: the server ignores
# none either.
# usage: sh run.sh [darlingserver source dir] [work dir]
# prints "message: OK"; exit 1 a case failed, 2 the test could not be built
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../.." && pwd)
D=${1:-$R/src/external/darlingserver}
if [ -n "$2" ]; then W=$2; else W=$(mktemp -d /tmp/message-selftest.XXXXXX) || exit 2; trap 'rm -rf "$W"' EXIT; fi
rm -rf "$W/sockets"
mkdir -p "$W/darlingserver" "$W/sockets" || exit 2
python3 "$D/scripts/generate-rpc-wrappers.py" "$W/darlingserver/rpc.h" "$W/darlingserver/rpc.internal.h" "$W/rpc.c" \
	'<darlingserver/rpc.h>' || exit 2
EPOLL=${EPOLL_SHIM_INCLUDE:-/usr/local/include/libepoll-shim}
c++ -std=c++17 -g -O1 -D_GNU_SOURCE -DDARLING_FREEBSD -DLIBSIMPLE_FREEBSD=1 -fsanitize=address,undefined \
	-I"$R/src/startup/compat-includes" -I"$R/src/startup/xlate" -I"$EPOLL" -I"$W" \
	-I"$D/include" -I"$D/internal-include" -I"$D/duct-tape/include" -I"$R/src/libsimple/include" -I"$R/src/startup" \
	-o "$W/message" "$H/main.cpp" "$D/src/message.cpp" -L/usr/local/lib -lepoll-shim -lpthread || exit 2
"$W/message" "$W/sockets"
