#!/bin/sh
# stage-gate.sh - md5 gate: built vs overlay vs staged copy for mldr and every rebuilt stub image.
# usage: stage-gate.sh            Env: DARLING_BUILD_DIR DARLING_OVERLAY; STAGED_OVERLAY (default /tmp/darling-local-overlay)
# mldr is run straight from $DARLING_BUILD_DIR/dserver/mldr-real/mldr (no overlay or staged copy), so its line is
# the installed md5 only. Stub images: the list is stub-data/images.txt (written by build-stub-data.sh); the built
# file is stub-data/<basename with '.' -> '_'> where one exists. A staged copy that differs from the overlay is
# stale (launch runs with DARLING_KEEP_LOCAL=1 do not restage): it is refreshed from the overlay and re-checked.
# A built image that differs from the overlay (built, not installed) or a staged copy that stays different is a failure.
# The gated set is images.txt plus EXTRA_IMAGES (own-generator images that images.txt omits).
# Output: one "STAGECHK" line; exit 1 on any mismatch. STAGE_GATE_RUN_ALL=1 runs every line and exits 1 at the end if any was red.
# STAGE_GATE_FULL=1: every line runs (RUN_ALL=1) and the optional probes are on: SYSCALL482, PORTCONSTRUCT, SUSPEND (wake) and
# SUSPEND_RWLOCK/MUTEX/CV. ImageIO runs by default (STAGE_GATE_IMAGEIO_RUN=0 turns it off). The last line is always "GATE mode=full|quick skipped=<n> rc=<n>": full only when RUN_ALL=1
# (every line runs), else quick; skipped counts the lines that did; rc is the real exit code of the gate (the same value the gate exits with).
if [ "${STAGE_GATE_FULL:-0}" = 1 ]; then
	: "${STAGE_GATE_KEEPONE:=1}"; export STAGE_GATE_KEEPONE
	STAGE_GATE_RUN_ALL=1; STAGE_GATE_SYSCALL482_RUN=1; STAGE_GATE_PORTCONSTRUCT_RUN=1; STAGE_GATE_SUSPEND_RUN=1
	STAGE_GATE_SUSPEND_RWLOCK_RUN=1; STAGE_GATE_SUSPEND_MUTEX_RUN=1; STAGE_GATE_SUSPEND_CV_RUN=1
	export STAGE_GATE_RUN_ALL STAGE_GATE_SYSCALL482_RUN STAGE_GATE_PORTCONSTRUCT_RUN STAGE_GATE_SUSPEND_RUN \
		STAGE_GATE_SUSPEND_RWLOCK_RUN STAGE_GATE_SUSPEND_MUTEX_RUN STAGE_GATE_SUSPEND_CV_RUN
fi
if [ -z "$STAGE_GATE_INNER" ]; then
	# Every line reaches the terminal as soon as its probe is done (tee); the copy in $_gt only feeds the skipped count.
	# Gate temp files live in the build scratch dir, not in TMPDIR: the role TMPDIR is swept
	# between runs (22.11: _mk vanished mid-run, GATE-PROBE-CLEAN FAIL on a green tree).
	_gsd=""; [ -n "$DARLING_BUILD_DIR" ] && [ -d "$DARLING_BUILD_DIR/scratch" ] && _gsd="$DARLING_BUILD_DIR/scratch"
	[ -z "$_gsd" ] && { _gsd_o=$(cd "$(dirname "$0")" && pwd -P) 2>/dev/null && [ -d "$_gsd_o/../../build/scratch" ] && _gsd="$_gsd_o/../../build/scratch"; }
	[ -z "$_gsd" ] && _gsd="${TMPDIR:-/tmp}"
	_gt=$(mktemp "$_gsd/stage-gate.XXXXXX") || { echo "GATE mode=quick skipped=0 rc=1"; exit 1; }
	_rcf=$(mktemp "$_gsd/stage-gate-rc.XXXXXX") || { rm -f "$_gt"; echo "GATE mode=quick skipped=0 rc=1"; exit 1; }
	# run-start marker: on success the gate removes only the probe/preflight logs this run created (newer than the marker)
	_mk=$(mktemp "$_gsd/stage-gate-mk.XXXXXX") || _mk=
	{ STAGE_GATE_INNER=1 sh "$0" 2>&1; echo $? >"$_rcf"; } | tee "$_gt"
	_rc=$(cat "$_rcf"); [ -n "$_rc" ] || _rc=1
	# START_GATE_SKIPCNT
	# Contract: a vanished own log copy (full-gate 1119a: TMPDIR pointed into the caller's
	# sandbox, swept mid-run; grep then printed "No such file or directory" into the log)
	# leaves the skipped count empty with a note line, never a raw grep error.
	if [ -f "$_gt" ]; then _sk=$(grep -c "skipped" "$_gt"); else _sk=""; echo "GATE note: own log copy vanished during the run (TMPDIR swept); skipped count unavailable"; fi
	# END_GATE_SKIPCNT
	# START_GATE_PROBELOGS
	# rc=0 only: remove this run's own <name>-probe-<stamp>.log and preflight-<epoch>*.log, top level of the build directory,
	# nothing outside it; a failed gate keeps every log. The build directory is DARLING_BUILD_DIR or, when unset, the value in the
	# node env file (read as data like the inner part does). An empty value, a missing directory or a missing marker is a failure
	# of the gate (GATE-PROBE-CLEAN FAIL, rc=1), never a silent skip.
	if [ "$_rc" = 0 ]; then
		_bd=$DARLING_BUILD_DIR
		_sg_here_o=$(cd "$(dirname "$0")" && pwd -P)
		_ef="${DARLING_ENV_FILE:-$_sg_here_o/../../build/darling.env}"
		if [ -z "$_bd" ] && [ -f "$_ef" ]; then
			_bd=$(sed -n 's/^DARLING_BUILD_DIR=//p' "$_ef" | tail -1 | tr -d "\"'")
		fi
		if [ -n "$_bd" ] && [ -d "$_bd" ] && [ -n "$_mk" ] && [ -f "$_mk" ]; then
			find "$_bd" -maxdepth 1 -type f \( -name '*-probe-*.log' -o -name 'preflight-*.log' \) -newer "$_mk" -exec rm -f {} +
		else
			echo "GATE-PROBE-CLEAN FAIL build_dir=$_bd"; _rc=1
		fi
	fi
	# END_GATE_PROBELOGS
	rm -f "$_gt" "$_rcf" "$_mk"
	_md=quick; [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ] && _md=full
	echo "GATE mode=$_md skipped=$_sk rc=$_rc"; exit "$_rc"
fi
# DARLING_BUILD_DIR / DARLING_OVERLAY unset: take them from the node env file (KEY=VALUE lines, read as data, never sourced).
# DARLING_ENV_FILE names the file; default is darling.env next to the build dir derived from this script's tree location (no hardcoded node path).
_sg_here=$(cd "$(dirname "$0")" && pwd -P)
_envf="${DARLING_ENV_FILE:-$_sg_here/../../build/darling.env}"
if { [ -z "$DARLING_BUILD_DIR" ] || [ -z "$DARLING_OVERLAY" ]; } && [ -f "$_envf" ]; then
	while IFS= read -r _l; do
		_v=${_l#*=}; _v=${_v#\"}; _v=${_v%\"}; _v=${_v#\'}; _v=${_v%\'}
		case "$_l" in
		DARLING_BUILD_DIR=*) [ -n "$DARLING_BUILD_DIR" ] || DARLING_BUILD_DIR=$_v;;
		DARLING_OVERLAY=*) [ -n "$DARLING_OVERLAY" ] || DARLING_OVERLAY=$_v;;
		esac
	done <"$_envf"
	export DARLING_BUILD_DIR DARLING_OVERLAY
fi
if [ -z "$DARLING_BUILD_DIR" ] || [ -z "$DARLING_OVERLAY" ]; then
	echo "STAGECHK FAIL missing env:$([ -z "$DARLING_BUILD_DIR" ] && printf ' DARLING_BUILD_DIR')$([ -z "$DARLING_OVERLAY" ] && printf ' DARLING_OVERLAY') env_file=$_envf"; exit 1
