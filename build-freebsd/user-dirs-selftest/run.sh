#!/bin/sh
# Host test of where darlingserver leads the guest's user directories: the server's own user-dirs.cpp on a temporary
# directory, no guest. The lines of user-dirs.dirs which count and which do not, and what becomes of an entry which is
# missing, a link, an empty or a used directory.
# usage: sh run.sh [darlingserver source dir] [work dir]
# prints "user-dirs: OK"; exit 1 a case failed, 2 the test could not be built
H=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$H/../.." && pwd)
D=${1:-$R/src/external/darlingserver}
if [ -n "$2" ]; then W=$2; else W=$(mktemp -d /tmp/user-dirs-selftest.XXXXXX) || exit 2; trap 'rm -rf "$W"' EXIT; fi
mkdir -p "$W" || exit 2
c++ -std=c++17 -g -O1 -fsanitize=address,undefined -I"$D/src" \
	-o "$W/user-dirs" "$H/main.cpp" "$D/src/user-dirs.cpp" || exit 2
"$W/user-dirs"
