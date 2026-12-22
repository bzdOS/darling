#!/bin/sh
# Verdict on what the server still holds while shared-unmap-probe waits. Start it right before the probe:
#   sh build-freebsd/shm-release-check.sh <build dir>/shared-unmap-probe.log & sh build-freebsd/guest-probe.sh shared-unmap-probe
# SHM-OK: fewer than LIMIT shared memory descriptors in darlingserver. It only reads.
LOG="${1:?usage: shm-release-check.sh <probe log> [wait-secs]}"; WAIT="${2:-600}"; LIMIT=32
STAMP=$(mktemp /tmp/shm-release.XXXXXX) || exit 2
trap 'rm -f "$STAMP"' EXIT
i=0
# the log of an earlier run has the marker too: take only one written after this start
until [ "$LOG" -nt "$STAMP" ] && grep -qa '^SHM-RELEASE-HOLD' "$LOG"; do
	i=$((i + 1))
	[ "$i" -lt "$WAIT" ] || { echo "SHM-FAIL not run: no marker in $LOG"; exit 2; }
	sleep 1
done
pid=$(pgrep -n -x darlingserver) || { echo 'SHM-FAIL not run: no darlingserver'; exit 2; }
list=$(sudo procstat -f "$pid") || { echo 'SHM-FAIL not run: procstat failed'; exit 2; }
held=$(printf '%s\n' "$list" | awk '$4 == "h"' | wc -l | tr -d ' ')
destroyed=$(grep -a '^SHM-RELEASE-HOLD' "$LOG" | head -1)
if [ "$held" -lt "$LIMIT" ]; then
	echo "SHM-OK server holds $held shm descriptors ($destroyed)"
	exit 0
fi
echo "SHM-FAIL server holds $held shm descriptors ($destroyed)"
exit 1