fi
# STAGE_GATE_RUN_ALL=1: run to the end. Every line still runs and prints; a failing line sets RED=1 instead of exiting,
# and the gate exits 1 at the end if any line was red. Without it the first red line exits 1 as before.
RED=0
stage_fail() { RED=1; [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ] || exit 1; }
HERE=$(cd "$(dirname "$0")" && pwd); . "$HERE/solo-probes-parallel.sh"; SRCD="${DARLING_SRC_DIR:-$(cd "$HERE/.." && pwd)}"
# Host checks run before any guest: the first minute of the gate must stop on a red host check.
# START_SERVER_HOST_CHECKS
# Host checks, no guest: which call a reply of darlingserver belongs to (rpc-own-reply-check.sh), how long the memory
# of a shared region lives (shared-memory-selftest), what a message with descriptors, a refused one or a full peer does
# to the send queue (message-selftest), what a kqueue channel client may do to the event loop (monitor-selftest), where the
# guest's Desktop, Downloads and the like lead (user-dirs-selftest), that
# the build goes red on a failing step and builds an image again when its inputs changed (test-build-inputs.sh), that
# the CPU time told of tasks and threads never goes back (cpu-times-check.sh), that a build leaves nothing of root's
# in a tree of its user (tree-owner-test.sh), that no script writes a fixed name in /tmp (fixed-tmp-names-check.sh), and
# that a framework installs every resource its sources ask for by name (framework-resources-check.sh).
# One line each, <NAME> pass|FAIL; a check that could not be built is a FAIL too.
# They share nothing (each works in its own temporary directory), so they run side by side; the lines come out in the
# order of the list once all of them have ended, and a check that leaves no status is a FAIL.
host_checks() { # "NAME script" ...
	_hcd=$(mktemp -d "${TMPDIR:-/tmp}/host-checks.XXXXXX") || { echo "STAGECHK FAIL host-checks=FAIL (no temporary directory)"; stage_fail; return 0; }
	_hcp=""; _hcf=0
	for _hc in "$@"; do
		_hcn=${_hc%% *}
		( DARLING_SRC_DIR="$SRCD" sh "$HERE/${_hc#* }" > "$_hcd/$_hcn.log" 2>&1; echo $? > "$_hcd/$_hcn.rc" ) &
		_hcp="$_hcp $!"
	done
	wait $_hcp
	for _hc in "$@"; do
		_hcn=${_hc%% *}; _hcr=$(cat "$_hcd/$_hcn.rc" 2>/dev/null)
		if [ "$_hcr" = 0 ]; then echo "$_hcn pass"
		else
			echo "$_hcn FAIL rc=${_hcr:-none}"; tail -20 "$_hcd/$_hcn.log"
			echo "STAGECHK FAIL $(echo "$_hcn" | tr A-Z a-z)=FAIL"; _hcf=1
		fi
	done
	rm -rf "$_hcd"
	[ "$_hcf" = 0 ] || stage_fail
}
host_checks "RPC-REPLY rpc-own-reply-check.sh" "SHARED-MEMORY shared-memory-selftest/run.sh" \
	"SEND-QUEUE message-selftest/run.sh" "EVENT-LOOP monitor-selftest/run.sh" "USER-DIRS user-dirs-selftest/run.sh" "BUILD-INPUTS test-build-inputs.sh" \
	"CPU-TIMES cpu-times-check.sh" "TREE-OWNER tree-owner-test.sh" "FIXED-TMP-NAMES fixed-tmp-names-check.sh" \
	"MEDIA-WORDS media-words-check.sh" "CSOPS-SIGNATURE csops-signature-test.sh" \
	"QUIET-START ../tests/host/mldr-quiet-start-test.sh" \
	"ABSTRACT-METHODS abstract-methods-check.sh" \
	"FRAMEWORK-RESOURCES framework-resources-check.sh" \
	"SELFTESTS selftests-run.sh"
# END_SERVER_HOST_CHECKS
# START_GUEST_COPY_CHECK
# Host check of mldr's guest copy primitive and its fault recovery (guest-copy-test.sh):
# no guest, no overlay, one line GUEST-COPY-TEST pass|fail; a failure fails the gate.
[ "${STAGE_GATE_GUEST_COPY_RUN:-1}" = 1 ] && { _gc=$(sh "$HERE/guest-copy-test.sh" 2>&1 | grep -a '^GUEST-COPY-TEST' | tail -1); echo "${_gc:-GUEST-COPY-TEST fail no-verdict}"; case "$_gc" in "GUEST-COPY-TEST pass"*) ;; *) echo "STAGECHK FAIL guest-copy=FAIL"; stage_fail;; esac; }
# END_GUEST_COPY_CHECK

SO="${STAGED_OVERLAY:-/tmp/darling-local-overlay}"; W="$DARLING_BUILD_DIR/stub-data"
# START_FRAMEWORK_REBUILD
# Contract: before any md5 comparison, bring staged frameworks whose source is newer (or whose
# recorded build md5 drifted) up to date; a rebuild failure is a named gate failure.
_FGHERE=$(cd "$(dirname "$0")" && pwd -P)
_DSRCD="${DARLING_SRC_DIR:-$(cd "$_FGHERE/.." && pwd -P)}"
if [ -f "$_FGHERE/framework-rebuild-guard.sh" ]; then
	DARLING_SRC_DIR="$_DSRCD" OVERLAY="$DARLING_OVERLAY" BUILD="$DARLING_BUILD_DIR" \
		sh "$_FGHERE/framework-rebuild-guard.sh" --rebuild || { echo "STAGECHK FAIL framework-rebuild=FAIL"; stage_fail; }
fi
# END_FRAMEWORK_REBUILD
# START_GUEST_IMAGES_CHECK
# Contract: the guest kernel library and dyld are the recorded build of this tree (guest-image-list.txt),
# checked before the gate starts its first guest.
sh "$_FGHERE/guest-images.sh" --check || stage_fail
# END_GUEST_IMAGES_CHECK
# START_BROWSER_IMPORTS
# Contract: a name the browser framework binds hard and no overlay image defines kills the process at
# dlopen, one name per run; the static check lists all of them before a guest is started.
python3 "$_FGHERE/browser-imports-check.py" "$DARLING_OVERLAY" "${CHROME_APP:-}" || { echo "STAGECHK FAIL browser-imports=FAIL"; stage_fail; }
# END_BROWSER_IMPORTS
# START_GUEST_STDOUT
# Contract: a system library writes nothing of its own to the application's standard output: there it is
# buffered, lost with a killed process and mixed into the program's result.
python3 "$_FGHERE/guest-stdout-check.py" "$_DSRCD" || { echo "STAGECHK FAIL guest-stdout=FAIL"; stage_fail; }
# END_GUEST_STDOUT
# START_ENV_SWITCHES
# Contract: a switch of ours is read through darling/env_switch.h: a launcher passes NAME=0 for off, and a test of
# "is it set" turns the switch on.
{ python3 "$_FGHERE/env-switch-check.py" --selftest && python3 "$_FGHERE/env-switch-check.py" "$_DSRCD"; } || { echo "STAGECHK FAIL env-switch=FAIL"; stage_fail; }
# END_ENV_SWITCHES
# START_SERVER_QUIET
# Contract: the Mach code of the server writes to no descriptor of its own accord: a write there runs on the server's
# only thread for every message. What is worth keeping goes to the diagnostic ring (DSERVER_DIAG_RING).
_sq=0
grep -rnE '(^|[^A-Za-z0-9_])(write|dprintf)[[:space:]]*\([[:space:]]*(1|2|STDOUT_FILENO|STDERR_FILENO)[[:space:]]*,|(^|[^A-Za-z0-9_])stderr([^A-Za-z0-9_]|$)' \
	--include='*.c' "$_DSRCD/src/external/darlingserver/duct-tape" || _sq=$?
