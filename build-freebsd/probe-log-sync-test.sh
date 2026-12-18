#!/bin/sh
# probe-log-sync-test.sh - deterministic repro of the probe-log truncate race.
# Pre-fills the log with a stale verdict (n=99), runs the (fixed) runner with a fake
# launch-dynamic that sleeps 2s then prints n=27, WAIT=10. Passes only if the runner
# reports n=27 and took >=2s (i.e., it did NOT read the stale verdict).
# Usage: sh build-freebsd/probe-log-sync-test.sh
#   Env: DARLING_SRC_DIR (default: repo root), DARLING_BUILD_DIR (optional override).
set -u
SRC="${DARLING_SRC_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
BD="${DARLING_BUILD_DIR:-/tmp/probe-log-sync-test-$$}"
rm -rf "$BD"; mkdir -p "$BD" "$BD/tests"
touch "$BD/tests/fsops-probe-macho"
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
export DARLING_SRC_DIR="$SRC"
export DARLING_BUILD_DIR="$BD"
export DARLING_OVERLAY="${DARLING_OVERLAY:-/tmp/probe-log-sync-overlay-$$}"
mkdir -p "$DARLING_OVERLAY"
START=$(date +%s)
WAIT=10 sh "$SRC/build-freebsd/run-fsops-probe.sh" 10
RC=$?
END=$(date +%s)
ELAPSED=$((END - START))
echo "probe-log-sync-test: rc=$RC elapsed=${ELAPSED}s"
if [ "$RC" -ne 0 ]; then echo "FAIL: runner rc=$RC (expected 0)"; exit 1; fi
if ! grep -q "n=27" "$LOG"; then echo "FAIL: fresh verdict n=27 not in log"; exit 1; fi
if grep -q "n=99" "$LOG"; then echo "FAIL: stale verdict n=99 still in log"; exit 1; fi
if [ "$ELAPSED" -lt 2 ]; then echo "FAIL: elapsed ${ELAPSED}s < 2s (race not fixed)"; exit 1; fi
echo "probe-log-sync-test: PASS (n=27, elapsed=${ELAPSED}s)"
rm -rf "$BD" "$DARLING_OVERLAY"
exit 0