#!/bin/sh
# probe-launch.sh - sourced by the darling probes (. "$(dirname "$0")/probe-launch.sh").
# probe_launch LOG WAIT PATTERN cmd...: truncate LOG synchronously, run cmd in the background appending to LOG,
# wait until PATTERN is in LOG, cmd is gone, or WAIT seconds pass. Status: 0 pattern seen, 1 cmd exited without it, 2 timeout.
# When the command is launch-dynamic (the launcher that prints GUEST-EXEC once the guest root is staged and the guest
# starts), the WAIT is counted from that line, and staging has PROBE_STAGING_LIMIT seconds before it gives up with
# status 3 and the last STAGE-STEP on stderr. Any other command is timed from its start as before.
# Truncating here (not inside the launching subshell) stops a wait loop from matching the previous run's log.
#
# Ownership: probe_launch records the launcher pid in _pl_pid. Everything the probe
# started is a descendant of that pid (sudo -> timeout -> launch-dynamic -> darlingserver
# -> mldr), so probe_owned_kill walks that subtree and stops only it. A darlingserver
# started by any other run is never a descendant of our launcher and is never touched.
# probe_owned_kill is safe on every exit path (normal, early break, timeout) and safe to
# call twice or with nothing launched.
#
# probe_server_gate / probe_server_crash (below): every probe asks, after its run and before its verdict, whether
# the server crashed; runners that launch on their own source this file for that too.
# probe_server_end (below): the one way to stop a server on purpose.
# START_PROBE_LAUNCH
# Contract: launch-dynamic prints GUEST-EXEC when the guest starts; only then is the probe WAIT counted from that line
# and staging limited by PROBE_STAGING_LIMIT (300 s). Any other command keeps the WAIT from its start.
probe_launch() {
	_pl_log=$1; _pl_wait=$2; _pl_pat=$3; shift 3
	_pl_guest=0
	for _pl_arg in "$@"; do
		case "$_pl_arg" in
			*/launch-dynamic|launch-dynamic) _pl_guest=1 ;;
		esac
	done
	probe_sweep_run_dirs
	: > "$_pl_log"
	"$@" >> "$_pl_log" 2>&1 &
	_pl_pid=$!
	_pl_from=0
	_pl_stall=
	_pl_gexec_at=0
	_pl_now=$(date +%s)
	if [ "$_pl_guest" -eq 1 ]; then
		_pl_gexec=0
		_pl_gfrom=0
		_pl_stage=${PROBE_STAGING_LIMIT:-300}
		_pl_until=$((_pl_now + _pl_stage))
	else
		_pl_gexec=1
		_pl_until=$((_pl_now + _pl_wait))
	fi
	while :; do
		_pl_now=$(date +%s)
		# the state is read before the log: what a command wrote before it ended is still searched
		_pl_state=$(ps -o state= -p "$_pl_pid" 2>/dev/null)
		if [ "$_pl_gexec" -eq 0 ]; then
			_pl_size=$(stat -f %z "$_pl_log" 2>/dev/null) || _pl_size=0
			if [ "$_pl_size" -gt "$_pl_gfrom" ]; then
				tail -c "+$((_pl_gfrom + 1))" "$_pl_log" 2>/dev/null | grep -qa 'GUEST-EXEC' && {
					_pl_gexec=1
					_pl_gexec_at=$_pl_now
					_pl_until=$((_pl_now + _pl_wait))
				}
				_pl_gfrom=$((_pl_size > 4096 ? _pl_size - 4096 : 0))
			fi
		fi
		_pl_seen "$_pl_pat" "$_pl_log" && return 0
		if [ "$_pl_gexec" -eq 1 ] && [ -n "${PROBE_CONTRACT_LIMITS:-}" ]; then
			_pl_stall=$(_pl_contract_stall "$_pl_log" "$PROBE_CONTRACT_LIMITS" "$_pl_gexec_at")
			[ -z "$_pl_stall" ] || return 4
		fi
		case "$_pl_state" in ""|Z*) return 1;; esac
		if [ "$_pl_now" -ge "$_pl_until" ]; then
			if [ "$_pl_gexec" -eq 0 ]; then
				_pl_step=$(grep -a 'STAGE-STEP' "$_pl_log" 2>/dev/null | tail -1)
				echo "probe-launch: the guest root did not stage in ${_pl_stage}s${_pl_step:+; last: $_pl_step}" >&2
				return 3
			fi
			break
		fi
		sleep 1
	done
	_pl_seen "$_pl_pat" "$_pl_log" && return 0
	return 2
}
# START_PL_CONTRACT_STALL
# Contract: _pl_contract_stall LOG PLAN GEXEC_AT prints "<probe>:no-contract-end(240s)" when the contracts log has
# shown no progress for 240 s (the longest probe limit of 180 s plus 60 s): a CONTRACT-END line, the start of an open
# CONTRACT-BEGIN, or the GUEST-EXEC line before the first end. Nothing otherwise.
_pl_contract_stall() {
	_ps_plan=$(printf '%s\n' "${2:-}" | awk 'NF { printf "%s|", $1 }')
	LC_ALL=C awk -v now="$(date +%s)" -v gexec="${3:-0}" -v plan="$_ps_plan" '
		$1 == "CONTRACT-BEGIN" { name = $2; from = $3; closed = 0; next }
		$1 == "CONTRACT-END" {
			if ($2 == name) closed = 1
			ended[$2] = 1; lastname = $2
			if ($4 + 0 > prog) prog = $4 + 0
			next
		}
		END {
			open = (name != "" && !closed) ? name : ""
			if (open != "" && from + 0 > prog) prog = from + 0
			if (prog == 0 && gexec + 0 > 0) prog = gexec + 0
			if (prog == 0 || now - prog <= 240) exit 0
			if (open != "") { printf "%s:no-contract-end(240s)\n", open; exit 0 }
			n = split(plan, p, "|")
			nextname = ""
			for (i = 1; i <= n; i++) {
				if (p[i] != "" && !(p[i] in ended)) { nextname = p[i]; break }
			}
			if (nextname == "") nextname = lastname
			if (nextname == "") nextname = "contracts"
			printf "%s:no-contract-end(240s)\n", nextname
		}' "$1"
}
# END_PL_CONTRACT_STALL
# probe_outer_limit WAIT - seconds for the outer `timeout -k 5` wrapping launch-dynamic: staging the guest root can
# take up to PROBE_STAGING_LIMIT, then the probe gets WAIT from GUEST-EXEC, plus a 30 s grace. One formula for every
# caller, so a slow staging is not killed by a start-based outer timeout.
probe_outer_limit() {
	echo "$((${PROBE_STAGING_LIMIT:-300} + $1 + 30))"
}
# END_PROBE_LAUNCH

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
	# one this launch printed), so the trap removes it here.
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

