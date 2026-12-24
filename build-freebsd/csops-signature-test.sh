#!/bin/sh
# csops-signature-test.sh — host-side check of the Mach-O code signature reader.
# START_CSOPS_SIGNATURE_TEST_SH
# contract: compile csops_signature.c together with tests/host/csops-signature-test.c
# with address and undefined-behavior sanitizers, and print one
# CSOPS-SIGNATURE-TEST pass|fail line with the case count; exit 0 only on pass.
# CSOPS_SIGNATURE_DIR names a directory with another csops_signature.c, and its header if that differs too.
# END_CSOPS_SIGNATURE_TEST_SH
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$(cd "${HERE}/.." && pwd)"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH

TMP="$(mktemp -d -t csops-signature-test.XXXXXX)"
trap 'rm -rf "${TMP}"' EXIT INT TERM

EMULATION="${SRC}/src/external/xnu/darling/src/libsystem_kernel/emulation"
MISC=xnu_syscall/bsd/impl/misc
DIR="${CSOPS_SIGNATURE_DIR:-${EMULATION}/src/${MISC}}"
HEADER="${DIR}/csops_signature.h"
[ -f "${HEADER}" ] || HEADER="${EMULATION}/include/${MISC}/csops_signature.h"
mkdir -p "${TMP}/inc/darling/emulation/${MISC}"
ln -s "${HEADER}" "${TMP}/inc/darling/emulation/${MISC}/csops_signature.h"
CC="${CC:-clang}"
"${CC}" -std=gnu11 -ggdb -O1 -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I "${TMP}/inc" \
	-o "${TMP}/csops-signature-test" "${HERE}/../tests/host/csops-signature-test.c" "${DIR}/csops_signature.c"
ulimit -c 0
"${TMP}/csops-signature-test"
