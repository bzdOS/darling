#!/bin/sh
# probe-log-sync-test.sh - deterministic repro of the probe-log truncate race and of
# the no-verdict evidence loss.
# Scenario 1 (race): pre-fills the log with a stale verdict (n=99), runs the (fixed)
# runner with a fake launch-dynamic that sleeps 2s then prints n=27, WAIT=10. Passes
# only if the runner reports n=27 and took >=2s (i.e., it did NOT read the stale verdict).
# Scenario 2 (no verdict): a fake launch-dynamic that prints one line and then stays
# silent past WAIT. Passes only if the runner fails AND its FAIL line names bytes=,
# mtime=, prefix_files= and the saved copy (fsops-probe.fail-<ts>.log), and the copy
# holds the guest line.
# Scenario 3 (crashed server, no verdict): the crash gate ends the runner red, yet the
# saved copy of the log exists and holds both the crash line and the guest line.
# Self-sufficient: stages a temp SRC with the runner + a fake macho so no real build needed.
# Usage: sh build-freebsd/probe-log-sync-test.sh
set -u
REAL_SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
# Every directory is its own: the build directory and the overlay of the caller are never read or removed.
T=$(mktemp -d "${TMPDIR:-/tmp}/probe-log-sync-test.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT
BD="$T/build"; TMP_SRC="$T/src"; BD2="$T/build2"; BD3="$T/build3"
fail() { echo "FAIL: $*"; exit 1; }
mkdir -p "$BD" "$BD2" "$BD3" "$TMP_SRC/build-freebsd" "$TMP_SRC/tests" "$T/overlay"
# the run lock of this test, not any run lock of the machine
export SERIES_LOCK_FILE="$BD/.darling-run.lock"
# stage the runner and its sourced helpers into temp SRC
cp "$REAL_SRC/build-freebsd/run-fsops-probe.sh" "$TMP_SRC/build-freebsd/"
cp "$REAL_SRC/build-freebsd/probe-launch.sh" "$TMP_SRC/build-freebsd/"
cp "$REAL_SRC/build-freebsd/fsops-verdict-report.sh" "$TMP_SRC/build-freebsd/" 2>/dev/null || true
cp "$REAL_SRC/build-freebsd/series-guard.sh" "$TMP_SRC/build-freebsd/" 2>/dev/null || true
touch "$TMP_SRC/tests/fsops-probe-macho"
# Every fake launch-dynamic prints GUEST-EXEC first, as the real one does once the guest root is staged: the runner
# then counts WAIT from that line, and no scenario depends on how fast the fake starts on a busy machine.
# fake launch-dynamic: sleeps 2s then prints fresh verdict
cat > "$BD/launch-dynamic" <<'EOF'
#!/bin/sh
echo "[launch] GUEST-EXEC"
sleep 2
echo "FSOPS-VERDICT pass n=27 bad=0"
EOF
chmod +x "$BD/launch-dynamic"
LOG="$BD/fsops-probe.log"
# pre-fill with stale verdict from a "previous run"
echo "FSOPS-VERDICT pass n=99 bad=0" > "$LOG"
export DARLING_SRC_DIR="$TMP_SRC"
export DARLING_BUILD_DIR="$BD"
export DARLING_OVERLAY="$T/overlay"
START=$(date +%s)
WAIT=10 sh "$TMP_SRC/build-freebsd/run-fsops-probe.sh" 10
RC=$?
END=$(date +%s)
ELAPSED=$((END - START))
echo "probe-log-sync-test: rc=$RC elapsed=${ELAPSED}s"
[ "$RC" -eq 0 ] || fail "runner rc=$RC (expected 0)"
grep -q "n=27" "$LOG" || fail "fresh verdict n=27 not in log"
grep -q "n=99" "$LOG" && fail "stale verdict n=99 still in log"
[ "$ELAPSED" -ge 2 ] || fail "elapsed ${ELAPSED}s < 2s (race not fixed)"
echo "probe-log-sync-test: PASS (n=27, elapsed=${ELAPSED}s)"
# Scenario 2: no verdict at all -> the FAIL line carries bytes=/mtime=/prefix_files=
# and the path of the saved copy, and the copy keeps what the guest printed.
cat > "$BD2/launch-dynamic" <<'EOF'
#!/bin/sh
echo "[launch] GUEST-EXEC"
echo "guest started, no verdict follows"
sleep 8
EOF
chmod +x "$BD2/launch-dynamic"
OUT=$(DARLING_SRC_DIR="$TMP_SRC" DARLING_BUILD_DIR="$BD2" sh "$TMP_SRC/build-freebsd/run-fsops-probe.sh" 2 2>&1)
RC=$?
echo "probe-log-sync-test no-verdict: rc=$RC"
printf '%s\n' "$OUT"
[ "$RC" -eq 1 ] || fail "no-verdict runner rc=$RC (expected 1)"
printf '%s\n' "$OUT" | grep -q 'FSOPS-VERDICT FAIL n=0' || fail "no-verdict FAIL line missing"
printf '%s\n' "$OUT" | grep -Eq 'bytes=[0-9]+' || fail "bytes= missing from the FAIL line"
printf '%s\n' "$OUT" | grep -Eq 'mtime=[0-9]+' || fail "mtime= missing from the FAIL line"
printf '%s\n' "$OUT" | grep -q 'prefix_files=2' || fail "prefix_files=2 missing (log + saved copy)"
SAVED=$(ls "$BD2"/fsops-probe.fail-*.log 2>/dev/null | head -1)
[ -n "$SAVED" ] || fail "no saved copy fsops-probe.fail-<ts>.log"
printf '%s\n' "$OUT" | grep -q "saved=$SAVED" || fail "saved=$SAVED missing from the FAIL line"
grep -q "guest started" "$SAVED" || fail "saved copy has no guest line"
echo "probe-log-sync-test: PASS no-verdict (saved=$SAVED)"
# Scenario 3: crashed server with no verdict -> the crash gate exits red, but the
# saved copy of the log was made before the gate and holds the crash and guest lines.
CRASH_PID=999999
while ps -p "$CRASH_PID" >/dev/null 2>&1; do CRASH_PID=$((CRASH_PID - 1)); done
cat > "$BD3/launch-dynamic" <<EOF
#!/bin/sh
echo "[launch] GUEST-EXEC"
echo "[launch] DSERVER pid=$CRASH_PID"
echo "[launch] DSERVER-CRASH signal=11 pid=$CRASH_PID status=crashed"
echo "guest started, server crashed, no verdict follows"
sleep 8
EOF
chmod +x "$BD3/launch-dynamic"
OUT=$(DARLING_SRC_DIR="$TMP_SRC" DARLING_BUILD_DIR="$BD3" sh "$TMP_SRC/build-freebsd/run-fsops-probe.sh" 2 2>&1)
RC=$?
echo "probe-log-sync-test crash-no-verdict: rc=$RC"
printf '%s\n' "$OUT"
[ "$RC" -eq 1 ] || fail "crash-no-verdict runner rc=$RC (expected 1)"
printf '%s\n' "$OUT" | grep -q 'FSOPS-VERDICT FAIL server crashed:' || fail "server-crash gate line missing"
SAVED3=$(ls "$BD3"/fsops-probe.fail-*.log 2>/dev/null | head -1)
[ -n "$SAVED3" ] || fail "no saved copy fsops-probe.fail-<ts>.log after server crash"
grep -q 'DSERVER-CRASH signal=11' "$SAVED3" || fail "saved copy has no server crash line"
grep -q 'guest started, server crashed' "$SAVED3" || fail "saved copy has no guest line"
echo "probe-log-sync-test: PASS crash-no-verdict (saved=$SAVED3)"
exit 0
