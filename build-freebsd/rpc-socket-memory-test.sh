#!/bin/sh
# rpc-socket-memory-test.sh - host gate for the in-memory loader RPC socket directory.
#
# Compiles a small harness around the shared loader/launcher header and checks:
#   1. the directory selection rules: tmpfs mounted at the in-memory dir; the dir exists but is
#      another filesystem; the dir is missing (statfs ENOENT);
#   2. the socket name built for each case (<chosen-dir>/darling-mldr-<pid>-<fd>).
# Self-contained: no guest, no root, no real mount. The statfs facts are injected into the pure
# pick function, so the three cases are deterministic. The expected names are built from the same
# header macros, so no fixed /tmp path is written by this script.
# Verdict: RPC-SOCKET-MEMORY-TEST pass ...; exit 0 on pass.
D=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$D/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/rpc-sock-mem.XXXXXX") || { echo "RPC-SOCKET-MEMORY-TEST FAIL mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT INT TERM

cat > "$T/h.c" <<'EOF'
#include <stdio.h>
#include <string.h>
#include <darling/rpc_socket_dir.h>

static int fails;

static void eq_str(const char* got, const char* want, const char* what) {
    if (strcmp(got, want) != 0) {
        printf("FAIL %s: got '%s' want '%s'\n", what, got, want);
        fails++;
    }
}

int main(void) {
    const char* dir;
    char name[160];

    /* 1: a tmpfs mounted exactly at the in-memory directory -> use it. */
    dir = darling_rpc_socket_pick_dir(1, "tmpfs", DARLING_RPC_SOCKET_DIR);
    eq_str(dir, DARLING_RPC_SOCKET_DIR, "tmpfs dir");
    darling_rpc_socket_name_at(name, sizeof(name), dir, 100, 4);
    eq_str(name, DARLING_RPC_SOCKET_DIR "/" DARLING_RPC_SOCKET_NAME_PREFIX "100-4", "tmpfs name");

    /* 2: the directory exists but sits on another filesystem -> legacy /tmp. */
    dir = darling_rpc_socket_pick_dir(1, "ufs", "/");
    eq_str(dir, DARLING_RPC_SOCKET_FALLBACK_DIR, "non-tmpfs dir");
    darling_rpc_socket_name_at(name, sizeof(name), dir, 100, 4);
    eq_str(name, DARLING_RPC_SOCKET_FALLBACK_DIR "/" DARLING_RPC_SOCKET_NAME_PREFIX "100-4", "non-tmpfs name");

    /* 3: the directory is missing (statfs ENOENT: no fstype/mntonname) -> legacy /tmp. */
    dir = darling_rpc_socket_pick_dir(0, NULL, NULL);
    eq_str(dir, DARLING_RPC_SOCKET_FALLBACK_DIR, "missing dir");
    darling_rpc_socket_name_at(name, sizeof(name), dir, 100, 4);
    eq_str(name, DARLING_RPC_SOCKET_FALLBACK_DIR "/" DARLING_RPC_SOCKET_NAME_PREFIX "100-4", "missing name");

    if (fails != 0) {
        printf("RPC-SOCKET-MEMORY-TEST FAIL cases=%d\n", fails);
        return 1;
    }
    printf("RPC-SOCKET-MEMORY-TEST pass tmpfs/non-tmpfs/missing dirs and built names\n");
    return 0;
}
EOF

cc -I"$ROOT/src/include" -o "$T/h" "$T/h.c" || { echo "RPC-SOCKET-MEMORY-TEST FAIL compile"; exit 1; }
"$T/h"; rc=$?
if [ "$rc" != 0 ]; then
    echo "RPC-SOCKET-MEMORY-TEST FAIL harness rc=$rc"
    exit 1
fi
echo "RPC-SOCKET-MEMORY-TEST pass"
exit 0
