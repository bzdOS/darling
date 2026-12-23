#!/bin/sh
# probe-launch.sh - sourced by the darling probes (. "$(dirname "$0")/probe-launch.sh").
# probe_launch LOG WAIT PATTERN cmd...: truncate LOG synchronously, run cmd in the background appending to LOG,
# wait until PATTERN is in LOG, cmd is gone, or WAIT seconds pass. Status: 0 pattern seen, 1 cmd exited without it, 2 timeout.
# Truncating here (not inside the launching subshell) stops a wait loop from matching the previous run's log.
#
# Ownership: probe_launch records the launcher pid in _pl_pid. Everything the probe
# started is a descendant of that pid (sudo -> timeout -> launch-dynamic -> darlingserver
# -> mldr), so probe_owned_kill walks that subtree and stops only it. A darlingserver
# started by any other run is never a descendant of our launcher and is never touched.
# probe_owned_kill is safe on every exit path (normal, early break, timeout) and safe to
# call twice or with nothing launched.
probe_launch() {
	_pl_log=$1; _pl_wait=$2; _pl_pat=$3; shift 3
	probe_sweep_run_dirs
	: > "$_pl_log"
	"$@" >> "$_pl_log" 2>&1 &
	_pl_pid=$!
	_pl_from=0
	_pl_until=$(($(date +%s) + _pl_wait))
	while [ "$(date +%s)" -lt "$_pl_until" ]; do
		# the state is read before the log: what a command wrote before it ended is still searched
		_pl_state=$(ps -o state= -p "$_pl_pid" 2>/dev/null)
		_pl_seen "$_pl_pat" "$_pl_log" && return 0
		case "$_pl_state" in ""|Z*) return 1;; esac
		sleep 1
	done
	_pl_seen "$_pl_pat" "$_pl_log" && return 0
	return 2
}

# _pl_seen PATTERN LOG - is PATTERN in the part of LOG written since the last call. A guest writes
# hundreds of megabytes, and a search from the start on every turn takes longer than the wait itself.
# The last 4 KB are read again: a line may be half written when the search passes over it.
_pl_seen() {
	_ps_size=$(stat -f %z "$2" 2>/dev/null) || return 1
	[ "$_ps_size" -gt "$_pl_from" ] || return 1
	tail -c "+$((_pl_from + 1))" "$2" | head -c "$((_ps_size - _pl_from))" | grep -qa "$1" && return 0
	_pl_from=$((_ps_size > 4096 ? _ps_size - 4096 : 0))
	return 1
}

# _pl_descendants PID - print every descendant of PID (children, grandchildren, ...),
# one pid per line. Uses ppid, so it is unaffected by the new process group that
# timeout(1) gives its child.
_pl_descendants() {
	_pd=$1
	for _pc in $(pgrep -P "$_pd" 2>/dev/null); do
		echo "$_pc"
		_pl_descendants "$_pc"
	done
}

# probe_owned_kill - stop the process tree this probe's probe_launch started, and only
# that tree. TERM first (launch-dynamic forwards it to the guest and stops its own
# darlingserver on the way out), then KILL for whatever is left. Never touches a
# darlingserver outside our launcher's subtree, so a concurrently started run is untouched.
probe_owned_kill() {
	[ -n "${_pl_pid:-}" ] || return 0
	_pl_root=$_pl_pid
	_pl_pid=
	_pl_tree=$(_pl_descendants "$_pl_root")
	_pl_all="$_pl_root $_pl_tree"
	for _p in $_pl_all; do
		/usr/local/bin/sudo -n kill -TERM "$_p" 2>/dev/null
	done
	_pl_i=0
	while [ "$_pl_i" -lt 20 ]; do
		_pl_left=0
		for _p in $_pl_all; do
			ps -p "$_p" >/dev/null 2>&1 && _pl_left=$((_pl_left+1))
		done
		[ "$_pl_left" -eq 0 ] && break
		sleep 0.1; _pl_i=$((_pl_i+1))
	done
	for _p in $_pl_all; do
		ps -p "$_p" >/dev/null 2>&1 && /usr/local/bin/sudo -n kill -KILL "$_p" 2>/dev/null
	done
	wait "$_pl_root" 2>/dev/null
	# launch-dynamic only removes its /tmp/darling-run.* prefix on its error paths;
	# a normal or signal exit leaves it behind. The probe owns that prefix (it is the
	# one this launch printed), so the trap removes it here — "свои добивает trap".
	# Only a /tmp/darling-run.* path from OUR log is ever removed, and only once no
	# darlingserver still names it.
	_pl_prefix=$(sed -n 's/^prefix *: *//p' "$_pl_log" 2>/dev/null | tail -1)
	case "$_pl_prefix" in
		/tmp/darling-run.*)
			if ! pgrep -f "^darlingserver $_pl_prefix " >/dev/null 2>&1; then
				/usr/local/bin/sudo -n rm -rf "$_pl_prefix" 2>/dev/null
			fi
			;;
	esac
	return 0
}

# probe_sweep_run_dirs - remove /tmp/darling-run.* left behind by runs that died
# without their own cleanup (SIGKILL of the launcher, a killed shell, a crash in
# launch-dynamic before its atexit). A directory is ours to remove only when it is
# old enough (DARLING_RUN_DIR_MAXAGE_H hours, default 6) AND no live process holds
# it: no darlingserver whose argv names it, no process with a cwd or open file under
# it. Anything younger, or still in use, is left alone.
probe_sweep_run_dirs() {
	_pl_maxh=${DARLING_RUN_DIR_MAXAGE_H:-6}
	_pl_now=$(date +%s)
	_pl_removed=0
	for _pl_d in /tmp/darling-run.*; do
		[ -d "$_pl_d" ] || continue
		_pl_m=$(stat -f %m "$_pl_d" 2>/dev/null) || continue
		[ -n "$_pl_m" ] || continue
		_pl_age=$(( ( _pl_now - _pl_m ) / 3600 ))
		[ "$_pl_age" -ge "$_pl_maxh" ] || continue
		if pgrep -f "^darlingserver $_pl_d " >/dev/null 2>&1; then
			echo "probe-sweep: keep $_pl_d (live darlingserver)"
			continue
		fi
		if lsof -w +D "$_pl_d" >/dev/null 2>&1; then
			echo "probe-sweep: keep $_pl_d (in use)"
			continue
		fi
		if /usr/local/bin/sudo -n rm -rf "$_pl_d" 2>/dev/null; then
			_pl_removed=$((_pl_removed+1))
		else
			echo "probe-sweep: keep $_pl_d (rm failed)"
		fi
	done
	echo "probe-sweep: removed $_pl_removed dir(s) older than ${_pl_maxh}h"
}