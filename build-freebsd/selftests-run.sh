#!/bin/sh
# selftests-run.sh - verify build-freebsd/selftests.txt against the host selftest scripts and run the gate rows.
# A selftest nobody decided about is red, not forgotten; selftests.txt is the registry (see its header).
#
# Usage:
#   selftests-run.sh [tree-root]            verify, then run every `gate` row in parallel (own TMPDIR, per-row limit);
#                                           a row its limit stopped below FULL_SHARE of the processor runs once more, alone
#   selftests-run.sh --check [tree-root]    verify only: missing/extra rows, unknown kind, a caller that does not exec it
#   selftests-run.sh --selftest             internal cases: red/hung gate, missing/extra/comment-only row, guest caller, second run
#
# Prints SELFTESTS pass|FAIL run=N failed=N seconds=N [retried=N] for a run, SELFTESTS-CHECK pass|FAIL ... for --check,
# and SELFTESTS-SELFTEST pass|FAIL ... for --selftest. Exit 0 only on green. The node gate runs the fast
# --check wiring; the full parallel run is what stage-gate.sh host_checks invokes. Built-server/guest rows
# (`guest`) and already-wired rows (`script`) are not run by this host runner, but both name a caller that must really
# execute them; `obsolete` names its replacement.
export LC_ALL=C

D=$(cd "$(dirname "$0")" && pwd)

bf_resolve() { # [root] -> directory holding selftests.txt
	if [ -n "$1" ]; then
		if [ -f "$1/selftests.txt" ]; then printf '%s\n' "$1"; return 0; fi
		if [ -f "$1/build-freebsd/selftests.txt" ]; then printf '%s\n' "$1/build-freebsd"; return 0; fi
	fi
	printf '%s\n' "$D"
}

actual_list() { # bf: the four selftest file patterns, sorted unique
	cd "$1" 2>/dev/null || return 1
	for f in *-test.sh *-selftest.sh test-*.sh test-*.py; do
		[ -f "$f" ] && printf '%s\n' "$f"
	done | sort -u
}

# caller_runs BF caller name: 0 only when caller has a non-comment, non-`sh -n` line that EXECUTES name
# (sh/python3/gate_probe with the path, a host_checks quoted "LABEL path/name" argument, or a TEST_BUILD_SH
# assignment whose variable that same caller runs with sh). A mention in a comment, an exclusion/scan list or a
# syntax-check (`sh -n`) does not count.
caller_runs() {
	_cf=$1; _caller=$2; _name=$3
	[ -f "$_cf/$_caller" ] || return 1
	_ere="(^|[;|&(]|[[:space:]])(sh|bash|python3?|gate_probe)([[:space:]]|$)[^;|&)]*$_name|\"[A-Za-z0-9_-]+[[:space:]]+[^\"]*$_name"
	_body=$(sed 's/#.*//' "$_cf/$_caller" 2>/dev/null \
		| grep -vE '(^|[[:space:]])sh[[:space:]]+-n([[:space:]]|$)')
	printf '%s\n' "$_body" | grep -qE "$_ere" && return 0
	# a probe builder handed over by TEST_BUILD_SH: this caller names it and executes that variable here or in the
	# launcher it hands the variable to
	if printf '%s\n' "$_body" | grep -F "TEST_BUILD_SH=" | grep -qF "$_name"; then
		_next=$(printf '%s\n' "$_body" | sed -nE 's/.*sh "\$\{SCRIPT_DIR\}\/([A-Za-z0-9_.-]+\.sh)".*/\1/p' | head -1)
		[ -n "$_next" ] || _next=$_caller
		[ -f "$_cf/$_next" ] || return 1
		sed 's/#.*//' "$_cf/$_next" 2>/dev/null \
			| grep -vE '(^|[[:space:]])sh[[:space:]]+-n([[:space:]]|$)' \
			| grep -qF 'sh "${SCRIPT_DIR}/${TEST_BUILD_SH}"' && return 0
	fi
	return 1
}

