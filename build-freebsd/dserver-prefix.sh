#!/bin/sh
# dserver-prefix.sh - sourced by run scripts: give each run its own darlingserver prefix and
# make sure that run's server is dead and its prefix removed when the script ends.
#   dsp_new   creates DARLING_PREFIX=/tmp/darling-run.XXXXXX (exported; pass it on to launch-dynamic)
#   dsp_reap  kills the darlingserver whose argv holds exactly that prefix, waits for it to die,
#             then removes only that prefix (never while the server is alive). Also runs on EXIT/INT/TERM.
# DSERVER_SOCKET_RCVBUF: from the env, else from darling.env ([env] in darling.toml); the run scripts pass it to the server.
if [ -z "$DSERVER_SOCKET_RCVBUF" ] && [ -f "${DARLING_ENV_FILE:-$DARLING_BUILD_DIR/darling.env}" ]; then
	DSERVER_SOCKET_RCVBUF=$(sed -n 's/^DSERVER_SOCKET_RCVBUF=//p' "${DARLING_ENV_FILE:-$DARLING_BUILD_DIR/darling.env}")
fi
. "${DARLING_SRC_DIR:-$SRC}/build-freebsd/probe-launch.sh" # probe_server_end
dsp_reap() {
	[ -n "$DARLING_PREFIX" ] || return 0
	_p=$DARLING_PREFIX
	_i=0
	while :; do
		# START_DSP_PIDMATCH
		# Contract: the server is matched by its own argv - argv[0] ends in darlingserver and
		# the prefix is one of its arguments. A plain substring match on the whole command line
		# also matches this very awk (its -v k=darlingserver <prefix> is in the ps line), so the
		# loop never saw an empty list: every run spun 600 x 0.1s and kept its prefix.
		_pids=$(ps -axww -o pid,command | awk -v k="$_p" '
			$2 ~ /(^|\/)darlingserver$/ {
				for (i = 3; i <= NF; i++) if ($i == k) { printf "%s ", $1; break }
			}')
		# END_DSP_PIDMATCH
		[ -n "$_pids" ] || break
		[ $_i -lt 600 ] || { echo "dsp_reap: server pids $_pids for $_p still alive, prefix kept"; return 1; }
		probe_server_end $_pids
		_i=$((_i+1)); sleep 0.1
	done
	/usr/local/bin/sudo -n rm -rf "$_p"
	DARLING_PREFIX=
}
dsp_new() {
	DARLING_PREFIX=$(mktemp -d /tmp/darling-run.XXXXXX) || return 1
	chmod 755 "$DARLING_PREFIX"
	export DARLING_PREFIX
	trap dsp_reap EXIT
	trap 'dsp_reap; exit 130' INT
	trap 'dsp_reap; exit 143' TERM
	trap 'dsp_reap; exit 129' HUP
}
