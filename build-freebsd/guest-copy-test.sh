#!/bin/sh
# guest-copy-test.sh — host-side check of mldr's guest copy primitive and fault recovery.
# START_GUEST_COPY_TEST_SH
# contract: compile the real guest_copy.c together with tests/host/guest-copy-test.c,
# install a SIGSEGV/SIGBUS handler calling mldr_guest_copy_recover, and print one
# GUEST-COPY-TEST pass|fail line with the case count; exit 0 only on pass.
# GUEST_COPY_SRC overrides the source file for red/green comparison runs.
# END_GUEST_COPY_TEST_SH
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$(cd "${HERE}/.." && pwd)"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH

OUT="$(mktemp -t guest-copy-test.XXXXXX)"
trap 'rm -f "${OUT}"' EXIT INT TERM

COPY_SRC="${GUEST_COPY_SRC:-${SRC}/src/startup/mldr/guest_copy.c}"
CC="${CC:-clang}"
"${CC}" -std=gnu11 -ggdb -O1 -Wall -Wextra -include sys/types.h \
	-I "${SRC}/src/startup/mldr" \
	-o "${OUT}" "${HERE}/../tests/host/guest-copy-test.c" "${COPY_SRC}"
ulimit -c 0
"${OUT}"
