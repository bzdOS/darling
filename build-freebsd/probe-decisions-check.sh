#!/bin/sh
# probe-decisions-check.sh - a probe which nobody decided about is red, not forgotten.
# Every tests/src/*probe.c, .m or .cpp is a row of guest-contracts.txt or a line of probe-decisions.txt, and every
# line of the latter is about a probe that exists. The format of the lines is in probe-decisions.txt.
# Usage: probe-decisions-check.sh [tree-root] | --selftest
# Prints one line, PROBE-DECISIONS pass|FAIL ... (PROBE-DECISIONS-SELFTEST for --selftest); exit 0 on pass.
export LC_ALL=C

check() { # <tree-root>
	_src=$1/tests/src; _bf=$1/build-freebsd
	for _f in "$_bf/guest-contracts.txt" "$_bf/probe-decisions.txt" "$_bf/stage-gate.sh"; do
		[ -r "$_f" ] || { echo "PROBE-DECISIONS FAIL unreadable: $_f"; return 1; }
	done
	_out=$({
		for _f in "$_src"/*probe.c "$_src"/*probe.m "$_src"/*probe.cpp; do
			[ -f "$_f" ] && { _b=${_f##*/}; echo "P ${_b%.*}"; }
		done
		awk '!/^[ \t]*(#|$)/ { print "L " $1 }' "$_bf/guest-contracts.txt"
		awk '!/^[ \t]*(#|$)/ { print "D " $0 }' "$_bf/probe-decisions.txt"
	} | awk '
		function bad(text) { print "BAD " text }
		$1 == "P" { probe[$2] = 1; probes++ }
		$1 == "L" { listed[$2] = 1 }
		$1 == "D" {
			if ($2 in kind) bad("two lines for " $2)
			kind[$2] = $3; arg[$2] = $4; words[$2] = NF - 3
		}
		END {
			if (!probes) bad("no probes found")
			for (p in probe) {
				if (p in listed) rows++
				else if (!(p in kind)) bad("no decision for " p)
			}
			for (p in kind) {
				k = kind[p]
				if (!(p in probe)) bad("line for a probe that does not exist: " p)
				else if (k != "gate" && k != "script" && k != "waits" && k != "manual" && k != "duplicate") bad("unknown kind for " p ": " k)
				else if (words[p] < 1) bad("nothing after the kind of " p)
				else if (p in listed) bad("in guest-contracts.txt and also decided as " k ": " p)
				else if (k == "duplicate" && (!(arg[p] in probe) || arg[p] == p || kind[arg[p]] == "duplicate")) bad(p " cannot be a duplicate of " arg[p])
				else if (k == "gate" || k == "script") print "REF " p " " k " " arg[p]
				if (k == "waits") waiting++
			}
			print "SUM probes=" probes + 0 " listed=" rows + 0 " waiting=" waiting + 0
		}')
	_bad=$(printf '%s\n' "$_out" | sed -n 's/^BAD //p' | sort)
	# a script named by a line has to be there and to name the probe; a gate script has to be called by the gate
	_refs=$(printf '%s\n' "$_out" | sed -n 's/^REF //p')
	_gate=$(grep -v '^[[:space:]]*#' "$_bf/stage-gate.sh")
	while read -r _p _k _s; do
		[ -n "$_p" ] || continue
		if ! grep -qF -- "$_p" "$_bf/$_s" 2>/dev/null; then
			_bad="$_bad
$_s does not name $_p"
		elif [ "$_k" = gate ]; then
			case "$_gate" in *"$_s"*) ;; *) _bad="$_bad
stage-gate.sh does not call $_s ($_p)" ;; esac
		fi
	done <<REFS
$_refs
REFS
	_bad=$(printf '%s\n' "$_bad" | sed '/^$/d')
	_sum=$(printf '%s\n' "$_out" | sed -n 's/^SUM //p')
	[ -n "$_sum" ] || { echo "PROBE-DECISIONS FAIL the check itself did not run"; return 1; }
	if [ -z "$_bad" ]; then echo "PROBE-DECISIONS pass $_sum"; return 0; fi
	echo "PROBE-DECISIONS FAIL $(printf '%s\n' "$_bad" | tr '\n' ';')"
	return 1
}

