#!/bin/sh
# flaky-gate-guard.sh - no-build checks for the two flaky canon gates (verdict read
# and disk settle). Runs in seconds: no series, no darlingserver, a fake iostat.
# Usage: sh build-freebsd/flaky-gate-guard.sh
# Exit: 0 when every check holds, 1 otherwise. Last line: GUARD-RESULT ok|FAIL n=<failures>.
#   (g1) binary-prefixed 'FSOPS-VERDICT pass n=27' in the log -> reported as pass;
#        a real FAIL verdict and a log with no verdict -> still fail (negative controls).
#   (g2) disk: one sample over DSTOP then a quiet one -> pass; every sample over -> fail.
set -u
HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/flaky-gate-guard.XXXXXX") || exit 1
trap 'rm -rf "$TMP"' EXIT
_fail=0
ok() { echo "GUARD ok $1"; }
bad() { echo "GUARD FAIL $1"; _fail=$((_fail + 1)); }

# START_GUARD_FSOPS_VERDICT
. "$HERE/fsops-verdict-report.sh"

# g1a: the verdict is not at the start of the line (guest NULs before it)
printf '\0\0\0FSOPS-VERDICT pass n=27 bad=0\n' > "$TMP/fsops-prefixed.log"
_out=$(fsops_verdict_report "$TMP/fsops-prefixed.log"); _rc=$?
printf '%s\n' "$_out"
if [ "$_rc" -eq 0 ] && printf '%s\n' "$_out" | grep -q 'FSOPS-VERDICT pass n=27'; then ok g1a-unanchored-pass; else bad g1a-unanchored-pass; fi

# g1b (negative control): a real FAIL verdict stays a failure
printf 'FSOPS-VERDICT FAIL n=27 bad=2 [a b]\n' > "$TMP/fsops-fail.log"
_out=$(fsops_verdict_report "$TMP/fsops-fail.log"); _rc=$?
if [ "$_rc" -ne 0 ]; then ok g1b-fail-stays-fail; else bad g1b-fail-stays-fail; fi

# g1c (negative control): no verdict at all stays a failure and names the log
: > "$TMP/fsops-none.log"
_out=$(fsops_verdict_report "$TMP/fsops-none.log"); _rc=$?
if [ "$_rc" -ne 0 ] && printf '%s\n' "$_out" | grep -q 'no verdict'; then ok g1c-no-verdict; else bad g1c-no-verdict; fi
# END_GUARD_FSOPS_VERDICT

# START_GUARD_DISK_SETTLE
mkdir -p "$TMP/fakebin" "$TMP/preflight-build"
cat > "$TMP/fakebin/iostat" <<'FAKE'
#!/bin/sh
echo "device r/s w/s kr/s kw/s ms/r ms/w ms/o ms/t qlen %b"
i=0
while [ "$i" -lt 3 ]; do
	i=$((i + 1))
	n=$(cat "$FAKE_IOSTAT_COUNTER" 2>/dev/null || echo 0); n=$((n + 1)); echo "$n" > "$FAKE_IOSTAT_COUNTER"
	if [ "$n" -le 3 ]; then m=${FAKE_IOSTAT_FIRST:-300}; else m=${FAKE_IOSTAT_REST:-2}; fi
	echo "vtbd0 0 0 0 0 0 $m 0 0 0 0"
done
FAKE
chmod +x "$TMP/fakebin/iostat"
_pf() { # extra env... -> runs env-preflight with the fake disk; prints its output
	: > "$TMP/counter"
	PATH="$TMP/fakebin:$PATH" FAKE_IOSTAT_COUNTER="$TMP/counter" \
	DARLING_BUILD_DIR="$TMP/preflight-build" PREFLIGHT_PROBE=0 PREFLIGHT_MAX_LOAD=1000 \
	PREFLIGHT_DISK_DEV=vtbd0 PREFLIGHT_DISK_MSW_START=50 PREFLIGHT_DISK_QLEN_MAX=4 PREFLIGHT_DISK_MSW_STOP=200 \
	PREFLIGHT_DISK_STOP_SLEEP=0 PREFLIGHT_DISK_SETTLE_SLEEP=0 "$@" sh "$HERE/env-preflight.sh" 2>&1
}

# g2a: one sample over DSTOP, then quiet -> pass (the old code failed on the one sample)
_out=$(_pf env FAKE_IOSTAT_FIRST=300 FAKE_IOSTAT_REST=2); _rc=$?
printf '%s\n' "$_out" | grep -E 'PREFLIGHT (try|ok|fail)' | head -6
if [ "$_rc" -eq 0 ] && printf '%s\n' "$_out" | grep -q 'PREFLIGHT ok'; then ok g2a-one-spike-settles; else bad g2a-one-spike-settles; fi

# g2b (negative control): every sample over DSTOP still fails
_out=$(_pf env FAKE_IOSTAT_FIRST=300 FAKE_IOSTAT_REST=300); _rc=$?
printf '%s\n' "$_out" | grep -E 'PREFLIGHT (try|ok|fail)' | head -6
if [ "$_rc" -ne 0 ] && printf '%s\n' "$_out" | grep -q 'PREFLIGHT fail disk'; then ok g2b-persistent-stop-fails; else bad g2b-persistent-stop-fails; fi
# END_GUARD_DISK_SETTLE

echo "GUARD-RESULT $([ "$_fail" -eq 0 ] && echo ok || echo FAIL) n=$_fail"
[ "$_fail" -eq 0 ]