# grep leaves 1 when it read the sources and found nothing; a tree it could not read is not a pass
if [ "$_sq" = 1 ]; then echo "SERVER-QUIET pass"; else echo "STAGECHK FAIL server-quiet=FAIL"; stage_fail; fi
# END_SERVER_QUIET
# START_WRAPPER_NAMES
# Contract: an *Extras wrapper adds to its framework and never stands in front of it: a name of a framework built
# from its sources that the wrapper still defines is what the application gets instead of the framework.
python3 "$_FGHERE/nm-audit.py" "$DARLING_OVERLAY" "$_DSRCD" || { echo "STAGECHK FAIL wrapper-names=FAIL"; stage_fail; }
# END_WRAPPER_NAMES
[ -f "$DARLING_BUILD_DIR/stub-data/images.txt" ] || { echo "STAGECHK FAIL no $DARLING_BUILD_DIR/stub-data/images.txt (run build-stub-data.sh)"; exit 1; }
m() { md5 -q "$1" 2>/dev/null || echo none; }
# BEGIN stage-once helpers (stage-once-test.sh extracts this block; keep it free of other gate state)
# STAGE-ONCE: the staged overlay is staged by one launch (see the staging run below), then every shared-staging probe runs with
# STAGE_GATE_KEEP_STAGED=1 (DARLING_KEEP_LOCAL, no refresh). stage_snapshot lists the staged regular files that came from the overlay
# (test binaries *-macho excluded) and their md5; stage_check compares them again after the last shared probe.
# START_GATE_SWEEPGUARD
# Contract: this run's own TMPDIR artifacts may be swept mid-run (a role temp dir emptied while the gate
# works: stage-gate-list.*, stage-gate-base.*, stage-gate-pre.* all vanished from one run, 22.11). A lost
# artifact then says so on one defined line and yields "not verifiable" (skip, rc 0) — never a raw
# "cannot open" from a redirection and never a verdict invented from an absent baseline.
stage_hash() { [ -f "$SLIST" ] || return 1; ( cd "$SO" && tr '\n' '\0' <"$SLIST" | xargs -0 md5 -r 2>&1 ) | sort; }
stage_snapshot() {
	( cd "$SO" && find . -type f ! -name '*-macho' | sort ) >"$SLIST" || return 1
	[ -s "$SLIST" ] || return 1
	stage_hash >"$SBASE"
}
stage_check() {
	if [ ! -f "$SLIST" ] || [ ! -f "$SBASE" ]; then
		echo "STAGED-MUTATED skipped (snapshot lost mid-run: TMPDIR swept; baseline absent, mutation not verifiable)"
		return 0
	fi
	stage_hash >"$SAFTR" || { echo "STAGED-MUTATED skipped (snapshot lost mid-run: TMPDIR swept; file list absent, mutation not verifiable)"; return 0; }
	[ -f "$SAFTR" ] || { echo "STAGED-MUTATED skipped (snapshot lost mid-run: TMPDIR swept; hashed list absent, mutation not verifiable)"; return 0; }
	if cmp -s "$SBASE" "$SAFTR"; then echo "STAGED-MUTATED pass files=$(wc -l <"$SLIST" | tr -d ' ')"; return 0; fi
	echo "STAGED-MUTATED FAIL staged tree mutated: $(comm -13 "$SBASE" "$SAFTR" | wc -l | tr -d ' ') file(s) changed or missing, first: $(comm -13 "$SBASE" "$SAFTR" | head -3 | cut -c1-140 | tr '\n' ';')"
	return 1
}
# END_GATE_SWEEPGUARD
# START_GATE_ORPHANS
# Orphans: after a probe, no process of it may remain. New pids (not in the snapshot taken before the probe) of launch-dynamic,
# mldr or darlingserver are reported with pid and full ps line; nothing is stopped. The program is told by its own name, not by
# the arguments: a build or an editor may name these programs, and a foreign server on the same host is not this gate's orphan.
# The verdict is red by default and green only when foreignness is proven: the ppid chain reaches a live host of another run (a
# non-guest process such as another acceptance's runner, sudo/timeout/sway) without passing through this shell, or the ps line
# names a probe binary under an absolute foreign/shared root (shared scratch counts as foreign). A chain reaching this shell is
# our own leftover (red); a guest stack orphaned under init stays red (a parent absent from the list proves no foreignness); our
# own guest root or build tree at a path-component boundary is ours, and a root merely mentioned inside shared scratch is not.
# Roots are passed as separate awk arguments so spaces in a root do not split them. ps here takes one -o per column: with a list,
# "pid=,ppid=" is the heading of a single column.
# The gate itself is always listed; a list without it says nothing about orphans and is a failure.
# STAGE_GATE_PS_CMD overrides the ps command (tests);
# STAGE_GATE_OWN_ROOTS adds roots of this slot (tests);
# STAGE_GATE_ORPHAN_WAIT = seconds to let a probe's own teardown finish before it counts (default 10).
_orphan_ps() { eval "${STAGE_GATE_PS_CMD:-ps -ax -o pid= -o ppid= -o lstart= -o comm= -o args=}" 2>/dev/null; }
orphan_pids() {
	_orphan_roots=
	for _or in "${DARLING_BUILD_DIR:-}" "${SO:-}" "${DARLING_OVERLAY:-}" "${_sg_here:-}" "${_DSRCD:-}" "${STAGE_GATE_OWN_ROOTS:-}"; do
		[ -z "$_or" ] || _orphan_roots="$_orphan_roots$_or
"
	done
	ORPHAN_ROOTS="$_orphan_roots"; export ORPHAN_ROOTS
	_orphan_ps | awk -v me="$$" -v shared="${DARLING_BUILD_DIR:-}/scratch" '
		BEGIN { nr = split(ENVIRON["ORPHAN_ROOTS"], root, "\n") }
		function find_at(s, needle, from,    k) {
			k = index(substr(s, from), needle)
			return k ? from + k - 1 : 0
		}
		function at_boundary(s, pos, len,    b, a) {
			b = pos == 1 ? "" : substr(s, pos - 1, 1)
			a = pos + len > length(s) ? "" : substr(s, pos + len, 1)
			return (b == "" || b == "/" || b == " " || b == "\t" || b == "=" || b == ":") &&
			       (a == "" || a == "/" || a == " " || a == "\t" || a == ":" || a == "=")
		}
		function under_shared(s, pos, len,    p, slen) {
			slen = length(shared)
			if (slen < 2) return 0
			p = find_at(s, shared, 1)
			while (p > 0) {
				if (at_boundary(s, p, slen) && pos >= p && pos + len <= p + slen) return 1
				p = find_at(s, shared, p + 1)
			}
			return 0
		}
		function own_path(s,    j, r, len, pos) {
			for (j = 1; j <= nr; j++) {
				r = root[j]; len = length(r)
				if (len == 0) continue
				pos = find_at(s, r, 1)
				while (pos > 0) {
					if (!under_shared(s, pos, len) && at_boundary(s, pos, len)) return 1
					pos = find_at(s, r, pos + 1)
				}
			}
			return 0
		}
		function hits_gate(p) {
			if (p == me) return 1
			if (p == "" || p == "1" || p == "0" || p in visiting) return 0
			visiting[p] = 1
			return hits_gate(pp[p])
		}
		# A tree that does not reach the gate is foreign only when its walk tops out at a live host of another
		# run: a non-guest process (a runner of another acceptance, sudo/timeout/sway) reached without passing
		# through this shell. The probe binaries of this gate are one stack and are walked through; init ends an
		# orphaned own guest stack (red by default), and a parent absent from the list proves no foreignness.
		function tree_kind(p,    a, depth) {
			delete visiting
			a = p; depth = 0
			while (depth++ < 256) {
				if (a == "" || a == "0") return "unknown"
				if (a == "1") return "orphan"
				if (a in visiting) return "unknown"
				visiting[a] = 1
				if (!(a in pid)) return "unknown"
				if (comm[a] != "launch-dynamic" && comm[a] != "mldr" && comm[a] != "darlingserver") return "foreign"
				a = pp[a]
			}
			return "unknown"
		}
		function foreign_path(s) {
			if (own_path(s)) return 0
			return index(s, "/darlingserver") || index(s, "/launch-dynamic") || index(s, "/mldr")
		}
		{ pid[$1] = $1; pp[$1] = $2; comm[$1] = $8; row[$1] = $0 }
		END {
			for (p in pid) {
				if (comm[p] != "launch-dynamic" && comm[p] != "mldr" && comm[p] != "darlingserver") continue
				for (k in visiting) delete visiting[k]
				if (hits_gate(pp[p])) { print row[p]; continue }
				_k = tree_kind(pp[p])
				if (_k == "foreign") continue
				if (_k == "unknown" && foreign_path(row[p])) continue
				print row[p]
			}
		}'
}
orphan_list_sees() { _orphan_ps | awk -v me=$$ '$1 == me && NF >= 9 { seen = 1 } END { exit !seen }'; }
gate_tmpdir() { # echo the dir for this run's own temp files; never the swept role TMPDIR
	if [ -n "$_GSD" ]; then echo "$_GSD"; return 0; fi
	[ -n "$DARLING_BUILD_DIR" ] && [ -d "$DARLING_BUILD_DIR/scratch" ] && { _GSD="$DARLING_BUILD_DIR/scratch"; echo "$_GSD"; return 0; }
	_gh=$(cd "$(dirname "$0")" && pwd -P) 2>/dev/null && [ -d "$_gh/../../build/scratch" ] && { _GSD="$_gh/../../build/scratch"; echo "$_GSD"; return 0; }
	_GSD="${STAGE_GATE_TMPDIR:-${TMPDIR:-/tmp}}"; echo "$_GSD"
}
# Probes that overlap cannot be told apart by time, a process of one is new to all others: while SOLO_ORPHAN_GROUP=1
# (solo-probes-parallel.sh) the per-probe pair does nothing and the group has one baseline and one check of its own.
orphan_begin() { _OPRE=; [ "${SOLO_ORPHAN_GROUP:-0}" != 1 ] || return 0; _OPRE=$(mktemp "$(gate_tmpdir)/stage-gate-pre.XXXXXX") || return 1; orphan_pids | awk '{print $1}' | sort >"$_OPRE"; }
orphan_check() { # name prefile
	# The baseline is read once: a snapshot swept between orphan_begin and here (or between two
	# comparisons) must not turn into a redirection error and must not be read as "no baseline
	# = every pid is new". Same discipline as the lost own log copy (skip counter contract above).
	if [ ! -f "$2" ]; then
		echo "PROBE-ORPHAN skipped $1 (baseline snapshot lost mid-run: TMPDIR swept; new pids not verifiable)"
		return 0
	fi
	orphan_list_sees || { echo "PROBE-ORPHAN FAIL $1 the process list does not show the gate itself (pid $$): orphans cannot be told"; return 1; }
	_obase=$(tr '\n' ' ' <"$2") || { echo "PROBE-ORPHAN skipped $1 (baseline snapshot unreadable; new pids not verifiable)"; return 0; }
	_oi=0
	while :; do
		_onew=$(orphan_pids | awk -v pre="$_obase" 'BEGIN{n=split(pre,a," ");for(i=1;i<=n;i++)p[a[i]]=1} !($1 in p)')
		[ -z "$_onew" ] && return 0
		[ "$_oi" -ge "${STAGE_GATE_ORPHAN_WAIT:-10}" ] && break
		sleep 1; _oi=$((_oi+1))
	done
	echo "PROBE-ORPHAN FAIL $1 pids=$(echo "$_onew" | awk '{printf "%s ", $1}')(still alive after the probe; reported only, nothing stopped)"
	echo "$_onew" | while IFS= read -r _ol; do echo "PROBE-ORPHAN-PS $_ol"; done
	return 1
}
orphan_end() { # name
	[ "${SOLO_ORPHAN_GROUP:-0}" != 1 ] || return 0
	orphan_check "$1" "$_OPRE"; _or=$?
	[ -n "$_OPRE" ] && rm -f "$_OPRE"
	[ "$_or" = 0 ] || { echo "STAGECHK FAIL $(echo "$1" | tr A-Z a-z)=orphan"; stage_fail; }
}
# END_GATE_ORPHANS
# END stage-once helpers
SLIST=$(mktemp "$(gate_tmpdir)/stage-gate-list.XXXXXX"); SBASE=$(mktemp "$(gate_tmpdir)/stage-gate-base.XXXXXX"); SAFTR=$(mktemp "$(gate_tmpdir)/stage-gate-aftr.XXXXXX")
trap 'rm -f "$SLIST" "$SBASE" "$SAFTR"' EXIT
ML=$(m "$DARLING_BUILD_DIR/dserver/mldr-real/mldr")
# START_MLDR_REASON
# Contract: when the mldr hash reads "none" the FAIL line names the reason, not a bare none
# (full-gate 1119a failed "mldr=none mismatches: none" with the file present: md5 was outside
# PATH, so every hash read as none and they all "matched"). ML keeps "none" for the ok/fail
# logic; only the FAIL line carries the reason.
MLWHY=""
if [ "$ML" = none ]; then
	if [ -f "$DARLING_BUILD_DIR/dserver/mldr-real/mldr" ]; then
		if command -v md5 >/dev/null 2>&1; then MLWHY=" (md5 -q failed on an existing file)"; else MLWHY=" (md5 not in PATH; every image hash read as none)"; fi
	else
		MLWHY=' (no mldr at $DARLING_BUILD_DIR/dserver/mldr-real/mldr)'
	fi