# verify BF: print BAD lines and a SELFTESTS-CHECK summary; return 0 when registry matches directory and callers hold.
verify() {
	_bf=$1
	_reg="$_bf/selftests.txt"
	_bad=""
	[ -d "$_bf" ] || { echo "BAD no directory: $_bf"; echo "SELFTESTS-CHECK FAIL no-dir"; return 1; }
	if [ ! -r "$_reg" ]; then echo "BAD unreadable registry: $_reg"; echo "SELFTESTS-CHECK FAIL unreadable"; return 1; fi

	_tmp=$(mktemp -d "${TMPDIR:-/tmp}/selftests-verify.XXXXXX") || { echo "BAD no temp dir"; echo "SELFTESTS-CHECK FAIL tmp"; return 1; }

	actual_list "$_bf" > "$_tmp/actual"
	awk '!/^[[:space:]]*(#|$)/ {print $1}' "$_reg" | sort -u > "$_tmp/regnames"
	awk '!/^[[:space:]]*(#|$)/' "$_reg" > "$_tmp/rows"

	# missing row: a selftest file with no registry line
	while IFS= read -r f; do
		[ -n "$f" ] || continue
		if ! grep -qxF "$f" "$_tmp/regnames"; then
			_bad="$_bad
BAD no registry row for $f"
		fi
	done < "$_tmp/actual"

	# extra row + row shape + caller verification (while-read from a file: runs in this shell, _bad persists)
	while read -r _name _kind _rest; do
		[ -n "$_name" ] || continue
		if [ ! -f "$_bf/$_name" ]; then
			_bad="$_bad
BAD registry row for a missing script: $_name"
			continue
		fi
		case "$_kind" in
		gate)
			case "$_rest" in ''|*[!0-9]*) _bad="$_bad
BAD gate row needs a seconds limit: $_name" ;; esac
			;;
		script|guest)
			_caller=$_rest
			case "$_caller" in
			''|*[!A-Za-z0-9_.-]*)
				_bad="$_bad
BAD $_kind row without one caller: $_name" ;;
			*)
				if [ ! -f "$_bf/$_caller" ]; then
					_bad="$_bad
BAD $_name names caller $_caller which does not exist"
				elif ! caller_runs "$_bf" "$_caller" "$_name"; then
					_bad="$_bad
BAD $_caller does not run $_name (comment, syntax check or mention only)"
				fi ;;
			esac
			;;
		obsolete)
			[ -n "$_rest" ] || _bad="$_bad
BAD obsolete row without a replacement: $_name"
			;;
		*)
			_bad="$_bad
BAD unknown kind '$_kind' for $_name (want gate|script|guest|obsolete)"
			;;
		esac
	done < "$_tmp/rows"

	_regcount=$(wc -l < "$_tmp/rows" | tr -d ' ')
	_actcount=$(wc -l < "$_tmp/actual" | tr -d ' ')
	rm -rf "$_tmp"

	if [ -n "$_bad" ]; then
		printf '%s\n' "$_bad" | sed '/^$/d'
		echo "SELFTESTS-CHECK FAIL registry=$_regcount files=$_actcount"
		return 1
	fi
	echo "SELFTESTS-CHECK pass registry=$_regcount files=$_actcount"
	return 0
}

# the processor meter and its share are those of the guest contracts; PROBE_METER, PROBE_HOST_CC as there
eval "$(sed -n '/^# START_METER$/,/^# END_METER$/p;/^# START_PROCESSOR_SHARE$/,/^# END_PROCESSOR_SHARE$/p' "$D/guest-probe.sh")"

# START_ROW
# run_row NAME SECONDS DIR: one row of $_bf under `timeout -k 5 SECONDS` (which kills the whole test group), DIR its
# empty TMPDIR; DIR/out.log is its output, DIR/rc "<status> <from> <to>" with the seconds of the day it ran.
# A test makes and removes directories, and the gate exports the real ones; a series exports the settings of its run too.
# A row gets none of that, only the tools, an empty build directory of its own and what is named here.
# SELFTESTS_BUILD_DIR names the real build directory, to read only.
run_row() {
	case "$1" in *.py) _interp=python3 ;; *) _interp=sh ;; esac
	mkdir -p "$3/build"
	_from=$(date +%s)
	# first-pass budget normed to the machine's share just before this row:
	# share >= FULL_SHARE or not measured: budget stays SECONDS; below FULL_SHARE:
	# SECONDS*FULL_SHARE/share, capped at SECONDS*5; a row turns red only past
	# this machine-normalised budget.
	_budget=$2
	_share=$(meter_share $((_from - 15)) $_from 2>/dev/null | awk '{print $1}')
	case "$_share" in
		'') _budget=$2 ;;           # not measured: stays SECONDS
		0) _budget=$(( $2 * 5 )) ;; # fully starved: 5x cap
		*)
			if [ "$_share" -lt "$FULL_SHARE" ]; then
				_budget=$(( $2 * FULL_SHARE / _share ))
				_cap=$(( $2 * 5 ))
				[ "$_budget" -gt "$_cap" ] && _budget=$_cap
			fi
			;;
	esac
	( cd "$_bf/.." 2>/dev/null
	  env -i PATH="$PATH" HOME="${HOME:-/}" LC_ALL=C ${CC:+"CC=$CC"} \
	    ${DARLING_VULKAN_DRIVER:+"DARLING_VULKAN_DRIVER=$DARLING_VULKAN_DRIVER"} \
	    TMPDIR="$3" DARLING_BUILD_DIR="$3/build" SELFTESTS_BUILD_DIR="${DARLING_BUILD_DIR:-}" \
	    DARLING_SRC_DIR="${DARLING_SRC_DIR:-$_bf/..}" \
	    timeout -k 5 "$_budget" "$_interp" "$_bf/$1" </dev/null >"$3/out.log" 2>&1 )
	_status=$?
	echo "$_status $_from $(date +%s)" >"$3/rc"
}
# END_ROW