# START_SERVER_END
# probe_server_end PID... - stop these darlingservers on purpose (KILL). The launcher of each is told first (SIGURG),
# so it reports an end that was ordered; an end it was not told of is a crash in its report. Whatever ends a server
# on purpose goes through here. The order is sent before the kill: the launcher has it when it sees the server gone.
probe_server_end() {
	for _se_pid in "$@"; do
		_se_up=$(ps -o ppid= -p "$_se_pid" 2>/dev/null | tr -d ' ')
		if [ -n "$_se_up" ] && [ "$(ps -o comm= -p "$_se_up" 2>/dev/null)" = launch-dynamic ]; then
			${PROBE_SUDO-/usr/local/bin/sudo -n} kill -URG "$_se_up" 2>/dev/null
		fi
		${PROBE_SUDO-/usr/local/bin/sudo -n} kill -KILL "$_se_pid" 2>/dev/null
	done
	return 0
}
# END_SERVER_END

# START_SERVER_CRASH
# probe_server_crash LOG - did the darlingserver of the run that wrote LOG crash? Asked after the run has been
# stopped and before a verdict is printed: a verdict of a run whose server crashed is a verdict about a broken
# server, whatever the guest printed. The launcher names the server's end once it has reaped it, so this waits for
# that line while the server pid still exists, PROBE_CRASH_WAIT seconds at most (15).
# Status: 0, the crash line on stdout; 1 no crash line: the server ended another way, or none was started.
probe_server_crash() {
	_sc_pid=$(grep -a -m1 -F '[launch] DSERVER pid=' "$1" 2>/dev/null | sed 's/.*DSERVER pid=\([0-9]*\).*/\1/')
	[ -n "$_sc_pid" ] || return 1
	_sc_from=0
	_sc_until=$(($(date +%s) + ${PROBE_CRASH_WAIT:-15}))
	while :; do
		# the state is read before the log; a server that has just been reaped may be a moment ahead of its line
		_sc_gone=
		ps -p "$_sc_pid" >/dev/null 2>&1 || { _sc_gone=1; sleep 0.2; }
		_sc_size=$(($(wc -c <"$1")))
		# the launcher's words may follow a line the guest has not finished
		_sc_end=$(tail -c "+$((_sc_from + 1))" "$1" | grep -a -o '\[launch\] DSERVER-.*') || :
		_sc_crash=$(printf '%s\n' "$_sc_end" | sed -n 's/^\[launch\] \(DSERVER-CRASH .*\)/\1/p' | head -1)
		[ -z "$_sc_crash" ] || { echo "$_sc_crash"; return 0; }
		printf '%s\n' "$_sc_end" | grep -qE 'DSERVER-EXIT pid=[0-9]+ (status|signal=|graceful)' && return 1
		[ -z "$_sc_gone" ] && [ "$(date +%s)" -lt "$_sc_until" ] || break
		# only what is new is read again, with room for a line half written
		_sc_from=$((_sc_size > 4096 ? _sc_size - 4096 : 0))
		sleep 0.2
	done
	echo "probe-launch: the launcher did not say how server pid $_sc_pid ended" >&2
	return 1
}

# probe_server_gate LOG HEAD - end the probe red, before it prints a verdict of its own, when the server of the run
# behind LOG crashed. HEAD is the start of the probe's verdict line as the gate reads it.
probe_server_gate() {
	_sg_crash=$(probe_server_crash "$1") || return 0
	echo "$2 server crashed: $_sg_crash log=$1"
	exit 1
}
# END_SERVER_CRASH
