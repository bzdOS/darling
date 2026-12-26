#!/bin/sh
# nsinvoke-args-test.sh — host table check of the System V AMD64 ABI classification
# used by forwarding (NSInvocationABI.c, NSInvoke-x86.S, CFForwardingPrep.S).
# START_NSINVOKE_ARGS_TEST_SH
# contract: compile the real ABI C source and asm sources on the host, run the
# case table in both the old frame layout (guard must be red) and the new one
# (every case must be green); print NSINVOKE-ARGS-TEST pass|fail and exit 0 only on pass.
# END_NSINVOKE_ARGS_TEST_SH
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
SRC="$(cd "${HERE}/.." && pwd)"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH

TMP="$(mktemp -d -t nsinvoke-args-test.XXXXXX)"
trap 'rm -rf "${TMP}"' EXIT INT TERM

CC="${CC:-clang}"
CF="${SRC}/src/external/corefoundation"
HOST="${HERE}/../tests/host"
[ -f "${CF}/NSInvocationABI.c" ] || { echo "NSINVOKE-ARGS-TEST fail no-abi-source"; exit 1; }

sed 's/^\.section __TEXT,__text,regular,pure_instructions/.text/' \
    "${CF}/CFForwardingPrep.S" > "${TMP}/CFForwardingPrep.S"

"${CC}" -c "${CF}/NSInvocationABI.c" -o "${TMP}/abi.o"
"${CC}" -c -x assembler-with-cpp "${CF}/NSInvoke-x86.S" -o "${TMP}/NSInvoke-x86.o"
"${CC}" -c -x assembler-with-cpp "${TMP}/CFForwardingPrep.S" -o "${TMP}/CFForwardingPrep.o"
"${CC}" -c "${HOST}/nsinvoke-args-asm.S" -o "${TMP}/asm.o"
"${CC}" -I "${CF}" -x objective-c -c "${HOST}/nsinvoke-args-test.c" -o "${TMP}/test.o"
"${CC}" "${TMP}/abi.o" "${TMP}/NSInvoke-x86.o" "${TMP}/CFForwardingPrep.o" \
    "${TMP}/asm.o" "${TMP}/test.o" -o "${TMP}/test"

awk '
/^  callq \*%r10/ {
    print
    print "  movq -16(%rbp), %rsi # old return block"
    print "  movq -24(%rbp), %rcx"
    print "  cmpb $0x44, %cl"
    print "  je Lold_ld"
    print "  movapd %xmm1, 32(%rsi)"
    print "  movapd %xmm0, 16(%rsi)"
    print "  movq %rdx, 8(%rsi)"
    print "  movq %rax, (%rsi)"
    print "  jmp Ldone"
    print "Lold_ld:"
    print "  fstpt (%rsi)"
    skipping = 1
    next
}
skipping && /^Ldone:/ { skipping = 0 }
!skipping { print }
' "${CF}/NSInvoke-x86.S" > "${TMP}/old-NSInvoke-x86.S"
"${CC}" -c -x assembler-with-cpp "${TMP}/old-NSInvoke-x86.S" -o "${TMP}/old-NSInvoke-x86.o"
"${CC}" -DOLD_ABI -I "${CF}" -x objective-c -c "${HOST}/nsinvoke-args-test.c" -o "${TMP}/old-test.o"
"${CC}" "${TMP}/abi.o" "${TMP}/old-NSInvoke-x86.o" "${TMP}/CFForwardingPrep.o" \
    "${TMP}/asm.o" "${TMP}/old-test.o" -o "${TMP}/old-test"

ulimit -c 0
"${TMP}/old-test" > "${TMP}/old.log" || true
grep '^ABI-FAIL' "${TMP}/old.log" | sed 's/^/OLD-LAYOUT-RED /' || true
grep -q '^ABI-FAIL' "${TMP}/old.log" || { echo "NSINVOKE-ARGS-TEST fail old layout did not go red"; exit 1; }

mkdir -p "${TMP}/nogp"
sed '/if (out->stret)/d; /a.gp = 1;/d' "${CF}/NSInvocationABI.c" > "${TMP}/nogp/NSInvocationABI.c"
"${CC}" -I "${CF}" -c "${TMP}/nogp/NSInvocationABI.c" -o "${TMP}/nogp-abi.o"
"${CC}" "${TMP}/nogp-abi.o" "${TMP}/NSInvoke-x86.o" "${TMP}/CFForwardingPrep.o" \
    "${TMP}/asm.o" "${TMP}/test.o" -o "${TMP}/nogp-test"
"${TMP}/nogp-test" > "${TMP}/nogp.log" || true
sed 's/^/NO-STRET-GP /' "${TMP}/nogp.log"
grep -q '^ABI-FAIL ret-A4-stret-6int' "${TMP}/nogp.log" || { echo "NSINVOKE-ARGS-TEST fail stret GP guard did not go red"; exit 1; }

"${CC}" -m32 -DNSINV_ABI_FORCE_STACK_LAYOUT -I "${CF}" -c "${CF}/NSInvocationABI.c" -o "${TMP}/abi-i386.o"
"${CC}" -m32 -I "${CF}" "${HOST}/nsinvoke-i386-layout.c" "${TMP}/abi-i386.o" -o "${TMP}/i386-layout"
"${TMP}/i386-layout"

"${TMP}/test"
echo "NSINVOKE-ARGS-TEST pass"
