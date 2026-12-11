#!/bin/sh
# Build only mldr-real (darlingserver already built separately).
# Usage: sh build-freebsd/build-mldr-only.sh
#
# Environment:
#   DARLING_BUILD_DIR  — REQUIRED. Where build artefacts go and where every run reads mldr and
#                        darlingserver from. There is deliberately no default: the old default
#                        (/var/darling-build) differed from the directory the runs use, so a rebuild
#                        installed into a place nothing reads and the next run used the old binary.
#   DARLING_SRC_DIR    — root of this repository  (default: directory of this script/..)
set -e
# apply build-freebsd/patches/series to the submodule trees (idempotent; fails the build on conflict)
# START_APPLY_PATCHES
rrd=0
sh "$(dirname "$0")/apply-patches.sh" || rrd=$?
if [ "$rrd" -ne 0 ]; then
	echo "RESTORE-FAIL rc=$rrd"
	exit 1
fi
# END_APPLY_PATCHES

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
# No default for DARLING_BUILD_DIR (see above): refuse to guess an install directory.
: "${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR to the build directory the runs read (e.g. the one holding dserver/mldr-real)}"
BUILD="${DARLING_BUILD_DIR}/dserver"
# Build in /tmp so the freebsd user doesn't need write access to the build dir.
# The resulting binary is then installed to the canonical path with root privileges.
MLDR_TMP_BUILD="/tmp/mldr-build-$$"
MLDR_REAL_BUILD="${BUILD}/mldr-real"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}/src"
DS="${SRC}/external/darlingserver"
# darlingserver RPC wrappers: generated into the build directory, never into the source tree
DRPC="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR (darling.toml [env])}/dserver/generated-rpc"
python3 "${DS}/scripts/generate-rpc-wrappers.py" "${DRPC}/include/darlingserver/rpc.h" \
  "${DRPC}/internal-include/darlingserver/rpc.internal.h" "${DRPC}/src/rpc.c" '"../include/darlingserver/rpc.h"' || exit 1

rm -rf "${MLDR_TMP_BUILD}" && mkdir -p "${MLDR_TMP_BUILD}" && cd "${MLDR_TMP_BUILD}"

cat > CMakeLists.txt << MLDR_EOF
cmake_minimum_required(VERSION 3.13)
project(mldr_real C)

set(CMAKE_C_FLAGS "\${CMAKE_C_FLAGS} -std=gnu11 -ggdb -O2")

set(SRC  ${SRC})
set(DS   ${DS})
set(DRPC ${DRPC})

# Generate darling-config.h (needed by stack.c)
set(CMAKE_INSTALL_PREFIX "/usr/local/darling-overlay")
set(CMAKE_INSTALL_LIBDIR "lib")
set(SUFFIX "")
set(GIT_BRANCH "pr-arm64")
set(GIT_COMMIT_HASH "freebsd-port")
configure_file(
  \${SRC}/include/darling-config.h.in
  \${CMAKE_BINARY_DIR}/darling-config.h
)

# cctools/include MUST come first: mldr/include/mach-o/loader.h is a broken
# 9-level-up symlink that exits the 9p mount boundary → EMSGSIZE on FreeBSD.
include_directories(
  \${SRC}/external/cctools-port/cctools/include
  \${SRC}/startup/mldr/include
  \${SRC}/startup/xlate
  \${SRC}/startup/mldr
  \${SRC}/../build-freebsd/const-schema
  \${DRPC}/include
  \${DS}/include
  \${CMAKE_BINARY_DIR}
)

add_definitions(
  -DDARLING_FREEBSD
  -D_GNU_SOURCE
  -DINSTALL_PREFIX="/usr/local/darling-overlay"
  -DSYSTEM_ROOT="/Volumes/SystemRoot"
  -DLIBEXEC_PATH="/usr/local/darling-overlay/libexec/darling"
  # FreeBSD uses bswap32(), Linux uses __bswap_32() — map for mldr.c SWAP32 macro
  -D__bswap_32=bswap32
)

add_executable(mldr
  \${SRC}/startup/mldr/mldr.c
  \${SRC}/startup/mldr/commpage.c
  \${DRPC}/src/rpc.c
  \${SRC}/startup/mldr/elfcalls/elfcalls.c
  \${SRC}/startup/mldr/elfcalls/threads.c
  \${SRC}/startup/mldr/freebsd_syscall_trap.c
  \${SRC}/startup/mldr/crash_dump.c
  \${SRC}/startup/mldr/process_spawn.c
  \${SRC}/startup/mldr/sigaction_translate.c
  \${SRC}/startup/mldr/linux_siginfo.c
  \${SRC}/startup/mldr/linux_ucontext.c
)

# rpc.c needs dserver_rpc_hooks_* macros defined in dserver-rpc-defs.h.
# Force-include it so it arrives before rpc.c's own #include <darlingserver/rpc-supplement.h>.
target_compile_options(mldr PRIVATE
  -include \${SRC}/startup/mldr/resources/dserver-rpc-defs.h
)

target_link_libraries(mldr PRIVATE -lc -lpthread -lexecinfo -lutil)
MLDR_EOF

cmake .
make -j$(sysctl -n hw.ncpu)
echo "=== Build done, installing to ${MLDR_REAL_BUILD}/mldr ==="
# Install to canonical path (needs root if build dir is root-owned).
# mkdir -p first: without it a missing target directory made install fail for a
# reason that had nothing to do with privileges, while the message below blamed
# permissions.
mkdir -p "${MLDR_REAL_BUILD}" 2>/dev/null \
    || su -m root -c "mkdir -p '${MLDR_REAL_BUILD}'"

if install -m 755 "${MLDR_TMP_BUILD}/mldr" "${MLDR_REAL_BUILD}/mldr" 2>/dev/null; then
    echo "Installed as current user"
elif su -m root -c "install -m 755 '${MLDR_TMP_BUILD}/mldr' '${MLDR_REAL_BUILD}/mldr'"; then
    echo "Installed as root"
else
    # Fatal, not a warning: every consumer runs ${MLDR_REAL_BUILD}/mldr, so a
    # failed install leaves the PREVIOUS binary in place and the next test runs
    # stale code while this script still exits 0. That reads as "the change had
    # no effect" and sends you debugging the source instead of the install.
    echo "FATAL: could not install to ${MLDR_REAL_BUILD}/mldr" >&2
    echo "Freshly built binary is at: ${MLDR_TMP_BUILD}/mldr" >&2
    exit 1
fi
# Sync the installed runtime copy so canon guard compares build==installed (same bits).
INSTALLED_MLDR="${DARLING_INSTALLED_LIBEXEC:-/usr/local/libexec/darling/usr/libexec/darling}/mldr"
if install -m 755 "${MLDR_REAL_BUILD}/mldr" "$INSTALLED_MLDR" 2>/dev/null; then
    echo "Installed mldr to $INSTALLED_MLDR"
elif su -m root -c "install -m 755 '${MLDR_REAL_BUILD}/mldr' '$INSTALLED_MLDR'"; then
    echo "Installed mldr to $INSTALLED_MLDR (root)"
else
    echo "FATAL: could not sync installed mldr to $INSTALLED_MLDR" >&2
    exit 1
fi
ls -lh "${MLDR_REAL_BUILD}/mldr" "$INSTALLED_MLDR"
