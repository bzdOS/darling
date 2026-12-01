#!/bin/sh
# build-s2c-signal-probe.sh - build tests/src/s2c-signal-probe.c into
# tests/s2c-signal-probe-macho: cross-process mach_vm_protect via
# task_for_pid(getppid()) to force the server's S2C interrupt signal
# (LINUX_SIGRTMIN+1 = 66) into a guest thread running user code.
#
# Usage: sh build-freebsd/build-s2c-signal-probe.sh
#   Env: DARLING_SRC_DIR, DARLING_BUILD_DIR, DARLING_OVERLAY. Run it with
#   DARLING_TEST_BINARY=s2c-signal-probe-macho under launch-dynamic (needs root);
#   DARLING_TRAP_LOG=1 in the server environment makes the server print
#   [dserver-sendsignal] lines (the signal number it sends) to the run log.
set -e
SRC="${DARLING_SRC_DIR:?}"
BD="${DARLING_BUILD_DIR:?}"
OD="${DARLING_OVERLAY:?}"
export PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"
OUT="${SRC}/tests/s2c-signal-probe-macho"
SDK_FLAT="${BSD_SDK_FLAT:-${BD}/gui/sdk-flat}"
[ -d "${SDK_FLAT}/usr/include" ] || { echo "FATAL: no flattened SDK at ${SDK_FLAT}" >&2; exit 1; }
BUILD=$(mktemp -d "${BD}/s2c-signal-probe-test.XXXXXX") || { echo "FATAL: mktemp workdir failed" >&2; exit 1; }
cleanup() { rm -rf "$BUILD"; }
trap cleanup EXIT INT TERM HUP
clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
	-I"${SRC}/tests/vendor/fakesdk" -I"${SDK_FLAT}/usr/include" \
	-c "${SRC}/tests/src/s2c-signal-probe.c" -o "${BUILD}/probe.o"
ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 \
	-syslibroot "${OD}" -Z -o "${OUT}" "${BUILD}/probe.o" "${OD}/usr/lib/libSystem.B.dylib"
chmod 755 "${OUT}"
echo "binary: ${OUT}"
