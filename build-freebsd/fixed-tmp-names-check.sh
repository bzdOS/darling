#!/bin/sh
# fixed-tmp-names-check.sh - a script of build-freebsd that writes a fixed name in /tmp is red: two runs share /tmp, so one
# run can clobber or read the file of the other. A name with a variable part (mktemp, $$) is not fixed.
# Usage: fixed-tmp-names-check.sh [tree-root]
# Checks itself on synthetic trees first, then the tree. Last line: FIXED-TMP-NAMES pass|FAIL ...; exit 0 on pass.
export LC_ALL=C

# file<TAB>name<TAB>why the name may be fixed; "*" is any file. An entry that no line of the tree needs is red too.
ALLOW='
*	/tmp/darling-local-overlay	the root of the guest, one on a machine; its user holds a lock
*	/tmp/darling-build	the build directory when none is named, only read
*	/tmp/wayland-gwr	the runtime directory of the compositor that a watcher joins
*	/tmp/chrome-cft/chrome-mac-x64/Google	where the browser is unpacked, only read
build-wayland-window-test.sh	/tmp/wayland-test	text of the usage
chrome-sr-batch.sh	/tmp/sr56-run	the directory of its one series, read by nowindow-diag.sh
keep-one-check.sh	/tmp/fixcond-*.py	patterns of leftovers to remove
keep-one-check.sh	/tmp/claude-*.txt	patterns of leftovers to remove
run-smoke.sh	/tmp/darling-dynamic-smoke	leftover of an earlier version, removed
sync-flat-sdk.sh	/tmp/sdk-flat	text of the usage
sync-flat-sdk.sh	/tmp/sdk-flat.tar.gz	text of the usage
guest-contracts-test.sh	/tmp/darling-mldr-1-1	text of a fixture rpc line, addr= inside echo; no path is written
'

check() { # <tree-root> <allowed>
	_root=$1; _allow=$2; set --
	for _f in "$_root"/build-freebsd/*.sh "$_root"/build-freebsd/*.py; do [ -e "$_f" ] && set -- "$@" "$_f"; done
	[ $# -gt 0 ] || { echo "FIXED-TMP-NAMES FAIL no scripts in $_root/build-freebsd"; return 1; }
	ALLOWED=$_allow awk '
		BEGIN {
			n = split(ENVIRON["ALLOWED"], lines, "\n")
			for (i = 1; i <= n; i++) if (split(lines[i], f, "\t") >= 2) allowed[f[1] "\t" f[2]] = 1
		}
		/^[ \t]*#/ || !/\/tmp\// { next }
		# the line writes: a redirection, -o, a copying tool, sed -i, rm, an assignment, open() of python
		/(^|[^0-9&<])>>?[ \t]*"?\/tmp\// || /[ \t]-o[ \t]*"?\/tmp\// || /sed[ \t].*-i.*\/tmp\// ||
		/(^|[ \t;&|(])(cp|mv|ln|tee|install|tar|curl|wget|rm|touch|mkdir)[ \t].*\/tmp\// ||
		/(^|[ \t;({])[A-Za-z_][A-Za-z0-9_]*=("|\047|\$\{[A-Za-z0-9_]*:?-)*\/tmp\// || /open\([ \t]*["\047]\/tmp\// {
			base = FILENAME; sub(/.*\//, "", base)
			s = $0
			while (match(s, /\/tmp\/[A-Za-z0-9_.*\/-]+/)) {
				name = substr(s, RSTART, RLENGTH); next_char = substr(s, RSTART + RLENGTH, 1); s = substr(s, RSTART + RLENGTH)
				if (name ~ /XXX/ || next_char == "$" || next_char == "{") continue
				hits++
				if ((base "\t" name) in allowed) used[base "\t" name] = 1
				else if (("*\t" name) in allowed) used["*\t" name] = 1
				else bad = bad " " base ":" FNR ":" name
			}
		}
		END {
			for (a in allowed) if (!(a in used)) { split(a, f, "\t"); bad = bad " unused-entry:" f[1] ":" f[2] }
			if (bad == "") print "FIXED-TMP-NAMES pass names=" hits + 0
			else print "FIXED-TMP-NAMES FAIL" bad
			exit bad != ""
		}' "$@" || return 1
}

T=$(mktemp -d "${TMPDIR:-/tmp}/fixed-tmp-names.XXXXXX") || { echo "FIXED-TMP-NAMES FAIL no temporary directory"; exit 1; }
trap 'rm -rf "$T"' EXIT INT TERM
mkdir "$T/build-freebsd"
wrong=""
expect() { # name-of-the-case file text allowed expected-line
	printf '%s\n' "$3" >"$T/build-freebsd/$2"
	got=$(check "$T" "$4")
	[ "$got" = "FIXED-TMP-NAMES $5" ] || wrong="$wrong $1($got)"
	rm "$T/build-freebsd/$2"
}
tab=$(printf '\t'); t=/tmp	# the names are put together so that this file does not hold them
expect mktemp a.sh 'D=$(mktemp -d "${TMPDIR:-'$t'}/x.XXXXXX"); echo hi >"$D/f"; P='$t'/x.XXXXXX; Q='$t'/x.$$' "" "pass names=0"
expect redirect a.sh "echo hi >$t/fixed.txt" "" "FAIL a.sh:1:$t/fixed.txt"
expect quoted a.sh "echo hi >> \"$t/fixed.txt\"" "" "FAIL a.sh:1:$t/fixed.txt"
expect output a.sh "cc -o $t/fixed.bin x.c" "" "FAIL a.sh:1:$t/fixed.bin"
expect assigned a.sh "OUT=$t/fixed.txt" "" "FAIL a.sh:1:$t/fixed.txt"
expect default a.sh 'OUT=${1:-'$t'/fixed.txt}' "" "FAIL a.sh:1:$t/fixed.txt"
expect python a.py "open(\"$t/fixed.txt\", \"w\")" "" "FAIL a.py:1:$t/fixed.txt"
expect read-only a.sh "cat $t/fixed.txt 2>/dev/null" "" "pass names=0"
expect comment a.sh "	# echo hi >$t/fixed.txt" "" "pass names=0"
expect allowed a.sh "echo hi >$t/fixed.txt" "a.sh${tab}$t/fixed.txt${tab}why" "pass names=1"
expect any-file a.sh "echo hi >$t/fixed.txt" "*${tab}$t/fixed.txt${tab}why" "pass names=1"
expect unused a.sh "echo hi" "a.sh${tab}$t/fixed.txt${tab}why" "FAIL unused-entry:a.sh:$t/fixed.txt"
[ -z "$wrong" ] || { echo "FIXED-TMP-NAMES FAIL its own cases:$wrong"; exit 1; }
check "${1:-$(cd "$(dirname "$0")/.." && pwd)}" "$ALLOW"
