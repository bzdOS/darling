#!/bin/sh
# run-dead-channel.sh -- run the psynch probe's variant C against a dying
# darlingserver ("dead channel").
#
# Starts the Darling launcher, watches its log for the probe's parking marker
# ("PSYNCH_PROBE_C waiter parked"), and SIGKILLs the darlingserver pid the
# launcher announced ("[launch] DSERVER pid=N"). The probe's pthread_kill is
# then sent over a dead RPC channel -- the condition the defect report is about
# (dserver_rpc_sigprocess -> host ECONNREFUSED).
#
# usage: run-dead-channel.sh <launcher> <log> [timeout-seconds]
#   launcher  the launch-dynamic binary
#   log       file for the combined launcher/probe output
#   timeout   hard stop for the whole run, default 120 s
#
# env: the launcher's own (DARLING_BUILD_DIR, DARLING_OVERLAY,
#      DARLING_SRC_DIR, DARLING_TEST_BINARY, DARLING_KEEP_LOCAL, ...).
#      Must run as root, like the launcher.
#
# exit: 0 when the probe printed a result line, 1 on timeout or launcher death
#       without one (a hang is a measurement too: the log is kept).

set -u

LAUNCH=${1:?usage: run-dead-channel.sh <launcher> <log> [timeout]}
LOG=${2:?usage: run-dead-channel.sh <launcher> <log> [timeout]}
TIMEOUT=${3:-120}

: >"$LOG" || exit 1

# All descendant pids of a process, children first: on a timeout the whole
# launcher tree is stopped by exact pid, and each pid is printed first.
descendants() {
	for c in $(ps -axo pid=,ppid= | awk -v p="$1" '$2 == p { print $1 }'); do
		descendants "$c"
		echo "$c"
	done
}

"$LAUNCH" >>"$LOG" 2>&1 &
LAUNCH_PID=$!
echo "wrapper: launcher pid $LAUNCH_PID" >>"$LOG"

DSERVER=""
GUEST=""
KILLED=0
T0=$(date +%s)

while :; do
	NOW=$(date +%s)
	ELAPSED=$((NOW - T0))

	if [ -s "$LOG" ]; then
		if [ -z "$DSERVER" ]; then
			DSERVER=$(sed -n 's/.*\[launch\] DSERVER pid=\([0-9][0-9]*\).*/\1/p' "$LOG" | sed -n '1p')
		fi
		if [ -z "$GUEST" ]; then
			GUEST=$(sed -n 's/.*GUEST-EXEC pid=\([0-9][0-9]*\).*/\1/p' "$LOG" | sed -n '1p')
		fi
		if [ "$KILLED" -eq 0 ] && [ -n "$DSERVER" ] && grep -q 'PSYNCH_PROBE_C waiter parked' "$LOG"; then
			echo "wrapper: parking marker seen; darlingserver pid $DSERVER is: $(ps -p "$DSERVER" -o command= 2>/dev/null)" >>"$LOG"
			kill -9 "$DSERVER" 2>>"$LOG"
			KILLED=1
		fi
		if grep -q 'PSYNCH_PROBE_FINISHED' "$LOG"; then
			break
		fi
	fi

	if ! kill -0 "$LAUNCH_PID" 2>/dev/null; then
		break
	fi
	if [ "$ELAPSED" -ge "$TIMEOUT" ]; then
		echo "wrapper: timeout ${TIMEOUT}s; stopping launcher pid $LAUNCH_PID" >>"$LOG"
		for p in $(descendants "$LAUNCH_PID"); do
			echo "wrapper: stopping pid $p: $(ps -p "$p" -o command= 2>/dev/null)" >>"$LOG"
			kill -9 "$p" 2>>"$LOG"
		done
		echo "wrapper: stopping launcher pid $LAUNCH_PID: $(ps -p "$LAUNCH_PID" -o command= 2>/dev/null)" >>"$LOG"
		kill -9 "$LAUNCH_PID" 2>>"$LOG"
		break
	fi
	sleep 0.2
done

wait "$LAUNCH_PID" 2>/dev/null
RC=$?
echo "wrapper: launcher exited rc=$RC killed_dserver=$KILLED" >>"$LOG"

if grep -q 'PSYNCH_PROBE_FINISHED\|PSYNCH_PROBE_SIGFAIL' "$LOG"; then
	exit 0
fi
exit 1