# START_STARVED_ROWS
# A row's seconds are whole-machine seconds, so a retry judged by secs*100/share is fair at any share below full;
# FULL_SHARE (60) is this file's own floor, below the 20th percentile of the meter's share on a free machine (61 of
# 24 readings) and above the 53% that lost a gate row, separating counter noise from a machine short of processor.
FULL_SHARE=60
# starved_rows RUN: of the rows in RUN/entries, those that their limit stopped (timeout says 124, or 137 for its kill)
# while the machine got less than FULL_SHARE percent of its processor go to RUN/again. No other status, no 124 from
# inside a row before its limit, and nothing when more than AGAIN_MOST limits ran out or the meter cannot say.
# RUN/note.<name> says what was measured for every limit that ran out.
starved_rows() {
	_run=$1
	: >"$_run/late"; : >"$_run/again"
	while read -r td name secs; do
		_rc=; read -r _rc _from _to 2>/dev/null <"$td/rc"
		case "$_rc" in 124|137) ;; *) continue ;; esac
		[ $((_to - _from)) -lt "$secs" ] || echo "$td $name $secs $_from $_to" >>"$_run/late"
	done <"$_run/entries"
	_late=$(($(wc -l <"$_run/late")))
	while read -r td name secs _from _to; do
		_said="SELFTESTS-DETAIL $name: out of time after $((_to - _from)) s"
		set -- $(meter_share "$_from" "$_to")
		_share=
		if [ $# -ge 1 ] && [ -n "${1:-}" ]; then
			_share=$1
			_said="$_said, the machine got $_share% of its processor then ($2 samples of $3 ms of work against $4 ms)"
		else
			# the meter gave no reading for those seconds: the row is not measured and does not run again
			_said="$_said, the processor of those seconds is not measured"
		fi
		if [ -n "$_share" ] && [ "$_share" -lt "$FULL_SHARE" ] && [ "$_late" -le "$AGAIN_MOST" ]; then
			# secs are whole-machine seconds; alone on a starved machine the retry gets secs*100/share, capped at
			# secs*5 so a real hang still ends; share 0 is the fully starved case and goes straight to the cap
			if [ "$_share" -eq 0 ]; then
				_again_secs=$(( secs * 5 ))
			else
				_again_secs=$(( secs * 100 / _share ))
				_cap=$(( secs * 5 ))
				[ "$_again_secs" -gt "$_cap" ] && _again_secs=$_cap
			fi
			_said="$_said: not measured, running it again alone, for up to $_again_secs s"
			echo "$td $name $secs $_again_secs" >>"$_run/again"
		fi
		echo "$_said" >"$_run/note.$name"
	done <"$_run/late"
	[ "$_late" -le "$AGAIN_MOST" ] ||
		echo "SELFTESTS-DETAIL $_late rows ran out of time, more than $AGAIN_MOST: none runs again"
}
# END_STARVED_ROWS

