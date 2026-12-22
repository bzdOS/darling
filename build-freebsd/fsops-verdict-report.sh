#!/bin/sh
# fsops-verdict-report.sh - read an fsops-probe log and report its verdict (sourced).
# Used by run-fsops-probe.sh and by flaky-gate-guard.sh, so the guard exercises the
# same code the run does.
# START_FSOPS_VERDICT_REPORT
# Contract: fsops_verdict_report <log> prints the FSOPS-INFO/BAD detail lines and the
# first FSOPS-VERDICT line found ANYWHERE in the log, returns 0 when that verdict says
# pass and 1 otherwise. The line is not anchored: guest output can precede the verdict
# on the same line (measured: 'FSOPS-VERDICT FAIL n=0' while the log held 'pass n=27').
# No verdict at all: a synthetic FAIL line with the first fatal line, the log's
# bytes=, mtime= (epoch) and prefix_files= (files in its directory whose name starts
# with its prefix, the basename up to the first '.', itself included), plus the log
# tail. FSOPS_FAIL_LOG, when the caller saved a copy, is printed as saved=<path>.
fsops_verdict_report() {
	_fvr_log=$1
	_fvr_v=$(grep -a 'FSOPS-VERDICT' "$_fvr_log" 2>/dev/null | head -1)
	if [ -n "$_fvr_v" ]; then
		grep -a "^FSOPS-T .* BAD\|^FSOPS-INFO" "$_fvr_log" | head -12
		printf '%s\n' "$_fvr_v"
		printf '%s\n' "$_fvr_v" | grep -q 'FSOPS-VERDICT pass'
		return $?
	fi
	_fvr_bytes=missing; _fvr_mtime=missing
	if [ -f "$_fvr_log" ]; then
		_fvr_bytes=$(wc -c < "$_fvr_log" | tr -d ' ')
		_fvr_mtime=$(stat -f %m "$_fvr_log" 2>/dev/null || echo '?')
	fi
	_fvr_prefix=${_fvr_log##*/}; _fvr_prefix=${_fvr_prefix%%.*}
	_fvr_prefix_files=0
	for _fvr_f in "$(dirname "$_fvr_log")/$_fvr_prefix"*; do
		[ -f "$_fvr_f" ] && _fvr_prefix_files=$((_fvr_prefix_files + 1))
	done
	echo "FSOPS-VERDICT FAIL n=0 bad=? [no verdict: $(grep -aE "FATAL signal|Terminating due to uncaught" "$_fvr_log" 2>/dev/null | head -1 | cut -c1-120)] log=$_fvr_log bytes=$_fvr_bytes mtime=$_fvr_mtime prefix_files=$_fvr_prefix_files${FSOPS_FAIL_LOG:+ saved=$FSOPS_FAIL_LOG}"
	tail -3 "$_fvr_log" 2>/dev/null
	return 1
}
# END_FSOPS_VERDICT_REPORT