fi
# END_MLDR_REASON
# images with their own generator that build-stub-data.sh leaves out of images.txt but whose md5 is still gated
# (SystemConfigurationExtras.dylib: build-suppl-stubs.sh; it was counted until it was excluded from images.txt)
# (ImageIO: build-imageio.sh, which keeps its build reference in stub-data: an overlay copy that is not that build is red)
# (IOSurface, CoreVideo: build-gui.sh, which keeps their build references in stub-data: an overlay copy that is not that
# build is red)
# (AppKit: built from its sources by build-gui.sh, its reference is the framework-rebuild-guard.sh record like that of every
# image of framework-stage-list.txt)
EXTRA_IMAGES="usr/lib/SystemConfigurationExtras.dylib System/Library/Frameworks/AppKit.framework/Versions/C/AppKit System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface System/Library/Frameworks/CoreVideo.framework/Versions/A/CoreVideo"
# START_GATE_IMAGE_SCAN
# Contract: gate_image_scan hashes every gated image (images.txt + EXTRA_IMAGES) as built (the
# reference), overlay ($DARLING_OVERLAY) and staged ($SO). The reference is the build record of
# framework-rebuild-guard.sh for an image of the stage list, else the copy its builder left in
# stub-data; an image with neither is red, because the overlay compared with itself proves nothing.
# images.txt stores absolute paths
# baked at generation time, so the guest-relative r is the $DARLING_OVERLAY prefix when present
# and otherwise the suffix from the guest root (usr/System/private) — de-prefixed for any overlay.
# DARLING_KEEP_LOCAL=1 (or STAGE_GATE_KEEP_STAGED) makes the pre-staged tree the intended run
# truth: never refresh-downgrade it from the base overlay, and green-light a staged copy that
# matches the overlay, the built image, or the fresh build-staging md5 (md5-пара); a missing
# staged file (staged=none) stays red until the post-STAGE-ONCE re-scan. The non-keep refresh
# creates nested target dirs before the privileged copy. Sets globals n bad fixed sel.
# STAGE_GATE_SUDO overrides the privileged copy (tests set it empty to use plain cp); production
# default is the non-interactive sudo used before.
_SUDO="${STAGE_GATE_SUDO-/usr/local/bin/sudo -n}"
gate_image_scan() {
	n=0; bad=""; fixed=""; sel=""
	_gis_kl=0; _gis_extras_build=none; _gis_extras_ref=""
	_gis_extras_ref="${EXTRAS_BUILD_REF:-$DARLING_BUILD_DIR/real-macho/staged-overlay/usr/lib/darling-extras.dylib}"
	_gis_extras_build=$(m "$_gis_extras_ref")
	_gis_rec="${FRAMEWORK_MD5:-$DARLING_BUILD_DIR/framework-build-md5.txt}"
	if [ "${DARLING_KEEP_LOCAL:-0}" = 1 ] || [ "${STAGE_GATE_KEEP_STAGED:-0}" = 1 ]; then
		_gis_kl=1
	fi
	while read -r p; do
		[ -n "$p" ] || continue
		case "$p" in
			"$DARLING_OVERLAY"/*) r=${p#"$DARLING_OVERLAY"/} ;;
			*) r=$(printf '%s' "$p" | sed -E 's#^.*/(usr|System|private)/#\1/#') ;;
		esac
		base=$(printf '%s' "${p##*/}" | tr -c 'A-Za-z0-9_' _) # the name rebuild-stub-data.py writes
		op="$DARLING_OVERLAY/$r"
		o=$(m "$op"); s=$(m "$SO/$r")
		b=$(awk -v k="$r" '$1 == k { print $2; exit }' "$_gis_rec" 2>/dev/null)
		[ -n "$b" ] || b=$(m "$W/$base")
		if [ "$_gis_kl" = 1 ]; then
			: # KEEP_LOCAL: staged tree is run truth; no overlay->staged downgrade refresh
		else
			_gis_src="$op"; _gis_want="$o"
			if [ "$r" = usr/lib/darling-extras.dylib ]; then
				# the marker extras is sourced from the fresh build output, never the stale base overlay
				_gis_src="$_gis_extras_ref"; _gis_want="$_gis_extras_build"
			fi
			if [ "$_gis_want" != "$s" ] && [ "$b" = "$o" ] && [ -f "$_gis_src" ]; then
				mkdir -p "$(dirname "$SO/$r")" 2>/dev/null
				$_SUDO cp -p "$_gis_src" "$SO/$r" 2>/dev/null && { fixed="$fixed $r"; s=$(m "$SO/$r"); }
			fi
		fi
		n=$((n+1))
		_gis_red=0
		if [ "$s" = none ]; then
			_gis_red=1
		elif [ "$_gis_kl" = 1 ]; then
			_gis_ok=0
			[ "$s" = "$o" ] && _gis_ok=1
			[ "$s" = "$b" ] && _gis_ok=1
			if [ "$r" = usr/lib/darling-extras.dylib ] && [ "$_gis_extras_build" != none ] && [ "$s" = "$_gis_extras_build" ]; then
				_gis_ok=1
			fi
			[ "$_gis_ok" = 1 ] || _gis_red=1
		else
			if [ "$r" = usr/lib/darling-extras.dylib ] && [ "$_gis_extras_build" != none ] && [ "$s" = "$_gis_extras_build" ]; then
				: # staged extras matches the fresh build output (md5-пара), not the stale overlay
			elif [ "$o" != "$s" ] || [ "$o" != "$b" ]; then _gis_red=1; fi
		fi
		[ "$b" != none ] || _gis_red=1 # no reference: nothing says this is the built image
		if [ "$_gis_red" = 1 ]; then bad="$bad $r(built=$b overlay=$o staged=$s)"; fi
		case "$r" in */Security.framework/*|usr/lib/AppKitExtras.dylib|usr/lib/FoundationExtras.dylib|usr/lib/IOKitExtras.dylib)
			sel="$sel $(basename "$r")=$o" ;; esac
	done <<EOT
$(cat "$W/images.txt"; for x in $EXTRA_IMAGES; do grep -qx "$DARLING_OVERLAY/$x" "$W/images.txt" || echo "$DARLING_OVERLAY/$x"; done)
EOT
}
# END_GATE_IMAGE_SCAN
gate_image_scan
# CoreFoundation must carry its initializer (LC_ROUTINES or a __mod_init_func entry for ___CFInitialize): cfinit-check.sh --static.
# STAGE_GATE_CFINIT_RUN=1 also runs the guest probe (CFINIT-VERDICT line; it starts its own darlingserver, so it is off by default).
if ! DARLING_SRC_DIR="$SRCD" sh "$HERE/cfinit-check.sh" --static >/dev/null 2>&1; then
	echo "STAGECHK FAIL cfinit=FAIL (CoreFoundation has no LC_ROUTINES and no ___CFInitialize __mod_init_func entry; see build-freebsd/cfinit-check.sh)"; stage_fail
fi
# START_PROBE_DECISIONS
# A probe which is neither a row of guest-contracts.txt nor decided in probe-decisions.txt is a test nobody runs.
sh "$HERE/probe-decisions-check.sh" --selftest >/dev/null || { echo "STAGECHK FAIL probe-decisions=SELFTEST"; stage_fail; }
sh "$HERE/probe-decisions-check.sh" "$SRCD" || { echo "STAGECHK FAIL probe-decisions=FAIL"; stage_fail; }
# END_PROBE_DECISIONS
# CFINIT guest probe: OWN RESTAGE (keeps its DARLING_SMOKE_REFRESH): its meaning is "a fresh staging of the overlay yields a
# CoreFoundation that initializes"; a reused staged tree would hide a staging fault. It runs in the restage group at the end of the gate.
cfinit_run_group() {
if [ "${STAGE_GATE_CFINIT_RUN:-0}" = 1 ]; then
	orphan_begin
	cfv=$(DARLING_SRC_DIR="$SRCD" sh "$HERE/cfinit-check.sh" 2>&1 | grep -a "^CFINIT-VERDICT" | tail -1); echo "$cfv"
	case "$cfv" in "CFINIT-VERDICT pass"*) ;; *) echo "STAGECHK FAIL cfinit=FAIL"; stage_fail;; esac
	orphan_end CFINIT
fi
}
# Guest probes that are cheap (about 3 s each) always run; STAGE_GATE_<NAME>_RUN=0 skips one. Each starts its own darlingserver, so it
# runs under the shared run lock (taken here unless the caller, e.g. chrome-series.sh, already holds it); a busy lock gives
# "<NAME>-VERDICT skipped lock-busy" and does not fail the gate (another run is using the machine).
#   FSOPS: file system probe (statfs/fstatfs, byte-range locks, fsync, mmap as a browser SQLite databases use them);
#          needs tests/fsops-probe-macho (build-fsops-probe.sh).
#   FORK:  fork/posix_spawn must return when the host cannot create the child (a stale _mach_fork_parent blocked in
#          fork_wait_for_child); needs tests/fork-fail-probe-macho (build-fork-fail-probe.sh).
# START_GATE_PROBE
# Contract: gate_probe <name> <script> [argument] prints the probe's own "<name>-VERDICT ..." line
# (last one wins) and its own "PROBE-DETAIL <name>: ..." lines, and fails the gate unless the verdict says pass or skipped. A probe that gave
# no verdict line at all is reported as "<name>-VERDICT FAIL no-verdict" AND its last 3
# output lines are kept as "PROBE-DETAIL <name>: ..." (a no-verdict used to lose them).
# Contract: guest_said_no <verdict line> answers 0 when a guest probe ran and failed by its own word; its red line then
# ends with kind=guest, and chrome-sr-batch.sh can go on to the browser over such lines only. A probe that did not run,
# did not build, hung or lost its server has no kind, nor have the host checks, which are not part of a series gate.
guest_said_no() { # verdict line
	[ "${CHROME_SERIES_GATE:-0}" = 1 ] || return 1
	case "$1" in
	*"-VERDICT FAIL no-verdict"|*"-VERDICT FAIL not run: "*) return 1 ;;
	"GUEST-CONTRACTS-VERDICT FAIL "*) ! printf '%s\n' "$1" | tr ' ' '\n' | grep : | grep -qv ':fail$' ;;
	esac
}
gate_probe() { # name script [argument]
	orphan_begin
	_raw=$(if [ -n "$DARLING_LOCK_HELD" ]; then DARLING_SRC_DIR="$SRCD" sh "$HERE/$2" ${3:-} 2>&1
	else lockf -t 0 "$DARLING_BUILD_DIR/.darling-run.lock" env DARLING_LOCK_HELD=1 DARLING_SRC_DIR="$SRCD" sh "$HERE/$2" ${3:-} 2>&1; [ $? -eq 75 ] && echo "$1-VERDICT skipped lock-busy"; fi)
	_o=$(printf '%s\n' "$_raw" | grep -a "^$1-VERDICT" | tail -1)
	[ -n "$_o" ] || _o="$1-VERDICT FAIL no-verdict"
	echo "$_o"
	if [ "$_o" = "$1-VERDICT FAIL no-verdict" ] && [ -n "$_raw" ]; then
		printf '%s\n' "$_raw" | tail -3 | sed "s/^/PROBE-DETAIL $1: /"
	else
		# a probe of several cases says in lines of its own which of them failed
		printf '%s\n' "$_raw" | grep -a "^PROBE-DETAIL $1: "
	fi
	_gpk=; ! guest_said_no "$_o" || _gpk=" kind=guest"
	case "$_o" in "$1-VERDICT pass"*|"$1-VERDICT skipped"*) ;; *) echo "STAGECHK FAIL $(echo "$1" | tr A-Z a-z)=FAIL$_gpk"; stage_fail;; esac
	orphan_end "$1"
}
# END_GATE_PROBE
# START_STALE_INSTALLED_GUARD
# Contract: refuse to run probes when the installed runtime binary differs from this
# tree's build output. A stale installed mldr/darlingserver can make the guest die
# without a verdict (GUEST-EXIT 0x4 / SIGILL, stale-installed r22 class) while the
# gate reports no-verdict; fail named here so the operator rebuilds/installs first.
# DARLING_INSTALLED_LIBEXEC overrides the installed libexec root (isolated/self-test).
# md5 helper m() is defined above; stage_fail() respects STAGE_GATE_RUN_ALL.
_STALE_INST_LIBEXEC="${DARLING_INSTALLED_LIBEXEC:-/usr/local/libexec/darling/usr/libexec/darling}"
for _si_name in mldr darlingserver; do
	case "$_si_name" in
		mldr) _si_build="$DARLING_BUILD_DIR/dserver/mldr-real/mldr"; _si_inst="$_STALE_INST_LIBEXEC/mldr" ;;
		darlingserver) _si_build="$DARLING_BUILD_DIR/dserver/darlingserver"; _si_inst="$_STALE_INST_LIBEXEC/darlingserver" ;;
		*) continue ;;
	esac
	_si_build_md5=$(m "$_si_build"); _si_inst_md5=$(m "$_si_inst")
	if [ "$_si_build_md5" != "$_si_inst_md5" ]; then
		echo "STAGECHK FAIL stale-installed $_si_name installed=$_si_inst_md5 build=$_si_build_md5"
		stage_fail
	fi
done
# END_STALE_INSTALLED_GUARD
# STAGING RUN (STAGE_GATE_ONCE=0 turns STAGE-ONCE off: every probe restages as before). The FSOPS probe is the one launch that stages:
# REFRESH (no STAGE_GATE_KEEP_STAGED yet) plus DARLING_KEEP_LOCAL=1 so the tree survives it, with the superset of the trees the probes
# derive. Then the file list and md5 of the staged overlay files are taken and STAGE_GATE_KEEP_STAGED=1 is exported: the probes edited
# for it (fsops, fork, coretext, font-*, ptattach, psynch-ring, catx-kvc, imageio, syscall482, port-construct, dserver-survive,
# vmmap-write, and mldr-socket-leak through the fork probe) reuse the tree. No staging run (FSOPS off, lock busy, fail) = old behaviour.
STAGED_ONCE=0
if [ "${STAGE_GATE_ONCE:-1}" = 1 ] && [ "${STAGE_GATE_FSOPS_RUN:-1}" = 1 ]; then
	_pe_save="${PROBE_ENV-}"
	PROBE_ENV="$_pe_save DARLING_KEEP_LOCAL=1 DARLING_STAGING_TREES=usr/lib:System/Library/Frameworks:System/Library/PrivateFrameworks:private/etc"; export PROBE_ENV
	gate_probe FSOPS run-fsops-probe.sh
	PROBE_ENV="$_pe_save"; [ -n "$PROBE_ENV" ] || unset PROBE_ENV
	case "$_o" in
	"FSOPS-VERDICT pass"*)
		if stage_snapshot; then
			STAGED_ONCE=1; STAGE_GATE_KEEP_STAGED=1; export STAGE_GATE_KEEP_STAGED
			if [ -f "$SLIST" ]; then echo "STAGE-ONCE staged files=$(wc -l <"$SLIST" | tr -d ' ')"
				else echo "STAGE-ONCE staged files=n/a (file list lost mid-run: TMPDIR swept)"; fi
		elif [ ! -f "$SLIST" ]; then
			echo "STAGE-ONCE skipped (snapshot lost mid-run: TMPDIR swept; staged-file list absent, not verifiable)"
		else echo "STAGE-ONCE FAIL no staged overlay files to hash in $SO"; echo "STAGECHK FAIL stage-once=FAIL"; stage_fail; fi;;
	*) echo "STAGE-ONCE skipped (staging run gave no pass; probes restage)";;
	esac
else
	[ "${STAGE_GATE_FSOPS_RUN:-1}" = 1 ] && gate_probe FSOPS run-fsops-probe.sh
fi
# START_GATE_STAGED_REEVAL
# Contract: the early image scan runs before the FSOPS staging launch populates SO; an empty
# default SO reports staged=none on nested paths until the staging launch fills the local tree.
# After a successful STAGE-ONCE in KEEP_LOCAL, re-scan the now-staged tree and drop the stale red.
if [ "$STAGED_ONCE" = 1 ] && { [ "${DARLING_KEEP_LOCAL:-0}" = 1 ] || [ "${STAGE_GATE_KEEP_STAGED:-0}" = 1 ]; }; then
	gate_image_scan
	echo "STAGECHK re-eval after STAGE-ONCE images=$n bad=${bad:-none}"
fi
# END_GATE_STAGED_REEVAL
# START_SOLO_PARALLEL_LAUNCH
# The eight short solo probes run in the background under the kept guest root
# while GUEST-CONTRACTS holds .darling-run.lock; their verdicts are collected
# below in the original order. STAGE_GATE_SOLO_PARALLEL=0 restores serial mode.
solo_parallel_begin
[ "${STAGE_GATE_FORK_RUN:-1}" = 1 ] && solo_parallel_launch FORK "gate_probe FORK run-fork-fail-probe.sh"
[ "${STAGE_GATE_FONTRESOLVE_RUN:-1}" = 1 ] && solo_parallel_launch FONT-RESOLVE "gate_probe FONT-RESOLVE font-resolve-probe.sh"
[ "${STAGE_GATE_PTATTACH_RUN:-1}" = 1 ] && solo_parallel_launch PTATTACH "sh \"\$HERE/probes/ptattach-build.sh\" >/dev/null 2>&1; if [ -n \"\$DARLING_LOCK_HELD\" ]; then DARLING_SRC_DIR=\"\$SRCD\" sh \"\$HERE/probes/ptattach-run.sh\" 2>/dev/null; else lockf -t 0 \"\$DARLING_BUILD_DIR/.darling-run.lock\" env DARLING_LOCK_HELD=1 DARLING_SRC_DIR=\"\$SRCD\" sh \"\$HERE/probes/ptattach-run.sh\" 2>/dev/null; [ \$? -eq 75 ] && echo \"PTATTACH skipped lock-busy\"; fi | grep -a \"^PTATTACH\" | tail -1"
[ "${STAGE_GATE_PSYNCH_RING_RUN:-1}" = 1 ] && solo_parallel_launch PSYNCH-RING "sh \"\$HERE/probes/psynch-ring-build.sh\" >/dev/null 2>&1; if [ -n \"\$DARLING_LOCK_HELD\" ]; then DARLING_SRC_DIR=\"\$SRCD\" sh \"\$HERE/probes/psynch-ring-run.sh\" 2>/dev/null; else lockf -t 0 \"\$DARLING_BUILD_DIR/.darling-run.lock\" env DARLING_LOCK_HELD=1 DARLING_SRC_DIR=\"\$SRCD\" sh \"\$HERE/probes/psynch-ring-run.sh\" 2>/dev/null; [ \$? -eq 75 ] && echo \"PSYNCH-RING skipped lock-busy\"; fi | grep -a \"^PSYNCH-RING\\|^RWLABEL\" | tail -2"
[ "${STAGE_GATE_CATXKVC_RUN:-1}" = 1 ] && solo_parallel_launch CATX-KVC "sh \"\$HERE/probes/catx-kvc-build.sh\" >/dev/null 2>&1; if [ -n \"\$DARLING_LOCK_HELD\" ]; then DARLING_SRC_DIR=\"\$SRCD\" sh \"\$HERE/probes/catx-kvc-run.sh\" 2>/dev/null; else lockf -t 0 \"\$DARLING_BUILD_DIR/.darling-run.lock\" env DARLING_LOCK_HELD=1 DARLING_SRC_DIR=\"\$SRCD\" sh \"\$HERE/probes/catx-kvc-run.sh\" 2>/dev/null; [ \$? -eq 75 ] && echo \"CATX-KVC-PROOF skipped lock-busy\"; fi | grep -a \"^CATX-KVC-PROOF\" | tail -1"
[ "${STAGE_GATE_FONTFAMILIES_RUN:-1}" = 1 ] && solo_parallel_launch FONT-FAMILIES "gate_probe FONT-FAMILIES font-families-probe.sh"
[ "${STAGE_GATE_IMAGEIO_RUN:-1}" = 1 ] && solo_parallel_launch IMAGEIO "if [ -n \"\$DARLING_LOCK_HELD\" ]; then DARLING_SRC_DIR=\"\$SRCD\" sh \"\$HERE/probes/imageio-run.sh\" 2>/dev/null; else lockf -t 0 \"\$DARLING_BUILD_DIR/.darling-run.lock\" env DARLING_LOCK_HELD=1 DARLING_SRC_DIR=\"\$SRCD\" sh \"\$HERE/probes/imageio-run.sh\" 2>/dev/null; [ \$? -eq 75 ] && echo \"IMAGEIO-DECODE skipped lock-busy\"; fi | grep -a \"^IMAGEIO-DECODE\\|^IMGREP-NULL\\|^IMAGEIO-PAK\\|^IMAGEIO-PREMULT\""
[ "${STAGE_GATE_LAYERDRAW_RUN:-1}" = 1 ] && solo_parallel_launch LAYER-DRAW "gate_probe LAYER-DRAW layer-draw-probe.sh"
# END_SOLO_PARALLEL_LAUNCH
solo_parallel_finish FORK
# START_GATE_CONTRACTS
# GUEST-CONTRACTS: what the guest kernel promises, checked by the probes of guest-contracts.txt in one guest start
# (GUEST-CONTRACTS-VERDICT pass|FAIL). A new probe is a line in that file; a line marked "full" runs with
# STAGE_GATE_FULL=1 only.
if [ "${STAGE_GATE_CONTRACTS_RUN:-1}" = 1 ]; then
	GUEST_CONTRACTS_FULL="${STAGE_GATE_FULL:-0}"; export GUEST_CONTRACTS_FULL
	gate_probe GUEST-CONTRACTS guest-probe.sh --list=guest-contracts.txt
elif [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ]; then echo "GUEST-CONTRACTS-VERDICT skipped (RUN=0)"; fi
# END_GATE_CONTRACTS
# START_SOLO_PARALLEL_COLLECT
solo_parallel_finish FONT-RESOLVE
solo_parallel_finish PTATTACH
solo_parallel_finish PSYNCH-RING
solo_parallel_finish CATX-KVC
solo_parallel_finish FONT-FAMILIES
solo_parallel_finish IMAGEIO
solo_parallel_finish LAYER-DRAW
solo_parallel_end
# END_SOLO_PARALLEL_COLLECT
# VMMAP-WRITE: write-after-map/protect/remap probe (needs tests/vm-map-write-probe-macho, build-vm-map-write-probe.sh); off (=0) until the darlingserver adjacent-entry fix is deployed.
# remap copy=FALSE still KERN_FAILURE in dtape_vm_map_remap (VMMAP-WRITE off by default)
[ "${STAGE_GATE_VMMAP_RUN:-0}" = 1 ] && gate_probe VMMAP-WRITE vm-map-write-probe.sh
#   CORETEXT: the CoreText Create/Copy functions answer objects, never NULL (both CoreText and CoreTextExtras images);
#          needs tests/coretext-probe-macho and tests/coretext-extras-probe-macho (build-coretext-probe.sh).
[ "${STAGE_GATE_CORETEXT_RUN:-1}" = 1 ] && gate_probe CORETEXT run-coretext-probe.sh
#   FONT-METRICS: NSFont/CoreText metric accessors (ascender, descender, capHeight, leading, xHeight, pointSize, CTFontGet*/Copy*) answer
#          sane values, no NULL, no exception (font-metrics-probe.sh builds tests/font-metrics-probe-macho itself).
[ "${STAGE_GATE_FONTMETRICS_RUN:-1}" = 1 ] && gate_probe FONT-METRICS font-metrics-probe.sh
#   FONT-RESOLVE: with darling-extras.dylib injected (as Chrome runs) CTFontCreateWithName("Helvetica",12) and +[NSFont systemFontOfSize:12] are
#          not nil and the flat lookup of CTFontCreateWithName is not answered by darling-extras (font-resolve-probe.sh builds its own binary).
[ "${STAGE_GATE_CATXKEYS_RUN:-1}" = 1 ] && { _c=$(DARLING_SRC_DIR="$SRCD" sh "$HERE/catx-keys-probe.sh" 2>&1 | grep -a "^CATX-KEYS" | tail -1); echo "${_c:-CATX-KEYS fail no-verdict}"; case "$_c" in "CATX-KEYS pass"*) ;; *) echo "STAGECHK FAIL catx-keys=FAIL"; stage_fail;; esac; }
#   NULL-CONST: no string constant (NSString * / CFStringRef) that the Chrome framework or its helpers import is a zero object in the image that provides it
[ "${STAGE_GATE_NULLCONST_RUN:-1}" = 1 ] && { _n=$(DARLING_SRC_DIR="$SRCD" sh "$HERE/null-const-probe.sh" 2>&1 | grep -a "^NULL-CONST" | tail -1); echo "${_n:-NULL-CONST fail no-verdict}"; case "$_n" in "NULL-CONST pass"*) ;; *) echo "STAGECHK FAIL null-const=FAIL"; stage_fail;; esac; }
#   PTATTACH: concurrent PT_ATTACH on one pid must not fail (probes/ptattach-build.sh builds tests/ptattach-probe-macho; probes/ptattach-run.sh
#          prints PTATTACH pass|fail calls= fail=; needs the darlingserver with the memory-access serialization). Runs under the shared run lock.
# PSYNCH-RING + RWLABEL: psynch ring probe (probes/psynch-ring-run.sh), needs the server built with darlingserver-psynch-ring.patch.
# CATX-KVC: +[CATransaction setValue:forKey:kCATransactionDisableActions] must not raise (probes/catx-kvc-run.sh).
#   FONT-FAMILIES: [[NSDisplay currentDisplay] allFontFamilyNames] answers a non-empty set and does not raise "only defined for abstract class";
#          the method must come from the Wayland backend bundle itself (font-families-probe.sh).
# IMAGEIO-DECODE + IMGREP-NULL (on by default, STAGE_GATE_IMAGEIO_RUN=0 turns it off): the real ImageIO decodes a generated 8-bit PNG (size matches) and gives a NULL source for garbage;
#          +[NSBitmapImageRep canInitWithData:] on garbage answers NO without crashing (probes/imageio-run.sh, runs under the shared run lock).
# IMAGEIO-PAK + IMAGEIO-PREMULT (same run): icons of the application's resource pack decode like the reference and their
#          semi-transparent pixels are premultiplied. Without the pack neither is green: each says "not verified".
# STAGE_GATE_SURVIVE_RUN=1 also runs the darlingserver survival probe (DSERVER-SURVIVE-VERDICT: malformed requests and a client killed
# mid-call must not take the server down; about 75 s, so off by default); needs tests/dserver-survive-probe-macho.
[ "${STAGE_GATE_SURVIVE_RUN:-0}" = 1 ] && gate_probe DSERVER-SURVIVE run-dserver-survive-probe.sh
# STAGE_GATE_MLDRSOCK_RUN=1 also runs the mldr socket leak test (MLDR-SOCKET-LEAK-VERDICT pass|fail runs= leaked=; needs the fixed mldr deployed; on by default).
[ "${STAGE_GATE_MLDRSOCK_RUN:-1}" = 1 ] && gate_probe MLDR-SOCKET-LEAK mldr-socket-leak-test.sh
# SYSCALL482: thread_selfusage (BSD 482) implemented (SYSCALL482-VERDICT); default 0 until libsystem_kernel with it is deployed.
if [ "${STAGE_GATE_SYSCALL482_RUN:-0}" = 1 ]; then gate_probe SYSCALL482 syscall482-probe.sh
elif [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ]; then echo "SYSCALL482-VERDICT skipped (RUN=0)"; fi
# PORT-CONSTRUCT: mach_port_construct always gets a reply (PORT-CONSTRUCT-VERDICT); default 0 (diagnostic for the Chrome pre-window stall).
if [ "${STAGE_GATE_PORTCONSTRUCT_RUN:-0}" = 1 ]; then gate_probe PORT-CONSTRUCT port-construct-probe.sh
elif [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ]; then echo "PORT-CONSTRUCT-VERDICT skipped (RUN=0)"; fi
# RESTAGE GROUP: SUSPEND-WAKE and SUSPEND-RWLOCK/MUTEX/CV keep their own restage (DARLING_SMOKE_REFRESH, STAGE_GATE_KEEP_STAGED is
# unset for them) and run after the staged-tree md5 check, at the end of the gate. Reason (conservative, not proven necessary): they
# suspend guest threads and stop the guest by timeout, a run can end with files half written, and the probes are long and rare, so a
# fresh staging per run is cheaper than doubting the shared tree. A refresh wipes the shared tree when they finish.
restage_group() {
# STAGE_GATE_SUSPEND_RUN=1 also runs the suspend/resume lost-wakeup probe (SUSPEND-WAKE-VERDICT pass|fail n= stalls= starved=: a thread is
# suspended/resumed while it waits on a Mach semaphore; fail = a wakeup never arrives, even with the suspender stopped; up to
# ~2 min, so off by default); needs tests/suspend-wake-probe-macho (build-suspend-wake-probe.sh).
if [ "${STAGE_GATE_SUSPEND_RUN:-0}" = 1 ]; then gate_probe SUSPEND-WAKE run-suspend-wake-probe.sh
elif [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ]; then echo "SUSPEND-WAKE-VERDICT skipped (RUN=0)"; fi
# SUSPEND-RWLOCK / SUSPEND-MUTEX / SUSPEND-CV (STAGE_GATE_SUSPEND_<RWLOCK|MUTEX|CV>_RUN=1, default 0): a thread thread_suspend()ed while blocked
#   in psynch_rw_rdlock / psynch_mutexwait / psynch_cvwait gets EINTR from the server; the line is
#   "SUSPEND-<KIND> confirmed= iters= eintr=E retry_same_seq=R invariant_broken=I hung=y|n pass=y|n" (probes/suspend-run.sh, SR_KIND=rwlock|mutex|cv).
#   pass: eintr>0 and invariant_broken=0 and hung=n and (rwlock, mutex: every interrupted call repeated, retry_same_seq==eintr;
#   cv: libpthread makes EINTR a spurious wakeup, no repeat required). Needs the darlingserver with the psynch ring and the BSD EINTR sign fix.
#   Skipped when the run lock is busy; RUN-INVALID is not a failure.
gate_suspend() {
	orphan_begin
	_s=$(SR_KIND="$1" sh "$HERE/probes/suspend-build.sh" >/dev/null 2>&1; if [ -n "$DARLING_LOCK_HELD" ]; then SR_KIND="$1" DARLING_SRC_DIR="$SRCD" sh "$HERE/probes/suspend-run.sh" 2>/dev/null
	else lockf -t 0 "$DARLING_BUILD_DIR/.darling-run.lock" env DARLING_LOCK_HELD=1 SR_KIND="$1" DARLING_SRC_DIR="$SRCD" sh "$HERE/probes/suspend-run.sh" 2>/dev/null; [ $? -eq 75 ] && echo "$2 skipped lock-busy"; fi | grep -a "^$2 \|^RUN-INVALID" | tail -1)
	echo "${_s:-$2 fail no-verdict}"
	case "$_s" in *" pass=y"|*"skipped"*|RUN-INVALID*) ;; "") echo "STAGECHK FAIL $3=FAIL"; stage_fail;; *) echo "STAGECHK FAIL $3=FAIL kind=guest"; stage_fail;; esac
	orphan_end "$2"
}
if [ "${STAGE_GATE_SUSPEND_RWLOCK_RUN:-0}" = 1 ]; then gate_suspend rwlock SUSPEND-RWLOCK suspend-rwlock
elif [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ]; then echo "SUSPEND-RWLOCK skipped (RUN=0)"; fi
if [ "${STAGE_GATE_SUSPEND_MUTEX_RUN:-0}" = 1 ]; then gate_suspend mutex SUSPEND-MUTEX suspend-mutex
elif [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ]; then echo "SUSPEND-MUTEX skipped (RUN=0)"; fi
if [ "${STAGE_GATE_SUSPEND_CV_RUN:-0}" = 1 ]; then gate_suspend cv SUSPEND-CV suspend-cv
elif [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ]; then echo "SUSPEND-CV skipped (RUN=0)"; fi
}
# STAGE_GATE_WINDOW_RUN=1 also runs the window draw probe (WINDOW-DRAW-VERDICT line: an NSWindow with a red background must
# map in an own headless sway and show that colour in a grim snapshot; own sway and darlingserver, off by default).
if [ "${STAGE_GATE_WINDOW_RUN:-0}" = 1 ]; then
	wdv=$(DARLING_SRC_DIR="$SRCD" sh "$HERE/window-draw-probe.sh" 2>&1 | grep -a "^WINDOW-DRAW-VERDICT"); echo "$wdv"
	# one line per window (plain, modal alert): both must pass
	[ "$(echo "$wdv" | grep -c "^WINDOW-DRAW-VERDICT pass")" = 2 ] && ! echo "$wdv" | grep -q "verdict fail\|VERDICT fail" || { echo "STAGECHK FAIL window=FAIL${wdv:+ kind=guest}"; stage_fail; }