# run_gates BF: every gate row in parallel, then, one at a time, those of starved_rows once more; per-test lines and a
# SELFTESTS summary.
run_gates() {
	_bf=$1
	_reg="$_bf/selftests.txt"
	_tmp=$(mktemp -d "${TMPDIR:-/tmp}/selftests-run.XXXXXX") || { echo "SELFTESTS FAIL run=0 failed=0 seconds=0"; return 1; }
	awk '!/^[[:space:]]*(#|$)/' "$_reg" > "$_tmp/rows"
	: > "$_tmp/entries"

	_start=$(date +%s)
	METER_LOG="$_tmp/meter"; METER=${PROBE_METER:-}
	if [ -z "$METER" ]; then
		if "${PROBE_HOST_CC:-cc}" -O2 -o "$_tmp/host-meter" "$D/host-meter.c" >&2; then METER="$_tmp/host-meter"
		else echo "SELFTESTS-DETAIL the processor meter did not build, no row runs again"; fi
	fi
	meter_start
	_pids=
	while read -r name kind secs; do
		[ "$kind" = gate ] || continue
		[ -n "$name" ] || continue
		case "$secs" in ''|*[!0-9]*) secs=10 ;; esac
		td=$(mktemp -d "${TMPDIR:-/tmp}/selftest-$name.XXXXXX") || td="$_tmp/$name"
		run_row "$name" "$secs" "$td" &
		_pids="$_pids $!"
		printf '%s %s %s\n' "$td" "$name" "$secs" >> "$_tmp/entries"
	done < "$_tmp/rows"

	# timeout enforces each limit and kills the group; the rows are waited for by pid, the meter runs on
	[ -z "$_pids" ] || wait $_pids
	starved_rows "$_tmp"
	meter_stop
	# one at a time, each from an empty directory again: the second run is the result of its row
	retried=0
	while read -r td name secs again_secs; do
		rm -rf "${td:?}"; mkdir -m 700 "$td"
		[ -n "$again_secs" ] || again_secs=$secs
		run_row "$name" "$again_secs" "$td"
		retried=$((retried + 1))
	done < "$_tmp/again"

	run=0; failed=0; failed_names=""; skipped=0
	while read -r td name secs; do
		[ -n "$name" ] || continue
		run=$((run + 1))
		_rc=; read -r _rc _ 2>/dev/null <"$td/rc"; [ -n "$_rc" ] || _rc=TIMEOUT
		if [ "$_rc" = 0 ]; then
			cat "$_tmp/note.$name" 2>/dev/null
			# a test that lacks something on this host ends with "<NAME> skip: <reason>"
			_skip=$(tail -1 "$td/out.log" 2>/dev/null | sed -nE 's/^[A-Z0-9-]+ skip: *//p')
			if [ -n "$_skip" ]; then skipped=$((skipped + 1)); echo "GATE $name skip: $_skip"
			else echo "GATE $name pass"; fi
		else
			failed=$((failed + 1))
			failed_names="$failed_names $name"
			{ echo "GATE $name FAIL rc=$_rc"
			  { cat "$_tmp/note.$name"; tail -5 "$td/out.log"; } 2>/dev/null | sed 's/^/    /'; } >> "$_tmp/red"
		fi
		rm -rf "$td"
	done < "$_tmp/entries"
	# the red ones last: a caller that keeps only the end of this output still shows every reason
	[ -s "$_tmp/red" ] && cat "$_tmp/red"
	rm -rf "$_tmp"
	_end=$(date +%s); _secs=$((_end - _start))
	[ "$retried" = 0 ] || _secs="$_secs retried=$retried"
	[ "$skipped" = 0 ] || _secs="$_secs skipped=$skipped"

	if [ "$failed" = 0 ]; then
		echo "SELFTESTS pass run=$run failed=0 seconds=$_secs"
		return 0
	fi
	echo "SELFTESTS FAIL run=$run failed=$failed seconds=$_secs failed:$failed_names"
	return 1
}

