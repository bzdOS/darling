#!/bin/sh
# build-gui-md5-guard-test.sh - fixtures for appkit-md5-guard.sh (no build, no repo mutation).
# Checks: gitlink changed + md5 unchanged -> loud FATAL; gitlink changed + md5 changed -> pass;
# gitlink unchanged + md5 unchanged -> pass (honest skip); source HEAD drift -> loud FATAL.
# Prints BUILD-GUI-MD5-GUARD-TEST pass|fail; exit 0 only on the green path.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
GUARD="${HERE}/appkit-md5-guard.sh"
T=$(mktemp -d)
trap 'rm -rf "${T}"' EXIT INT TERM
fail() { echo "BUILD-GUI-MD5-GUARD-TEST fail: $1" >&2; exit 1; }

md5_of() {
	if command -v md5 >/dev/null 2>&1; then md5 -q "$1"; else md5sum "$1" | awk '{print $1}'; fi
}
run() { # run <mode> <key=value>... -> sets RC and OUT
	RC=0
	OUT=$(env "$@" sh "${GUARD}" "${MODE}" 2>&1) || RC=$?
}

printf 'old-appkit-binary' > "${T}/old.bin"
printf 'new-appkit-binary' > "${T}/new.bin"
OLD=$(md5_of "${T}/old.bin")
NEW=$(md5_of "${T}/new.bin")
[ "${OLD}" != "${NEW}" ] || fail "fixture md5 did not change"

A=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa
B=bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb

# 1. gitlink changed, md5 unchanged -> FATAL with the named reason
printf 'gitlink %s\nmd5 %s\n' "${A}" "${OLD}" > "${T}/state1"
MODE=check-md5 run APPKIT_GUARD_STATE_FILE="${T}/state1" APPKIT_GUARD_BINARY="${T}/old.bin" APPKIT_GUARD_GITLINK="${B}"
[ "${RC}" -ne 0 ] || fail "gitlink changed with unchanged md5 was not refused"
printf '%s\n' "${OUT}" | grep -q 'FATAL APPKIT-MD5-GUARD' || fail "no named FATAL: ${OUT}"
printf '%s\n' "${OUT}" | grep -q "gitlink changed ${A} -> ${B}" || fail "no gitlink pair: ${OUT}"

# 2. gitlink changed, md5 changed -> pass
printf 'gitlink %s\nmd5 %s\n' "${A}" "${OLD}" > "${T}/state2"
MODE=check-md5 run APPKIT_GUARD_STATE_FILE="${T}/state2" APPKIT_GUARD_BINARY="${T}/new.bin" APPKIT_GUARD_GITLINK="${B}"
[ "${RC}" -eq 0 ] || fail "md5 changed but guard failed: ${OUT}"
printf '%s\n' "${OUT}" | grep -q 'APPKIT-MD5-GUARD ok' || fail "no ok line: ${OUT}"
grep -q "gitlink ${B}" "${T}/state2" || fail "state not updated"

# 3. gitlink unchanged, md5 unchanged -> honest skip passes
MODE=check-md5 run APPKIT_GUARD_STATE_FILE="${T}/state2" APPKIT_GUARD_BINARY="${T}/new.bin" APPKIT_GUARD_GITLINK="${B}"
[ "${RC}" -eq 0 ] || fail "honest skip was blocked: ${OUT}"

# 4. first build (no state) -> pass and write state
MODE=check-md5 run APPKIT_GUARD_STATE_FILE="${T}/state-fresh" APPKIT_GUARD_BINARY="${T}/old.bin" APPKIT_GUARD_GITLINK="${B}"
[ "${RC}" -eq 0 ] || fail "first build was blocked: ${OUT}"
grep -q "md5 ${OLD}" "${T}/state-fresh" || fail "first-build state missing md5"

# 5. source drift -> FATAL; matching HEAD -> pass
MODE=check-source run APPKIT_GUARD_GITLINK="${B}" APPKIT_GUARD_HEAD="${A}"
[ "${RC}" -ne 0 ] || fail "cocotron HEAD drift was not refused"
printf '%s\n' "${OUT}" | grep -q 'FATAL APPKIT-SOURCE-DRIFT' || fail "no named source FATAL: ${OUT}"
MODE=check-source run APPKIT_GUARD_GITLINK="${B}" APPKIT_GUARD_HEAD="${B}"
[ "${RC}" -eq 0 ] || fail "matching cocotron HEAD was refused: ${OUT}"

echo "BUILD-GUI-MD5-GUARD-TEST pass"
