#!/bin/sh
# Host test of the shared-memory lifetime code of darlingserver: the functions are cut out of its sources and run
# against real shared memory objects. No guest is needed.
# usage: sh run.sh [darlingserver source dir] [work dir]
# The tree under test is DARLING_SRC_DIR, or the one this script lies in.
# prints "lifetime: OK" and "bytes: OK"; a non-zero exit is a failure
set -e
D=${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/../.." && pwd)}
H=$D/build-freebsd/shared-memory-selftest
T=${1:-$D/src/external/darlingserver}
if [ -n "$2" ]; then W=$2; else W=$(mktemp -d /tmp/shared-memory-selftest.XXXXXX); trap 'rm -rf "$W"' EXIT; fi
M=$T/duct-tape/src/memory.c
# without no-recover an undefined behaviour report leaves the exit status at zero
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
{
	cat "$H/lifetime-stubs.h"
	sed -n '/^typedef struct dtape_map_shared_descriptor {/,/^} dtape_map_shared_descriptor_t;/p' "$T/duct-tape/internal-include/darlingserver/duct-tape/memory.h"
	grep -E '^static (dtape_mutex_t dtape_shared_descriptor_lock|TAILQ_HEAD)' "$M"
	sed -n '/START_SHARED_DESCRIPTOR_LIFETIME/,/END_SHARED_DESCRIPTOR_LIFETIME/p' "$M"
	cat "$H/lifetime-main.c"
} > "$W/lifetime.c"
cc -std=gnu11 -g -O1 $SAN -o "$W/lifetime" "$W/lifetime.c" "$T/duct-tape/src/freebsd_compat.c" -D_WITH_GETLINE
{
	cat "$H/bytes-stubs.hpp"
	sed -n -e '/START_HOST_VM_MAP/,/END_HOST_VM_MAP/p' -e '/START_SHARED_MEMORY_BYTES/,/END_SHARED_MEMORY_BYTES/p' "$T/src/process.cpp"
	cat "$H/bytes-main.cpp"
} > "$W/bytes.cpp"
c++ -std=c++17 -g -O1 -DDARLING_FREEBSD $SAN -o "$W/bytes" "$W/bytes.cpp" -lutil
"$W/lifetime"
"$W/bytes"
