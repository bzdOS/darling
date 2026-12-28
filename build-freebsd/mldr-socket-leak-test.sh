#!/bin/sh
# mldr-socket-leak-test.sh - run N short darling commands, count NEW /tmp/darling-mldr-<pid>-<fd> sockets whose pid is dead.
#   MLDR-SOCKET-LEAK-VERDICT pass|fail runs=N leaked=K     (pass = 0 leaked; needs the fixed mldr deployed)
# Usage: sh build-freebsd/mldr-socket-leak-test.sh [N]   Env: DARLING_SRC_DIR DARLING_OVERLAY DARLING_BUILD_DIR (as run-fork-fail-probe.sh)
# The short command is run-fork-fail-probe.sh (fork-fail-probe-macho); only sockets absent before the runs count.
HERE=$(cd "$(dirname "$0")" && pwd); N="${1:-${MLDRSOCK_RUNS:-2}}"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
RPC_SOCKET_DIR="${DARLING_RPC_SOCKET_DIR:-/var/run/darling-rpc}"
snap() { { ls /tmp 2>/dev/null; ls "$RPC_SOCKET_DIR" 2>/dev/null; } | grep -E "^darling-mldr-[0-9]+-[0-9]+$" | sort -u; }
# START_SOCKET_PID_DEAD
# Contract: socket_pid_dead answers 0 only when the named pid is gone. kill -0 gives EPERM for a live
# foreign-owned (root) pid, so EPERM means alive; ps -p settles liveness otherwise.
socket_pid_dead() { # $1 = pid; EPERM from kill -0 and ps -p both mean alive
	_k0=$(kill -0 "$1" 2>&1)
	case "$_k0" in *"Operation not permitted"*|*"EPERM"*) return 1;; esac
	! ps -p "$1" >/dev/null 2>&1
}
# END_SOCKET_PID_DEAD
B=$(mktemp -t mldrsock.XXXXXX); A=$(mktemp -t mldrsock.XXXXXX); trap "rm -f $B $A" EXIT
snap >"$B"; i=0
ran=0
while [ "$i" -lt "$N" ]; do
	sh "$HERE/run-fork-fail-probe.sh" 60 2>&1 | grep -aq "^FORK-VERDICT" && ran=$((ran+1)); i=$((i+1))
done
sleep 2; snap >"$A"; k=0
for f in $(comm -13 "$B" "$A"); do
	pid=${f#darling-mldr-}; pid=${pid%%-*}
	if { [ -S "/tmp/$f" ] || [ -S "$RPC_SOCKET_DIR/$f" ]; } && socket_pid_dead "$pid"; then
		k=$((k+1))
	fi
done
v=pass; { [ "$k" -gt 0 ] || [ "$ran" -lt "$N" ]; } && v=fail
echo "MLDR-SOCKET-LEAK-VERDICT $v runs=$N leaked=$k"
[ $v = pass ]