# START_SELFTEST_SECOND_RUN
# the cases of the second run, each in a directory of $_root that runs once; adds to _res
selftest_second_run() {
	row() { # dir name seconds, the body from stdin: every run of it is counted in <script>.runs
		mkdir -p "$_root/$1"
		{ echo 'echo run >>"$0.runs"'; cat; } >"$_root/$1/$2"
		echo "$2 gate $3" >>"$_root/$1/selftests.txt"
	}
	runs() { echo $(($(wc -l <"$_root/$1.runs" 2>/dev/null))); }
	gates() { # dir [meter work]; sets _out
		_out=$(FAKE_WORK=${2:-5.000}; run_gates "$_root/$1" 2>&1)
	}
	has() { printf '%s\n' "$_out" | grep -qF -- "$1"; }
	# out of time on its first run only; the second one must not find what the first left in TMPDIR
	row mix once-test.sh 1 <<'EOT'
[ $(($(wc -l <"$0.runs"))) != 1 ] || { : >"$TMPDIR/left"; exec sleep 20; }
[ ! -e "$TMPDIR/left" ]
EOT
	echo 'exec sleep 20' | row mix stuck-test.sh 1
	echo 'exit 3' | row mix wrong-test.sh 20
	echo 'exit 124' | row mix own-124-test.sh 20
	gates mix
	has "GATE once-test.sh pass" && [ "$(runs mix/once-test.sh)" = 2 ] && has " retried=2" &&
		has "once-test.sh: out of time after " && has "the machine got 20% of its processor then (" &&
		_res="$_res starved=ok" || _res="$_res starved=BAD"
	has "GATE stuck-test.sh FAIL rc=124" && [ "$(runs mix/stuck-test.sh)" = 2 ] &&
		has "SELFTESTS FAIL run=4 failed=3 " && _res="$_res twice=ok" || _res="$_res twice=BAD"
	has "GATE wrong-test.sh FAIL rc=3" && has "GATE own-124-test.sh FAIL rc=124" &&
		[ "$(runs mix/wrong-test.sh) $(runs mix/own-124-test.sh)" = "1 1" ] && _res="$_res answer=ok" || _res="$_res answer=BAD"

	echo 'exec sleep 20' | row healthy slow-test.sh 1
	gates healthy 1.000
	has "GATE slow-test.sh FAIL rc=124" && [ "$(runs healthy/slow-test.sh)" = 1 ] && ! has "retried=" &&
		has "the machine got 100% of its processor then (" && _res="$_res healthy=ok" || _res="$_res healthy=BAD"
	echo 'exec sleep 20' | row unmeasured slow-test.sh 1
	PROBE_METER=true; gates unmeasured; PROBE_METER="$_root/meter"
	has "GATE slow-test.sh FAIL rc=124" && [ "$(runs unmeasured/slow-test.sh)" = 1 ] &&
		has "the processor of those seconds is not measured" && _res="$_res unmeasured=ok" || _res="$_res unmeasured=BAD"

	_n=0
	while [ "$_n" -le "$AGAIN_MOST" ]; do
		echo 'exec sleep 20' | row many "many$_n-test.sh" 1; _n=$((_n + 1))
	done
	gates many
	has "$_n rows ran out of time, more than $AGAIN_MOST: none runs again" && ! has "retried=" &&
		[ "$(runs many/many0-test.sh)" = 1 ] && _res="$_res many=ok" || _res="$_res many=BAD"

	# the repeat limit is the first-pass limit scaled by the measured share, capped at 5x
	row slow3 needs3-test.sh 1 <<'EOT'
[ $(($(wc -l <"$0.runs"))) != 1 ] || exec sleep 20
sleep 3
EOT
	gates slow3
	has "GATE needs3-test.sh pass" && [ "$(runs slow3/needs3-test.sh)" = 2 ] && has " retried=1" &&
		has "the machine got 20% of its processor then (" && has "for up to 5 s" &&
		_res="$_res share20=ok" || _res="$_res share20=BAD"
	row mid mid-test.sh 2 <<'EOT'
[ $(($(wc -l <"$0.runs"))) != 1 ] || exec sleep 20
exit 0
EOT
	gates mid 2.2
	has "GATE mid-test.sh pass" && [ "$(runs mid/mid-test.sh)" = 2 ] && has " retried=1" &&
		has "the machine got 45% of its processor then (" && has "for up to 4 s" &&
		_res="$_res share45=ok" || _res="$_res share45=BAD"
	echo 'exec sleep 20' | row edge edge50-test.sh 1
	gates edge 2.0
	has "GATE edge50-test.sh FAIL rc=124" && [ "$(runs edge/edge50-test.sh)" = 2 ] && has " retried=1" &&
		has "the machine got 50% of its processor then (" && has "for up to 2 s" &&
		_res="$_res share50=ok" || _res="$_res share50=BAD"

	# 53% is below FULL_SHARE: a row that needs more than its first-pass limit passes on the scaled retry
	row edge53 needs4-test.sh 3 <<'EOT'
[ $(($(wc -l <"$0.runs"))) != 1 ] || exec sleep 20
sleep 4
EOT
	gates edge53 1.88
	has "GATE needs4-test.sh pass" && [ "$(runs edge53/needs4-test.sh)" = 2 ] && has " retried=1" &&
		has "the machine got 53% of its processor then (" && has "for up to 5 s" &&
		_res="$_res share53=ok" || _res="$_res share53=BAD"

	# just above FULL_SHARE is ordinary counter noise: no retry
	echo 'exec sleep 20' | row justabove justabove-test.sh 1
	gates justabove 1.63
	has "GATE justabove-test.sh FAIL rc=124" && [ "$(runs justabove/justabove-test.sh)" = 1 ] && ! has "retried=" &&
		has "the machine got 61% of its processor then (" && _res="$_res share61=ok" || _res="$_res share61=BAD"

	# a real hang at 53% is still red after two runs
	echo 'exec sleep 20' | row hung53 stuck53-test.sh 1
	gates hung53 1.88
	has "GATE stuck53-test.sh FAIL rc=124" && [ "$(runs hung53/stuck53-test.sh)" = 2 ] && has " retried=1" &&
		has "the machine got 53% of its processor then (" && has "for up to 1 s" &&
		_res="$_res hung53=ok" || _res="$_res hung53=BAD"

	# share 0 is the hungriest machine: the reading is real and the row retries at the 5x cap, not as no measurement
	echo 'exec sleep 20' | row zero zero-test.sh 1
	gates zero 200
	has "GATE zero-test.sh FAIL rc=124" && [ "$(runs zero/zero-test.sh)" = 2 ] && has " retried=1" &&
		has "the machine got 0% of its processor then (" && has "for up to 5 s" &&
		_res="$_res share0=ok" || _res="$_res share0=BAD"

	# first-pass budget: share >= FULL_SHARE keeps SECONDS; below, SECONDS*FULL_SHARE/share capped at SECONDS*5
	echo 'exec sleep 20' | row eight eighty-test.sh 1
	gates eight 1.25
	has "GATE eighty-test.sh FAIL rc=124" && [ "$(runs eight/eighty-test.sh)" = 1 ] && ! has "retried=" &&
		_res="$_res eight=ok" || _res="$_res eight=BAD"
	echo 'exec sleep 20' | row thirty thirty-test.sh 1
	gates thirty 3.34
	has "GATE thirty-test.sh FAIL rc=124" && [ "$(runs thirty/thirty-test.sh)" = 2 ] && has " retried=1" &&
		_res="$_res thirty=ok" || _res="$_res thirty=BAD"

	# the choice itself, from statuses written by hand: each row took 3 s of a starved machine, its limit is 2 s but for one
	mkdir -p "$_root/pick"
	_now=$(date +%s)
	awk -v now="$_now" 'BEGIN {
		for (i = 0; i < 1000; i++) printf "%.3f 1.000 0.000\n", now - 100000 + i / 10
		for (i = -500; i <= 0; i++) printf "%.3f 5.000 0.000\n", now + i / 50
	}' >"$_root/pick/lines"
	: >"$_root/pick/entries"
	for _case in "124 2" "137 2" "0 2" "1 2" "3 2" "139 2" "124 4"; do
		set -- $_case; _td="$_root/pick/$1-$2"
		mkdir -p "$_td"; echo "$1 $((_now - 3)) $_now" >"$_td/rc"; echo "$_td $1-$2 $2" >>"$_root/pick/entries"
	done
	(METER_LOG="$_root/pick/lines"; starved_rows "$_root/pick") >/dev/null
	[ "$(awk '{ printf "%s ", $2 }' "$_root/pick/again")" = "124-2 137-2 " ] && _res="$_res pick=ok" || _res="$_res pick=BAD"

	# the meter of the tree: built, there while the rows run, gone with the run
	mkdir -p "$_root/tree-meter-tmp"
	row tree-meter seen-test.sh 20 <<'EOT'