fi
# STAGE_GATE_WINDOW_GATE_RUN=1 runs the window probe gate (one headless sway, many window probes; off by default).
if [ "${STAGE_GATE_WINDOW_GATE_RUN:-0}" = 1 ]; then
	wgv=$(DARLING_SRC_DIR="$SRCD" sh "$HERE/window-draw-probe.sh" --gate 2>&1 | grep -a "^WINDOW-GATE-VERDICT"); echo "$wgv"
	echo "$wgv" | grep -q "^WINDOW-GATE-VERDICT pass " || { echo "STAGECHK FAIL window-gate=FAIL${wgv:+ kind=guest}"; stage_fail; }
fi
# AUDIO-OUT: the null output device reaches a host fake sndiod (AUDIO-OUT-PROBE-VERDICT); audio-out-probe.sh raises
# the fake itself in its own work directory, stops it by pid, and guest-probe.sh runs audio-out-probe alone.
# STAGE_GATE_AUDIOOUT_RUN=0 turns it off.
if [ "${STAGE_GATE_AUDIOOUT_RUN:-1}" = 1 ]; then gate_probe AUDIO-OUT-PROBE audio-out-probe.sh
elif [ "${STAGE_GATE_RUN_ALL:-0}" = 1 ]; then echo "AUDIO-OUT-PROBE-VERDICT skipped (RUN=0)"; fi
# LAYER-DRAW: layer output as a browser's software path uses it, in an own headless sway (LAYER-DRAW-VERDICT, about
# 20 s): the pixels of the drawn layer tree and, inside the guest, the CA names taken from QuartzCoreExtras, layer
# context detaching, transaction groups and the IOSurface use count.
# STAGED-MUTATED: after the last shared-staging probe the staged overlay files must hash as they did right after staging.
if [ "$STAGED_ONCE" = 1 ]; then
	stage_check || { echo "STAGECHK FAIL staged-mutated=FAIL (staged tree mutated)"; stage_fail; }
