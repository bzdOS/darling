#!/bin/sh
# Host test of what a kqueue channel client may do to darlingserver's event loop: the server's own kqchan.cpp and
# message.cpp, real sockets, no guest. A request the server cannot serve is refused or costs its own channel, never
# the loop.
# usage: sh run.sh [darlingserver source dir] [work dir]
# prints "monitor: OK"; exit 1 a case failed, 2 the test could not be built
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../.." && pwd)
D=${1:-$R/src/external/darlingserver}
if [ -n "$2" ]; then W=$2; else W=$(mktemp -d /tmp/monitor-selftest.XXXXXX) || exit 2; trap 'rm -rf "$W"' EXIT; fi
rm -rf "$W/prefix"
mkdir -p "$W/darlingserver" "$W/prefix" || exit 2
python3 "$D/scripts/generate-rpc-wrappers.py" "$W/darlingserver/rpc.h" "$W/darlingserver/rpc.internal.h" "$W/rpc.c" \
	'<darlingserver/rpc.h>' || exit 2
# the headers ask for the configured header; nothing in it matters here
sed -e 's/@[A-Za-z0-9_]*@//g' -e '/#cmakedefine/d' -e 's/\${[A-Z_]*}//g' "$R/src/include/darling-config.h.in" > "$W/darling-config.h" || exit 2
EPOLL=${EPOLL_SHIM_INCLUDE:-/usr/local/include/libepoll-shim}
# no vptr check: it needs the type information of classes the stand-ins do not build
c++ -std=c++17 -g -O1 -D_GNU_SOURCE -DDARLING_FREEBSD -DLIBSIMPLE_FREEBSD=1 -DDSERVER_SINGLE_THREADED=1 \
	-fsanitize=address,undefined -fno-sanitize=vptr \
	-I"$R/src/startup/compat-includes" -I"$R/src/startup/xlate" -I"$EPOLL" -I"$W" \
	-I"$D/include" -I"$D/internal-include" -I"$D/duct-tape/include" -I"$R/src/libsimple/include" -I"$R/src/startup" \
	-o "$W/monitor" "$H/main.cpp" "$D/src/kqchan.cpp" "$D/src/message.cpp" "$D/src/logging.cpp" "$D/src/utility.cpp" \
	-L/usr/local/lib -lepoll-shim -lpthread || exit 2
"$W/monitor" "$W/prefix"