pgrep -f "${0%/tree-meter/*}/tree-meter-tmp/selftests-run[.][^/]*/host-meter" >"$0.pid"
EOT
	_out=$(PROBE_METER=; TMPDIR="$_root/tree-meter-tmp"; export TMPDIR; run_gates "$_root/tree-meter" 2>&1)
	_pid=$(cat "$_root/tree-meter/seen-test.sh.pid" 2>/dev/null)
	has "GATE seen-test.sh pass" && [ -n "$_pid" ] && ! kill -0 "$_pid" 2>/dev/null &&
		_res="$_res meter=ok" || _res="$_res meter=BAD"
}
# END_SELFTEST_SECOND_RUN

selftest() {
	_root=$(mktemp -d "${TMPDIR:-/tmp}/selftests-selftest.XXXXXX") || { echo "SELFTESTS-SELFTEST FAIL no-tmp"; exit 1; }
	_res=""
	# the lines of host-meter.c around now, after a run at 1.00 ms: FAKE_WORK=5.000 is a fifth of the processor
	cat >"$_root/meter" <<'EOT'
#!/bin/sh
awk -v now="$(date +%s)" -v work="$FAKE_WORK" 'BEGIN {
	for (i = 0; i < 1000; i++) printf "%.3f 1.000 0.000\n", now - 100000 + i / 10
	for (i = -500; i < 3000; i++) printf "%.3f %s 0.000\n", now + i / 50, work
}'
EOT
	chmod +x "$_root/meter"
	PROBE_METER="$_root/meter"; FAKE_WORK=1.000; export PROBE_METER FAKE_WORK
	# missing row: an actual selftest with no registry line
	mkdir -p "$_root/missing"; printf '#!/bin/sh\ntrue\n' > "$_root/missing/orphan-test.sh"; chmod +x "$_root/missing/orphan-test.sh"
	: > "$_root/missing/selftests.txt"
	verify "$_root/missing" 2>&1 | grep -q "no registry row for orphan-test.sh" && _res="$_res missing=ok" || _res="$_res missing=BAD"
	# extra row: registry names a script that does not exist
	mkdir -p "$_root/extra"; echo "ghost-test.sh gate 10" > "$_root/extra/selftests.txt"
	verify "$_root/extra" 2>&1 | grep -q "missing script: ghost-test.sh" && _res="$_res extra=ok" || _res="$_res extra=BAD"
	# comment-only caller: a script row whose caller only mentions the test in a comment is red
	mkdir -p "$_root/comment"; : > "$_root/comment/cmt-test.sh"
	printf '#!/bin/sh\n# sh "$HERE/cmt-test.sh"\n' > "$_root/comment/run-cmt.sh"; chmod +x "$_root/comment/run-cmt.sh"
	echo "cmt-test.sh script run-cmt.sh" > "$_root/comment/selftests.txt"
	verify "$_root/comment" 2>&1 | grep -q "does not run cmt-test.sh" && _res="$_res comment=ok" || _res="$_res comment=BAD"
	# a guest row without a caller is red; with one whose caller executes it it is green; mention only is red again
	mkdir -p "$_root/guest"
	: > "$_root/guest/g-test.sh"
	printf '#!/bin/sh\nsh "$HERE/g-test.sh"\n' > "$_root/guest/run-g.sh"; chmod +x "$_root/guest/run-g.sh"
	echo "g-test.sh guest" > "$_root/guest/selftests.txt"
	verify "$_root/guest" 2>&1 | grep -q "BAD guest row without one caller: g-test.sh" && _res="$_res guest-nocaller=ok" || _res="$_res guest-nocaller=BAD"
	echo "g-test.sh guest run-g.sh" > "$_root/guest/selftests.txt"
	verify "$_root/guest" 2>&1 | grep -q "SELFTESTS-CHECK pass" && _res="$_res guest-caller=ok" || _res="$_res guest-caller=BAD"
	printf '#!/bin/sh\n# sh "$HERE/g-test.sh"\n' > "$_root/guest/run-g.sh"
	verify "$_root/guest" 2>&1 | grep -q "does not run g-test.sh" && _res="$_res guest-mention=ok" || _res="$_res guest-mention=BAD"
	# a probe builder handed over by TEST_BUILD_SH, directly or through its launcher
	mkdir -p "$_root/indirect"
	: > "$_root/indirect/built-test.sh"
	printf '#!/bin/sh\nTEST_BUILD_SH=built-test.sh\nsh "${SCRIPT_DIR}/launcher.sh"\n' > "$_root/indirect/outer.sh"
	printf '#!/bin/sh\nsh "${SCRIPT_DIR}/${TEST_BUILD_SH}"\n' > "$_root/indirect/launcher.sh"
	printf '#!/bin/sh\nTEST_BUILD_SH="${TEST_BUILD_SH:-built-test.sh}"\nsh "${SCRIPT_DIR}/${TEST_BUILD_SH}"\n' > "$_root/indirect/inner.sh"
	echo "built-test.sh script outer.sh" > "$_root/indirect/selftests.txt"
	verify "$_root/indirect" 2>&1 | grep -q "SELFTESTS-CHECK pass" && _res="$_res indirect-outer=ok" || _res="$_res indirect-outer=BAD"
	echo "built-test.sh script inner.sh" > "$_root/indirect/selftests.txt"
	verify "$_root/indirect" 2>&1 | grep -q "SELFTESTS-CHECK pass" && _res="$_res indirect-inner=ok" || _res="$_res indirect-inner=BAD"
	# red gate: a failing gate row must be reported FAIL
	mkdir -p "$_root/red"; printf '#!/bin/sh\nexit 3\n' > "$_root/red/bad-test.sh"; chmod +x "$_root/red/bad-test.sh"
	echo "bad-test.sh gate 10" > "$_root/red/selftests.txt"
	run_gates "$_root/red" 2>&1 | grep -q "GATE bad-test.sh FAIL" && _res="$_res red=ok" || _res="$_res red=BAD"
	# the paths of the caller: a row that removes what the environment names must not reach the real directories
	mkdir -p "$_root/paths" "$_root/real/build" "$_root/real/overlay"
	printf '#!/bin/sh\nrm -rf "${DARLING_BUILD_DIR:-/nonexistent}" "${DARLING_OVERLAY:-/nonexistent}"\n[ -z "$EXPECT_MLDR_MD5" ]\n' > "$_root/paths/rm-test.sh"
	echo "rm-test.sh gate 10" > "$_root/paths/selftests.txt"
	(DARLING_BUILD_DIR="$_root/real/build"; DARLING_OVERLAY="$_root/real/overlay"; EXPECT_MLDR_MD5=run
	 export DARLING_BUILD_DIR DARLING_OVERLAY EXPECT_MLDR_MD5
	 run_gates "$_root/paths") >"$_root/paths/out" 2>&1
	grep -q "GATE rm-test.sh pass" "$_root/paths/out" && [ -d "$_root/real/build" ] && [ -d "$_root/real/overlay" ] && _res="$_res paths=ok" || _res="$_res paths=BAD"
	# hung gate: a sleeping gate row (limit 1) is group-killed by timeout, reported FAIL, and no sleep child survives
	mkdir -p "$_root/hung"; printf '#!/bin/sh\nsleep 30 &\necho $! > "${0%%/*}/child"\nwait\n' > "$_root/hung/hang-test.sh"; chmod +x "$_root/hung/hang-test.sh"
	echo "hang-test.sh gate 1" > "$_root/hung/selftests.txt"
	_hout=$(run_gates "$_root/hung" 2>&1)
	echo "$_hout" | grep -qE "hang-test.sh (FAIL|TIMEOUT)|TIMEOUT" && _g=ok || _g=BAD
	_child=$(cat "$_root/hung/child" 2>/dev/null)
	if [ -z "$_child" ] || kill -0 "$_child" 2>/dev/null; then _g="$_g BAD-still-running"; fi
	case "$_g" in *BAD*) _res="$_res hung=BAD";; *) _res="$_res hung=ok";; esac
	mkdir -p "$_root/skip"
	echo 'echo "AWAY skip: no driver here"' >"$_root/skip/away-test.sh"
	echo 'echo "HERE pass skip: 0"' >"$_root/skip/here-test.sh"
	printf '%s gate 20\n' away-test.sh here-test.sh >"$_root/skip/selftests.txt"
	_hout=$(run_gates "$_root/skip" 2>&1)
	case "$_hout" in
	*"GATE away-test.sh skip: no driver here"*"GATE here-test.sh pass"*"SELFTESTS pass"*" skipped=1"*) _res="$_res skip=ok" ;;
	*) _res="$_res skip=BAD" ;;
	esac
	selftest_second_run
	rm -rf "$_root"
	case "$_res" in *BAD*) echo "SELFTESTS-SELFTEST FAIL$_res"; exit 1 ;; esac
	echo "SELFTESTS-SELFTEST pass$_res"
	exit 0
}

MODE=run
ROOT=""
for a in "$@"; do
	case "$a" in
	--check) MODE=check ;;
	--selftest) MODE=selftest ;;
	-h|--help) MODE=help ;;
	*) ROOT=$a ;;
	esac
done

case "$MODE" in
help)
	sed -n '2,17p' "$0"
	exit 0
	;;
selftest)
	selftest
	;;
check)
	BF=$(bf_resolve "$ROOT")
	verify "$BF"
	exit $?
	;;
run)
	BF=$(bf_resolve "$ROOT")
	verify "$BF" || exit 1
	run_gates "$BF"
	exit $?
	;;
esac
