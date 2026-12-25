#!/bin/sh
# series-count.sh - count the runs of one chrome-series prefix. Sourced by chrome-series.sh and nowindow-diag.sh.
# A run's log is exactly $DIR/chrome-sr-$P$i.log, i = 1..N. A glob "chrome-sr-$P*.log" also took the
# batch's own summary log (chrome-sr-$P.log) and every other series whose prefix starts with $P
# (fix3 matched fix3.log, fix31..fix310: valid=11 for N=10).
# The log is read in whatever form it has by now (series_log_plain).
# Sets: valid surv rcs wins fwdmiss fwdlist timedout cut cutlist
#   fwdmiss = number of unique "OBJC-FWD-MISS -[Class sel]" / "+[Class sel]" lines over the valid runs' logs,
#   fwdlist = those selectors, one per line, sorted.
#   timedout = the numbers of the valid runs which ended with rc 124.
#   cut = valid runs without an exit status, stopped before their end; cutlist = "<run>:<reason>" of each.

# series_log_plain LOG OUT - LOG is a run's log by its plain name. A series compresses the big ones (LOG.xz) and the
# wrapper of a later run rotates an earlier one (LOG.<stamp>.gz): prints the file to read, LOG itself or OUT unpacked
# from such a form. Returns 1 when the run left no log, or nothing comes out of it.
series_log_plain() {
	[ -f "$1" ] && { printf '%s\n' "$1"; return 0; }
	if [ -f "$1.xz" ]; then
		xz -dc "$1.xz" >"$2" || echo "SERIES-LOG-DAMAGED $1.xz" >&2
	else
		_slg=$(ls -1t "$1".*.gz 2>/dev/null | head -1)
		[ -n "$_slg" ] || return 1
		gzip -dc "$_slg" >"$2" || echo "SERIES-LOG-DAMAGED $_slg" >&2
	fi
	[ -s "$2" ] || return 1
	printf '%s\n' "$2"
}

# series_cut_reason LOG - why a run without an exit status ended: what the series wrote into it, else no-exit-status
series_cut_reason() { _scr=$(sed -n 's/^RUN-CUT reason=//p' "$1" | tail -1); echo "${_scr:-no-exit-status}"; }

# series_cut_mark BUILD_DIR PREFIX N REASON - the series stopped its batch: a run whose log has no exit status says that
# it was cut off and why. Called once the batch has ended, when no writer of the log is left.
series_cut_mark() {
	_i=1
	while [ "$_i" -le $((2*$3)) ]; do
		_scm="$1/chrome-sr-$2$_i.log"; _i=$((_i+1))
		[ -f "$_scm" ] || continue
		grep -aq -E '^(WRAPPER_RC=|RUN-CUT )' "$_scm" || printf '\nRUN-CUT reason=%s\n' "$4" >>"$_scm"
	done
}

series_count() {
	_dir=$1; _p=$2; _n=$3
	valid=0; surv=0; rcs=""; wins=0; fwdmiss=0; fwdlist=""; _fl=""; timedout=""; cut=0; cutlist=""
	_sct=$(mktemp -d "${TMPDIR:-/tmp}/series-count.XXXXXX") || { echo "SERIES-COUNT-BUG no temporary directory"; return 1; }
	_i=1
	while [ "$_i" -le $((2*_n)) ]; do
		_r=$_i; _i=$((_i+1))
		L=$(series_log_plain "$_dir/chrome-sr-$_p$_r.log" "$_sct/$_r.log") || continue
		grep -aq GUEST-EXEC "$L" || continue
		grep -aq '^RUN-INVALID' "$L" && continue
		valid=$((valid+1)); _fl="$_fl $L"
		rc=$(sed -n 's/^WRAPPER_RC=//p' "$L" | tail -1)
		d=$(sed -n 's/^WRAPPER_DURATION=//p' "$L" | tail -1)
		d=${d%%[!0-9]*}
		[ "${d:-0}" -gt 20 ] && surv=$((surv+1))
		rcs="$rcs ${rc:-?}"
		[ "$rc" = 124 ] && timedout="$timedout $_r"
		[ -n "$rc" ] || { cut=$((cut+1)); cutlist="$cutlist $_p$_r:$(series_cut_reason "$L")"; }
		w=$(sed -n 's/^SNAP windows=\([0-9]*\).*/\1/p' "$L" | tail -1)
		[ "${w:-0}" -gt 0 ] && wins=$((wins+1))
	done
	if [ -n "$_fl" ]; then
		# shellcheck disable=SC2086
		fwdlist=$(cat $_fl | sed -n 's/^.*OBJC-FWD-MISS \([-+]\[[^]]*\]\).*$/\1/p' | sort -u)
		[ -n "$fwdlist" ] && fwdmiss=$(printf '%s\n' "$fwdlist" | grep -c .)
	fi
	rm -rf "$_sct"
	if [ "$valid" -gt "$_n" ]; then echo "SERIES-COUNT-BUG valid=$valid > N=$_n"; return 1; fi
	return 0
}

