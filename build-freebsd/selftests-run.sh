#!/bin/sh
# selftests-run.sh - verify build-freebsd/selftests.txt against the host selftest scripts and run the gate rows.
# A selftest nobody decided about is red, not forgotten; selftests.txt is the registry (see its header).
#
# Usage:
#   selftests-run.sh [tree-root]            verify, then run every `gate` row in parallel (own TMPDIR, per-row limit)
#   selftests-run.sh --check [tree-root]    verify only: missing/extra rows, unknown kind, a script caller that does not exec it
#   selftests-run.sh --selftest             internal cases: red/hung gate, missing/extra/comment-only-caller row
#
# Prints SELFTESTS pass|FAIL run=N failed=N seconds=N for a run, SELFTESTS-CHECK pass|FAIL ... for --check,
# and SELFTESTS-SELFTEST pass|FAIL ... for --selftest. Exit 0 only on green. The node gate runs the fast
# --check wiring; the full parallel run is what stage-gate.sh host_checks invokes. Guest/build/server rows
# (`guest`) and already-wired rows (`script`) are documented, not run by this host runner.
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
# (sh/python3/gate_probe with the path, or a host_checks quoted "LABEL path/name" argument). A mention in a
# comment, an exclusion/scan list or a syntax-check (`sh -n`) does not count.
caller_runs() {
	_cf=$1; _caller=$2; _name=$3
	[ -f "$_cf/$_caller" ] || return 1
	_ere="(^|[;|&(]|[[:space:]])(sh|bash|python3?|gate_probe)([[:space:]]|$)[^;|&)]*$_name|\"[A-Za-z0-9_-]+[[:space:]]+[^\"]*$_name"
	sed 's/#.*//' "$_cf/$_caller" 2>/dev/null \
		| grep -vE '(^|[[:space:]])sh[[:space:]]+-n([[:space:]]|$)' \
		| grep -qE "$_ere"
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
		script)
			_caller=$_rest
			if [ -z "$_caller" ]; then
				_bad="$_bad
BAD script row without a caller: $_name"
			elif [ ! -f "$_bf/$_caller" ]; then
				_bad="$_bad
BAD $_name names caller $_caller which does not exist"
			elif ! caller_runs "$_bf" "$_caller" "$_name"; then
				_bad="$_bad
BAD $_caller does not run $_name (comment, syntax check or mention only)"
			fi
			;;
		guest|obsolete)
			[ -n "$_rest" ] || _bad="$_bad
BAD $_kind row without a reason/replacement: $_name"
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

# run_gates BF: every gate row in parallel under `timeout -k 5 <limit>` (which kills the whole test group),
# own TMPDIR; one wait reaps them; per-test lines and a SELFTESTS summary.
# A test makes and removes directories, and the gate exports the real ones: a row gets an empty build directory of its
# own and none of the other paths. SELFTESTS_BUILD_DIR names the real build directory, to read only.
run_gates() {
	_bf=$1
	_reg="$_bf/selftests.txt"
	_tmp=$(mktemp -d "${TMPDIR:-/tmp}/selftests-run.XXXXXX") || { echo "SELFTESTS FAIL run=0 failed=0 seconds=0"; return 1; }
	awk '!/^[[:space:]]*(#|$)/' "$_reg" > "$_tmp/rows"
	: > "$_tmp/entries"

	_start=$(date +%s)
	while read -r name kind secs; do
		[ "$kind" = gate ] || continue
		[ -n "$name" ] || continue
		case "$secs" in ''|*[!0-9]*) secs=10 ;; esac
		case "$name" in *.py) interp=python3 ;; *) interp=sh ;; esac
		td=$(mktemp -d "${TMPDIR:-/tmp}/selftest-$name.XXXXXX") || td="$_tmp/$name"
		mkdir -p "$td/build"
		( cd "$_bf/.." 2>/dev/null
		  env -u DARLING_OVERLAY -u DARLING_INSTALLED_LIBEXEC -u DARLING_BACKUP_DIR -u DARLING_LOCK_HELD -u KEEPONE_ROOT \
		    -u STAGED_OVERLAY -u OVERLAY -u BUILD -u STAGE_GATE_KEEP_STAGED -u PROBE_ENV \
		    TMPDIR="$td" DARLING_BUILD_DIR="$td/build" SELFTESTS_BUILD_DIR="${DARLING_BUILD_DIR:-}" \
		    DARLING_SRC_DIR="${DARLING_SRC_DIR:-$_bf/..}" \
		    timeout -k 5 "$secs" "$interp" "$_bf/$name" </dev/null >"$td/out.log" 2>&1
		  echo $? >"$td/rc" ) &
		printf '%s %s\n' "$td" "$name" >> "$_tmp/entries"
	done < "$_tmp/rows"

	# timeout enforces each limit and kills the group; a single wait reaps every test subshell
	wait

	run=0; failed=0; failed_names=""
	while read -r td name; do
		[ -n "$name" ] || continue
		run=$((run + 1))
		_rc=$(cat "$td/rc" 2>/dev/null); [ -z "$_rc" ] && _rc=TIMEOUT
		if [ "$_rc" = 0 ]; then
			echo "GATE $name pass"
		else
			failed=$((failed + 1))
			failed_names="$failed_names $name"
			{ echo "GATE $name FAIL rc=$_rc"; tail -5 "$td/out.log" 2>/dev/null | sed 's/^/    /'; } >> "$_tmp/red"
		fi
		rm -rf "$td"
	done < "$_tmp/entries"
	# the red ones last: a caller that keeps only the end of this output still shows every reason
	[ -s "$_tmp/red" ] && cat "$_tmp/red"
	rm -rf "$_tmp"
	_end=$(date +%s); _secs=$((_end - _start))

	if [ "$failed" = 0 ]; then
		echo "SELFTESTS pass run=$run failed=0 seconds=$_secs"
		return 0
	fi
	echo "SELFTESTS FAIL run=$run failed=$failed seconds=$_secs failed:$failed_names"
	return 1
}

