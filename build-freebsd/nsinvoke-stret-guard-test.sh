#!/bin/sh
# nsinvoke-stret-guard-test.sh — guard-byte host probe for objc_msgSend_stret
# return-buffer corruption in ___forwarding___ (corefoundation-forwarding).
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$(cd "${HERE}/.." && pwd)"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
CC="${CC:-clang}"
CF="${CF:-${SRC}/src/external/corefoundation}"
HOST="${HOST:-${SRC}/tests/host}"
TMP="$(mktemp -d -t nsinvoke-stret-guard.XXXXXX)"
trap 'rm -rf "${TMP}"' EXIT INT TERM

if grep -q 'START_STRET_RETURN_DECISION' "${CF}/NSForwarding.m"; then
    sed -n '/START_STRET_RETURN_DECISION/,/END_STRET_RETURN_DECISION/p' \
        "${CF}/NSForwarding.m" | grep -v 'START_STRET_RETURN_DECISION\|END_STRET_RETURN_DECISION' \
        > "${TMP}/stret-decision.inc"
fi
if ! grep -q 'START_STRET_RETURN_DECISION' "${TMP}/stret-decision.inc" 2>/dev/null; then
    cat > "${TMP}/stret-decision.inc" <<'EOF'
static int NSForwardingUsesStret(int stret, const NSInvABILayout *abiLayout)
{
    (void)stret;
    return abiLayout->stret;
}
EOF
fi

if ! grep -q 'NSInvocationABILayoutArgsWithStret' "${CF}/NSInvocationABI.h"; then
    cat > "${TMP}/compat.c" <<'EOF'
#include "NSInvocationABI.h"
int NSInvocationABILayoutArgsWithStret(const char *const *types, size_t count,
                                       int stret, NSInvABILayout *out,
                                       char *err, size_t errlen)
{
    (void)stret;
    return NSInvocationABILayoutArgs(types, count, out, err, errlen);
}
EOF
    "${CC}" -I "${CF}" -I "${TMP}" -c "${TMP}/compat.c" -o "${TMP}/compat.o"
    COMPAT="${TMP}/compat.o"
else
    COMPAT=
fi

"${CC}" -I "${CF}" -I "${TMP}" -c "${CF}/NSInvocationABI.c" -o "${TMP}/abi.o"
"${CC}" -I "${CF}" -I "${TMP}" -c "${HOST}/nsinvoke-stret-guard-test.c" -o "${TMP}/test.o"
# shellcheck disable=SC2086
"${CC}" "${TMP}/abi.o" "${TMP}/test.o" ${COMPAT} -o "${TMP}/test"
"${TMP}/test"