fi
# CoreGraphics must carry the NULL-safe CGColor accessors (cg-color-nullsafe.py); overlay and staged copy are both checked.
cgp=ok; CGR=System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics
for f in "$DARLING_OVERLAY/$CGR" "$SO/$CGR"; do
	[ -f "$f" ] || continue
	python3 "$HERE/cg-color-nullsafe.py" --check "$f" >/dev/null 2>&1 || cgp=FAIL
done
[ -f "$DARLING_OVERLAY/$CGR" ] || cgp=FAIL
if [ "$cgp" = FAIL ]; then
	echo "STAGECHK FAIL cgpatch=FAIL (CoreGraphics CGColor accessors not NULL-safe; run build-freebsd/cg-color-nullsafe.py on the overlay and staged copy)"; stage_fail
fi
# No script here or in probes/ may stop processes by name (pkill/killall hit other users' processes): comments are
# ignored, this file and the test of this check are skipped (they name the words). NOKILL_DIR overrides the scanned
# directory (for tests).
# START_NOKILL
# Contract: nk=FAIL and nkf = the names of the scripts of the directory and of its probes/ that call pkill or killall;
# a script that cannot be read is nk=FAIL too. One pass of one program over all of them (three processes per script
# took tens of seconds).
nk=ok; nkf=""; NKD="${NOKILL_DIR:-$HERE}"
_nkl=$(LC_ALL=C awk '
	{ sub(/#.*/, "") }
	/(^|[^[:alnum:]_-])(pkill|killall)([^[:alnum:]_-]|$)/ {
		n = FILENAME; sub(/.*\//, "", n)
		if (n != "stage-gate.sh" && n != "gate-host-side-test.sh" && !(n in seen)) { seen[n] = 1; printf " %s", n }
	}
' "$NKD"/*.sh $(ls "$NKD"/probes/*.sh 2>/dev/null)) || { nk=FAIL; _nkl="$_nkl (unreadable script)"; }
[ -z "$_nkl" ] || { nk=FAIL; nkf="$_nkl"; }
# END_NOKILL
if [ "$nk" = FAIL ]; then
	echo "STAGECHK FAIL nokill=FAIL (name-based process kill in:${nkf}; stop own processes by pid)"; stage_fail
fi
# Disk guards must exist and be overridable (static check only: disk-guard-selftest.sh runs chrome-series.sh, which runs this gate).
dg=ok
grep -q SERIES_DISK_MAX "$HERE/chrome-series.sh" && grep -q SERIES_DISK_STOP "$HERE/chrome-sr-batch.sh" \
	&& [ -f "$HERE/disk-guard-selftest.sh" ] && sh -n "$HERE/disk-guard-selftest.sh" || dg=FAIL
if [ "$dg" = FAIL ]; then
	echo "STAGECHK FAIL diskguard=FAIL (SERIES_DISK_MAX/SERIES_DISK_STOP guard or disk-guard-selftest.sh missing)"; stage_fail
fi
# STAGED-DRIFT: no .c may be compiled from a staged copy (it would shadow the tree the series patches). Table: fixed strings that
# name a staged source directory (literal and shell variable spellings); scanned in build-*.sh, comments ignored. pass files=0 when none.
# START_STAGED_DRIFT
# Contract: sd = the number of such lines in build-*.sh, sdf = the scripts that have one; a script that cannot be read
# counts as one. One pass of one program over all of them.
_sdl=$(LC_ALL=C awk '
	BEGIN { n = split("pthread-staged/|${PTHREAD_STAGED}/|$PTHREAD_STAGED/", K, "|") }
	{ sub(/#.*/, "") }
	{ for (i = 1; i <= n; i++) if (index($0, K[i]) > 0 && $0 ~ /\.c([^[:alnum:]_]|$)/) {
		f = FILENAME; sub(/.*\//, "", f); if (!(f in seen)) { seen[f] = 1; names = names " " f }; c++; break } }
	END { print c + 0 names }
' "$HERE"/build-*.sh) || _sdl="1 (unreadable script)"
sd=${_sdl%% *}; sdf=${_sdl#"$sd"}
# END_STAGED_DRIFT
if [ "$sd" = 0 ]; then echo "STAGED-DRIFT pass files=0"; else echo "STAGED-DRIFT fail files=$sd in:$sdf"; echo "STAGECHK FAIL staged-drift=FAIL"; stage_fail; fi
# darling.toml vs its generated files (gen-from-schema.py --check): one line SCHEMA-DRIFT pass|FAIL; FAIL fails the gate.
python3 "$HERE/gen-from-schema.py" --check --out "$DARLING_BUILD_DIR" || { echo "STAGECHK FAIL schema-drift=FAIL"; stage_fail; }
# START_SYSCALL_ARG_WIDTH
# A handler must take every argument XNU's prototype gives, at its width: an int where XNU has a 64-bit size
# cuts it without a word (syscall-arg-width-check.py, sources only): one line ARG-WIDTH pass|FAIL; FAIL fails the gate.
python3 "$HERE/syscall-arg-width-check.py" --selftest && python3 "$HERE/syscall-arg-width-check.py" --xnu "$SRCD/src/external/xnu" \
	|| { echo "STAGECHK FAIL syscall-arg-width=FAIL"; stage_fail; }
# END_SYSCALL_ARG_WIDTH
# START_UTTYPE_TABLE
# The type table of UniformTypeIdentifiers is what CoreServices declares (gen-uttype-table.py --check, sources only):
# one line UTTYPE-TABLE pass|FAIL; FAIL fails the gate.
python3 "$HERE/gen-uttype-table.py" --check || { echo "STAGECHK FAIL uttype-table=FAIL"; stage_fail; }
# END_UTTYPE_TABLE
# START_LINUX_SYSCALLS
# Every Linux syscall number the guest library can issue is dispatched by mldr or listed with a reason
# (linux-syscall-coverage.py --check, sources only): one line LINUX-SYSCALLS pass|FAIL; FAIL fails the gate.
python3 "$HERE/linux-syscall-coverage.py" --check --src "$SRCD/src/startup/mldr/freebsd_syscall_trap.c" \
	--guest "$SRCD/src/external/xnu/darling/src/libsystem_kernel" \
	|| { echo "STAGECHK FAIL linux-syscalls=FAIL"; stage_fail; }
# END_LINUX_SYSCALLS
# START_POST_BUILD_SELFTESTS
# Built-tree selftests: after the build the host has DARLING_BUILD_DIR, the overlay, built host tools and
# darlingserver, so these are no longer "guest" rows nobody calls. gate_probe gives them the same run lock,
# orphan guard and "<NAME>-VERDICT" convention as the probes above; each script prints its own verdict.
# Their limits are measured inside the checks, not guessed here: resume-selftest.sh ends its DSERVER_RESUME_SELFTEST
# bursts under sudo in a private dserver-prefix.sh prefix after 300 s, throw-trace-selftest.sh uses WAIT=150 for its
# guest launch, and the migcom and disk-guard checks finish in seconds on a built tree. disk-guard-selftest.sh runs
# chrome-series.sh, whose batch calls this gate again, so the whole section stays out of a series gate.
if [ "${CHROME_SERIES_GATE:-0}" != 1 ]; then
	gate_probe RESUME resume-selftest.sh
	gate_probe DTAPE-MIG dtape-mig-fail-test.sh
	gate_probe THROW-TRACE throw-trace-selftest.sh
	gate_probe DISK-GUARD disk-guard-selftest.sh
fi
# END_POST_BUILD_SELFTESTS
# One tree, one final build, nothing grows: keep-one-check.sh --clean-sockets first removes stale mldr sockets (dead pid, unheld, >5 min; line KEEP-ONE sockets ...), the check itself is read-only.
# keepone is reported as exactly three outcomes (decision 22.11 19:14; the gate never applies, only --clean-sockets):
#   pass             KEEP-ONE verdict=pass.
#   fail-apply-ok    the check fails, total <= max, and every candidate is a path --apply is allowed to delete
#                    (apply_check=ok of keep-one-check.sh --with-apply-check). A previous run's leftovers, not a broken tree: the gate
#                    goes on and exits 0. NOT a silent pass: the line says keepone=fail-apply-ok.
#   FAIL             total > max, or a candidate --apply would refuse (apply_check=refused). Only this one is red and
#                    fails the gate.
# STAGE_GATE_KEEPONE=0 opts out of the verdict entirely (keepone=skip); the default in the full gate is 1.
ko=skip
if [ -f "$HERE/keep-one-check.sh" ]; then
	_ko_root="${KEEPONE_ROOT:-$(dirname "$DARLING_BUILD_DIR")}"
	export KEEPONE_ROOT="$_ko_root"
	sh "$HERE/keep-one-check.sh" --clean-sockets 2>&1 | tail -1
	_kv=$(sh "$HERE/keep-one-check.sh" --with-apply-check 2>/dev/null); _krc=$?; kol=$_kv
	# start keepone_verdict
	# START_KEEPONE_VERDICT
	# Contract: kol is the one KEEP-ONE verdict line; sets ko=pass|fail-apply-ok|FAIL and prints the STAGECHK FAIL line
	# only for FAIL, so an unremovable or over-limit tree is the one red outcome.
	ko_out() { # $1 = verdict-line, $2 = its rc
		case "$1" in "KEEP-ONE verdict=pass"*) ko=pass; return 0;; esac
		case "$1" in
		"KEEP-ONE verdict=fail"*)
			# over= is a field, not the line suffix: later fields may follow it
			_ov=$(printf '%s\n' "$1" | tr ' ' '\n' | sed -n 's/^over=//p')
			case "$_ov" in
			1) ko=FAIL; echo "STAGECHK FAIL keepone=FAIL ($1; total exceeds max, cleanup cannot fix it)"; return 0;;
			0) ;;
			*) ko=FAIL; echo "STAGECHK FAIL keepone=FAIL ($1; no over= field)"; return 0;;
			esac
			# the verdict run answers it for the same candidates; a line without the field is asked again
			_ac=$(printf '%s\n' "$1" | tr ' ' '\n' | sed -n 's/^apply_check=//p')
			[ -n "$_ac" ] || { sh "$HERE/keep-one-check.sh" --apply-check >/dev/null 2>&1 && _ac=ok; }
			if [ "$_ac" = ok ]; then
				ko=fail-apply-ok
			else
				ko=FAIL; echo "STAGECHK FAIL keepone=FAIL ($1; --apply-check refused a candidate, cleanup cannot remove it)"
			fi
			return 0;;
		esac
		if [ "$2" = 2 ]; then
			# rc 2 with no "verdict=" word in the line is a usage error, not a verdict fail
			ko=FAIL; echo "STAGECHK FAIL keepone=FAIL ($1; keep-one-check usage error, not a verdict)"; return 0
		fi
		ko=FAIL; echo "STAGECHK FAIL keepone=FAIL ($1; no KEEP-ONE verdict line)"; return 0
	}
	# END_KEEPONE_VERDICT
	ko_out "$kol" "$_krc"
	if [ "$ko" = FAIL ] && [ "${STAGE_GATE_KEEPONE:-0}" = 1 ]; then stage_fail; fi
	if [ "$ko" = FAIL ] && [ "${STAGE_GATE_KEEPONE:-0}" != 1 ]; then ko="FAIL(skip)"; fi
fi
# Restage group (own staging each, see restage_group): the shared staging is over, the probes get their default refresh back.
unset STAGE_GATE_KEEP_STAGED
cfinit_run_group
restage_group
# START_FRAMEWORK_CHECK
# Contract: --check fails with the framework name on installed-vs-build mismatch; --key carries
# installed==build md5 for every framework in the stage list into the PROVENANCE line.
_FGV=""
if [ -f "$_FGHERE/framework-rebuild-guard.sh" ]; then
	_FGV=$(DARLING_SRC_DIR="$_DSRCD" OVERLAY="$DARLING_OVERLAY" BUILD="$DARLING_BUILD_DIR" \
		sh "$_FGHERE/framework-rebuild-guard.sh" --key)
	DARLING_SRC_DIR="$_DSRCD" OVERLAY="$DARLING_OVERLAY" BUILD="$DARLING_BUILD_DIR" \
		sh "$_FGHERE/framework-rebuild-guard.sh" --check || { echo "STAGECHK FAIL framework=FAIL"; stage_fail; }
fi
# END_FRAMEWORK_CHECK
# START_GATE_EXTRAS_SOURCE
# Contract: the marker extras is installed into the staged tree from this tree's fresh build output,
# not the stale base-overlay copy. This runs after every staging/probe so the tree the runs keep is
# the one the gate green-lit. The guarded installer refuses before its first overlay write and the
# refusal is a named stage failure.
. "$HERE/loaded-dylib-check.sh"
if _ies_line=$(install_extras_source); then
	echo "$_ies_line"
else
	echo "STAGECHK FAIL $_ies_line"; stage_fail
fi
# END_GATE_EXTRAS_SOURCE
if [ -z "$bad" ] && [ "$ML" != none ] && [ "$RED" = 0 ]; then
	echo "STAGECHK ok cfinit=ok cgpatch=$cgp nokill=$nk diskguard=$dg keepone=$ko images=$n mldr=$ML restaged=[${fixed# }] key:$sel frameworks=[$_FGV]"; exit 0
fi
if [ "$RED" = 1 ] && [ -z "$bad" ] && [ "$ML" != none ]; then
	echo "STAGECHK FAIL red lines above (STAGE_GATE_RUN_ALL=1); images=$n mldr=$ML"
else
	echo "STAGECHK FAIL images=$n mldr=$ML$MLWHY mismatches:${bad:- none}"
fi
exit 1