selftest() {
	T=$(mktemp -d "${TMPDIR:-/tmp}/probe-decisions.XXXXXX") || { echo "PROBE-DECISIONS-SELFTEST FAIL mktemp"; return 1; }
	trap 'rm -rf "$T"' EXIT INT TERM HUP
	_failed=; _n=0
	fresh() {
		rm -rf "$T/t"; mkdir -p "$T/t/tests/src" "$T/t/build-freebsd"
		: >"$T/t/tests/src/a-probe.c"; : >"$T/t/tests/src/b-probe.c"; : >"$T/t/tests/src/c-probe.m"
		: >"$T/t/tests/src/d-probe.cpp"; : >"$T/t/tests/src/e-probe-helper.cpp"
		printf '# a list\na-probe 60\n' >"$T/t/build-freebsd/guest-contracts.txt"
		printf 'b-probe gate b.sh\nc-probe duplicate a-probe\nd-probe waits later\n' >"$T/t/build-freebsd/probe-decisions.txt"
		printf '# b.sh\nsh "$HERE/b.sh"\n' >"$T/t/build-freebsd/stage-gate.sh"
		echo 'run b-probe' >"$T/t/build-freebsd/b.sh"
	}
	expect() { # <name> <text the output must hold> <pass|FAIL>
		_n=$((_n + 1)); _o=$(check "$T/t"); _rc=$?
		case "$3:$_rc" in pass:0|FAIL:1) ;; *) _failed="$_failed $1"; return ;; esac
		case "$_o" in "PROBE-DECISIONS $3 "*"$2"*) ;; *) _failed="$_failed $1" ;; esac
	}
	fresh; expect green "probes=4 listed=1 waiting=1" pass
	fresh; echo 'd-probe 60' >>"$T/t/build-freebsd/guest-contracts.txt"; expect waits-no-more "also decided as waits: d-probe" FAIL
	sed '/^d-probe/d' "$T/t/build-freebsd/probe-decisions.txt" >"$T/d" && cp "$T/d" "$T/t/build-freebsd/probe-decisions.txt"
	expect row-added "listed=2 waiting=0" pass
	fresh; : >"$T/t/tests/src/new-probe.c"; expect new-probe "no decision for new-probe" FAIL
	fresh; rm "$T/t/tests/src/d-probe.cpp"; expect gone "does not exist: d-probe" FAIL
	fresh; echo 'a-probe manual why' >>"$T/t/build-freebsd/probe-decisions.txt"; expect twice-decided "also decided as manual: a-probe" FAIL
	fresh; echo 'd-probe manual why' >>"$T/t/build-freebsd/probe-decisions.txt"; expect two-lines "two lines for d-probe" FAIL
	fresh; sed 's/^d-probe waits later/d-probe later/' "$T/t/build-freebsd/probe-decisions.txt" >"$T/d" && cp "$T/d" "$T/t/build-freebsd/probe-decisions.txt"
	expect unknown-kind "unknown kind for d-probe" FAIL
	fresh; sed 's/^d-probe waits later/d-probe waits/' "$T/t/build-freebsd/probe-decisions.txt" >"$T/d" && cp "$T/d" "$T/t/build-freebsd/probe-decisions.txt"
	expect no-reason "nothing after the kind of d-probe" FAIL
	fresh; sed 's/duplicate a-probe/duplicate z-probe/' "$T/t/build-freebsd/probe-decisions.txt" >"$T/d" && cp "$T/d" "$T/t/build-freebsd/probe-decisions.txt"
	expect duplicate-of-nothing "cannot be a duplicate of z-probe" FAIL
	fresh; printf '# sh "$HERE/b.sh"\n' >"$T/t/build-freebsd/stage-gate.sh"; expect not-called "does not call b.sh" FAIL
	fresh; echo 'run nothing' >"$T/t/build-freebsd/b.sh"; expect not-named "b.sh does not name b-probe" FAIL
	fresh; rm "$T/t/build-freebsd/probe-decisions.txt"; expect no-file "unreadable" FAIL
	if [ -z "$_failed" ]; then echo "PROBE-DECISIONS-SELFTEST pass cases=$_n"; return 0; fi
	echo "PROBE-DECISIONS-SELFTEST FAIL$_failed"; return 1
}

case "${1:-}" in
--selftest) selftest ;;
"") check "$(cd "$(dirname "$0")/.." && pwd)" ;;
*) check "$1" ;;
esac
