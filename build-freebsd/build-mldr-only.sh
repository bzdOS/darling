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
#
# The build records itself (guest-images.sh, row build:dserver/mldr-real/mldr of guest-image-list.txt), so
# guest-images.sh --check fails once a source changes. A new source directory needs a place in that row.
set -e
# nothing of this build is root's (tree-owner.sh)
. "$(dirname "$0")/tree-owner.sh"
use_tree_owner "$0" "$@"
# Slot builds and the canon share one install lock (.install-canon.lock); the
# helper resolves the canon's path from the committed canonical build root.
. "$(dirname "$0")/install-under-canon-lock.sh"
# submodule trees = recorded commits + patches/series (a tree already in that state is not touched)
python3 "$(dirname "$0")/submodule-sync.py" || exit 1
# the constants mldr translates and the registers its system calls leave behind: wrong ones compile and lie at run time
sh "$(dirname "$0")/xlate-table-check.sh" || exit 1

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
# No default for DARLING_BUILD_DIR (see above): refuse to guess an install directory.
: "${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR to the build directory the runs read (e.g. the one holding dserver/mldr-real)}"
BUILD="${DARLING_BUILD_DIR}/dserver"
# Built in /tmp, then installed by install_canon_locked, which takes root only where this user may not write.
MLDR_TMP_BUILD=$(mktemp -d "${TMPDIR:-/tmp}/mldr-build.XXXXXXXX") || exit 1
MLDR_REAL_BUILD="${BUILD}/mldr-real"
SRC="${DARLING_SRC_DIR:-${SCRIPT_DIR}}/src"
DS="${SRC}/external/darlingserver"
# darlingserver RPC wrappers: generated into the build directory, never into the source tree
DRPC="${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR (darling.toml [env])}/dserver/generated-rpc"
# START_MLDR_INPUTS
# The fingerprint is taken before anything is read: a source changed while this runs shows as stale later.
IMAGES="${SCRIPT_DIR}/build-freebsd/guest-images.sh"
IMAGE=build:dserver/mldr-real/mldr
export DARLING_SRC_DIR="${DARLING_SRC_DIR:-${SCRIPT_DIR}}"
INPUTS=$(sh "$IMAGES" --inputs "$IMAGE") || { echo "$INPUTS"; exit 1; }
# END_MLDR_INPUTS
python3 "${DS}/scripts/generate-rpc-wrappers.py" "${DRPC}/include/darlingserver/rpc.h" \
  "${DRPC}/internal-include/darlingserver/rpc.internal.h" "${DRPC}/src/rpc.c" '"../include/darlingserver/rpc.h"' || exit 1

# START_MLDR_SCRATCH
# mktemp -d already made a private directory; never rm -rf a path derived from $$
# removed after a successful build; after a failed one it is what there is to read
trap '_rc=$?
if [ "$_rc" -eq 0 ]; then
	rm -rf "$MLDR_TMP_BUILD" || echo "build-mldr-only: could not remove $MLDR_TMP_BUILD" >&2
else
	echo "build-mldr-only: failed (rc=$_rc), build directory kept: $MLDR_TMP_BUILD" >&2
fi' EXIT
# END_MLDR_SCRATCH
cd "${MLDR_TMP_BUILD}"

cat > CMakeLists.txt << MLDR_EOF
cmake_minimum_required(VERSION 3.13)
project(mldr_real C)

# a call to an undeclared function returns int to the compiler: a returned pointer would lose its upper half.
# The scratch directory has a random name: without the map it goes into the debug data, and one source gives other
# bytes at every build, so a gate that compares files never knows a tree it has already seen.
set(CMAKE_C_FLAGS "\${CMAKE_C_FLAGS} -std=gnu11 -ggdb -O2 -Werror=implicit-function-declaration -ffile-prefix-map=${MLDR_TMP_BUILD}=/mldr-build")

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
  \${SRC}/startup/mldr/guest_copy.c
  \${SRC}/startup/mldr/crash_dump.c
  \${SRC}/startup/mldr/sigaction_translate.c
  \${SRC}/startup/mldr/linux_siginfo.c
  \${SRC}/startup/mldr/linux_ucontext.c
)

# rpc.c needs dserver_rpc_hooks_* macros defined in dserver-rpc-defs.h.
# Force-include it so it arrives before rpc.c's own #include <darlingserver/rpc-supplement.h>.
# An undeclared function is an error: it gets an int result and unchecked arguments, and a renamed helper shows up
# only at link time.
target_compile_options(mldr PRIVATE
  -Werror=implicit-function-declaration
  -include \${SRC}/startup/mldr/resources/dserver-rpc-defs.h
)

target_link_libraries(mldr PRIVATE -lc -lpthread -lexecinfo -lutil)
MLDR_EOF

cmake .
make -j$(sysctl -n hw.ncpu)
# a file the compiler read that the row does not name would never make mldr stale: stop before installing
sh "$IMAGES" --covered-deps "$IMAGE" "$MLDR_TMP_BUILD" || exit 1
echo "=== Build done, installing to ${MLDR_REAL_BUILD}/mldr ==="
# Install to canonical path (needs root if build dir is root-owned). The
# directory creation and both install branches are inside the one canon lock.
# START_MLDR_INSTALL
if ! install_canon_locked "${MLDR_TMP_BUILD}/mldr" "${MLDR_REAL_BUILD}/mldr"; then
    # Fatal, not a warning: every consumer runs ${MLDR_REAL_BUILD}/mldr, so a
    # failed install leaves the PREVIOUS binary in place and the next test runs
    # stale code while this script still exits 0. That reads as "the change had
    # no effect" and sends you debugging the source instead of the install.
    echo "Freshly built binary is at: ${MLDR_TMP_BUILD}/mldr" >&2
    exit 1
fi
# END_MLDR_INSTALL
# Sync the installed runtime copy so canon guard compares build==installed (same bits).
INSTALLED_MLDR="${DARLING_INSTALLED_LIBEXEC:-/usr/local/libexec/darling/usr/libexec/darling}/mldr"
# START_MLDR_INSTALLED_SYNC
install_canon_locked "${MLDR_REAL_BUILD}/mldr" "$INSTALLED_MLDR" || exit 1
echo "Installed mldr to $INSTALLED_MLDR"
# END_MLDR_INSTALLED_SYNC
# recorded last: a build that could not install both copies must not pass the check
sh "$IMAGES" --record "$IMAGE" "$INPUTS" || exit 1
ls -lh "${MLDR_REAL_BUILD}/mldr" "$INSTALLED_MLDR"