# series_summary_write BUILD_DIR PREFIX N LINE...  - durable summary file $SERIES_SUMMARY_DIR/<prefix>.txt
# (default <parent of the build dir>/series-summaries): the SERIES (or SERIES-ABORT) line(s) plus a per-run table
# "run <i> <valid|invalid:reason|noexec> rc=<rc> dur=<s>", with " server-crash" after it when the run's darlingserver
# crashed and " cut:<reason>" when the run has no exit status. Overwrites the file; returns 1 if it cannot be written.
series_summary_write() {
	_bd=$1; _sd=${SERIES_SUMMARY_DIR:-$(dirname "$_bd")/series-summaries}; _p=$2; _n=$3; shift 3
	mkdir -p "$_sd" 2>/dev/null || return 1
	_sst=$(mktemp -d "${TMPDIR:-/tmp}/series-summary.XXXXXX") || return 1
	{
		date -u '+# %Y-%m-%dT%H:%M:%SZ'
		for _l in "$@"; do echo "$_l"; done
		_i=1
		while [ "$_i" -le $((2*_n)) ]; do
			if _L=$(series_log_plain "$_bd/chrome-sr-$_p$_i.log" "$_sst/$_i.log"); then
				if ! grep -aq GUEST-EXEC "$_L"; then _st=noexec
				elif grep -aq '^RUN-INVALID' "$_L"; then _st=invalid:$(sed -n 's/^RUN-INVALID reason=//p' "$_L" | tail -1)
				else _st=valid; fi
				_sc=""; grep -aq '^SERVER-CRASH ' "$_L" && _sc=" server-crash"
				grep -aq '^WRAPPER_RC=' "$_L" || _sc="$_sc cut:$(series_cut_reason "$_L")"
				echo "run $_i $_st rc=$(sed -n 's/^WRAPPER_RC=//p' "$_L" | tail -1) dur=$(sed -n 's/^WRAPPER_DURATION=\([0-9]*\).*/\1/p' "$_L" | tail -1)$_sc"
			fi
			_i=$((_i+1))
		done
	} > "$_sd/$_p.txt" 2>/dev/null
	_ssr=$?
	rm -rf "$_sst"
	return $_ssr
}

# START_ABORT_REASON
# series_abort REASON STAGE [TEXT...] - print the abort line and record the reason for the wrapper's EXIT report.
# SERIES_ABORT_FILE and SERIES_ABORT_TOKEN are created fresh by chrome-series.sh for this series only, so a
# file left by an earlier run with the same prefix can never be accepted as this run's reason.
series_abort() {
	_sar=$1; _sas=${2:-unknown}; shift 2
	if [ $# -gt 0 ]; then echo "SERIES-ABORT reason=$_sar $*"; else echo "SERIES-ABORT reason=$_sar"; fi
	series_abort_record reason "$_sar" && series_abort_record stage "$_sas"
}

# series_abort_record KEY VALUE - append one field to this run's abort file, only with this run's token.
series_abort_record() {
	[ -n "${SERIES_ABORT_FILE:-}" ] && [ -n "${SERIES_ABORT_TOKEN:-}" ] && [ -f "$SERIES_ABORT_FILE" ] || return 1
	IFS= read -r _sat < "$SERIES_ABORT_FILE" || return 1
	[ "$_sat" = "token=$SERIES_ABORT_TOKEN" ] || return 1
	printf '%s=%s\n' "$1" "$2" >> "$SERIES_ABORT_FILE"
}

# series_gate_failed FILE - names from the gate's own FAIL lines, never a second list of checks.
series_gate_failed() {
	{
		sed -n 's/^SELFTESTS FAIL .* failed: *//p' "$1" | tail -1 | tr ' ' '\n'
		sed -n 's/^GATE \([^ ]*\) FAIL.*/\1/p' "$1"
		awk '/^GUEST-CONTRACTS-VERDICT FAIL /{for(i=1;i<=NF;i++) if($i ~ /:fail$/) print $i}' "$1"
	} 2>/dev/null | sed '/^$/d' | awk '!_seen[$0]++' | paste -sd' ' -
}
# END_ABORT_REASON