selftest() {
	_root=$(mktemp -d "${TMPDIR:-/tmp}/selftests-selftest.XXXXXX") || { echo "SELFTESTS-SELFTEST FAIL no-tmp"; exit 1; }
	_res=""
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
	# red gate: a failing gate row must be reported FAIL
	mkdir -p "$_root/red"; printf '#!/bin/sh\nexit 3\n' > "$_root/red/bad-test.sh"; chmod +x "$_root/red/bad-test.sh"
	echo "bad-test.sh gate 10" > "$_root/red/selftests.txt"
	run_gates "$_root/red" 2>&1 | grep -q "GATE bad-test.sh FAIL" && _res="$_res red=ok" || _res="$_res red=BAD"
	# the paths of the caller: a row that removes what the environment names must not reach the real directories
	mkdir -p "$_root/paths" "$_root/real/build" "$_root/real/overlay"
	printf '#!/bin/sh\nrm -rf "${DARLING_BUILD_DIR:-/nonexistent}" "${DARLING_OVERLAY:-/nonexistent}"\n' > "$_root/paths/rm-test.sh"
	echo "rm-test.sh gate 10" > "$_root/paths/selftests.txt"
	(DARLING_BUILD_DIR="$_root/real/build"; DARLING_OVERLAY="$_root/real/overlay"; export DARLING_BUILD_DIR DARLING_OVERLAY
	 run_gates "$_root/paths") >/dev/null 2>&1
	[ -d "$_root/real/build" ] && [ -d "$_root/real/overlay" ] && _res="$_res paths=ok" || _res="$_res paths=BAD"
	# hung gate: a sleeping gate row (limit 1) is group-killed by timeout, reported FAIL, and no sleep child survives
	mkdir -p "$_root/hung"; printf '#!/bin/sh\nsleep 30 &\necho $! > "${0%%/*}/child"\nwait\n' > "$_root/hung/hang-test.sh"; chmod +x "$_root/hung/hang-test.sh"
	echo "hang-test.sh gate 1" > "$_root/hung/selftests.txt"
	_hout=$(run_gates "$_root/hung" 2>&1)
	echo "$_hout" | grep -qE "hang-test.sh (FAIL|TIMEOUT)|TIMEOUT" && _g=ok || _g=BAD
	_child=$(cat "$_root/hung/child" 2>/dev/null)
	if [ -z "$_child" ] || kill -0 "$_child" 2>/dev/null; then _g="$_g BAD-still-running"; fi
	case "$_g" in *BAD*) _res="$_res hung=BAD";; *) _res="$_res hung=ok";; esac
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
	sed -n '2,16p' "$0"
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
