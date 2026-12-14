#!/bin/sh
# fsops-verdict-report.sh - read an fsops-probe log and report its verdict (sourced).
# Used by run-fsops-probe.sh and by flaky-gate-guard.sh, so the guard exercises the
# same code the run does.
# START_FSOPS_VERDICT_REPORT
# Contract: fsops_verdict_report <log> prints the FSOPS-INFO/BAD detail lines and the
# first FSOPS-VERDICT line found ANYWHERE in the log, returns 0 when that verdict says
# pass and 1 otherwise. The line is not anchored: guest output can precede the verdict
# on the same line (measured: 'FSOPS-VERDICT FAIL n=0' while the log held 'pass n=27').
# No verdict at all: a synthetic FAIL line with the first fatal line, plus the log tail.
fsops_verdict_report() {
	_fvr_log=$1
	_fvr_v=$(grep -a 'FSOPS-VERDICT' "$_fvr_log" 2>/dev/null | head -1)
	if [ -n "$_fvr_v" ]; then
		grep -a "^FSOPS-T .* BAD\|^FSOPS-INFO" "$_fvr_log" | head -12
		printf '%s\n' "$_fvr_v"
		printf '%s\n' "$_fvr_v" | grep -q 'FSOPS-VERDICT pass'
		return $?
	fi
	echo "FSOPS-VERDICT FAIL n=0 bad=? [no verdict: $(grep -aE "FATAL signal|Terminating due to uncaught" "$_fvr_log" 2>/dev/null | head -1 | cut -c1-120)] log=$_fvr_log"
	tail -3 "$_fvr_log" 2>/dev/null
	return 1
}
# END_FSOPS_VERDICT_REPORT
