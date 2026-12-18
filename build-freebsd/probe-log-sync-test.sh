#!/bin/sh
# probe-log-sync-test.sh - deterministic repro of the probe-log truncate race.
# Pre-fills the log with a stale verdict (n=99), runs the (fixed) runner with a fake
# launch-dynamic that sleeps 2s then prints n=27, WAIT=10. Passes only if the runner
# reports n=27 and took >=2s (i.e., it did NOT read the stale verdict).
# Self-sufficient: stages a temp SRC with the runner + a fake macho so no real build needed.
# Usage: sh build-freebsd/probe-log-sync-test.sh
set -u
REAL_SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
BD="${DARLING_BUILD_DIR:-/tmp/probe-log-sync-test-$$}"
TMP_SRC="/tmp/probe-log-sync-src-$$"
rm -rf "$BD" "$TMP_SRC"; mkdir -p "$BD" "$TMP_SRC/build-freebsd" "$TMP_SRC/tests"
# stage the runner and its sourced helpers into temp SRC
cp "$REAL_SRC/build-freebsd/run-fsops-probe.sh" "$TMP_SRC/build-freebsd/"
cp "$REAL_SRC/build-freebsd/fsops-verdict-report.sh" "$TMP_SRC/build-freebsd/" 2>/dev/null || true
cp "$REAL_SRC/build-freebsd/series-guard.sh" "$TMP_SRC/build-freebsd/" 2>/dev/null || true
touch "$TMP_SRC/tests/fsops-probe-macho"
# fake launch-dynamic: sleeps 2s then prints fresh verdict
cat > "$BD/launch-dynamic" <<'EOF'
#!/bin/sh
sleep 2
echo "FSOPS-VERDICT pass n=27 bad=0"
EOF
chmod +x "$BD/launch-dynamic"
LOG="$BD/fsops-probe.log"
# pre-fill with stale verdict from a "previous run"
echo "FSOPS-VERDICT pass n=99 bad=0" > "$LOG"
export DARLING_SRC_DIR="$TMP_SRC"
export DARLING_BUILD_DIR="$BD"
export DARLING_OVERLAY="${DARLING_OVERLAY:-/tmp/probe-log-sync-overlay-$$}"
mkdir -p "$DARLING_OVERLAY"
START=$(date +%s)
WAIT=10 sh "$TMP_SRC/build-freebsd/run-fsops-probe.sh" 10
RC=$?
END=$(date +%s)
ELAPSED=$((END - START))
echo "probe-log-sync-test: rc=$RC elapsed=${ELAPSED}s"
if [ "$RC" -ne 0 ]; then echo "FAIL: runner rc=$RC (expected 0)"; rm -rf "$BD" "$DARLING_OVERLAY" "$TMP_SRC"; exit 1; fi
if ! grep -q "n=27" "$LOG"; then echo "FAIL: fresh verdict n=27 not in log"; rm -rf "$BD" "$DARLING_OVERLAY" "$TMP_SRC"; exit 1; fi
if grep -q "n=99" "$LOG"; then echo "FAIL: stale verdict n=99 still in log"; rm -rf "$BD" "$DARLING_OVERLAY" "$TMP_SRC"; exit 1; fi
if [ "$ELAPSED" -lt 2 ]; then echo "FAIL: elapsed ${ELAPSED}s < 2s (race not fixed)"; rm -rf "$BD" "$DARLING_OVERLAY" "$TMP_SRC"; exit 1; fi
echo "probe-log-sync-test: PASS (n=27, elapsed=${ELAPSED}s)"
rm -rf "$BD" "$DARLING_OVERLAY" "$TMP_SRC"
exit 0
