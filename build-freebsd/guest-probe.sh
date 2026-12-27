#!/bin/sh
# guest-probe.sh - build one probe from tests/src and run it in the guest: the one way to do both.
# START_AI_HEADER
# MODULE: build-freebsd/guest-probe.sh
# PURPOSE: a probe is a C file; everything around it (compile, link, the shared run lock, the launch, stopping only what
#   this run started, the verdict) is the same for all of them and lives here.
# INTERFACE: sh build-freebsd/guest-probe.sh <probe> [wait-secs] [verdict]
#   <probe>    tests/src/<probe>.c, built into tests/<probe>-macho
#   <verdict>  how the probe starts its verdict line; default PROBE. Pass is "<verdict>-OK ..." or "<verdict> pass ...",
#   fail is "<verdict>-FAIL ..." or "<verdict> fail ...", the word in either case
#   A probe that cannot see from inside the guest whether the case it tests happened says in the header of its source
#   what the run must hold: "PROBE-ENV: VAR=value ..." (added to the guest launch, PROBE_ENV overrides it) and
#   "PROBE-EVIDENCE: <fixed string>" (in the run log). It ends with "<verdict>-RAN ...": "<verdict>-OK ... hits=<N>" when
#   the log holds the string, "<verdict>-UNTESTED ..." when it does not.
#   A probe that needs more than the system library names each other one in its header, a line "PROBE-LINK:
#   <path under the overlay>". One that has to carry a code signature says "PROBE-SIGNED: adhoc".
#   Env: DARLING_SRC_DIR, DARLING_BUILD_DIR, DARLING_OVERLAY; PROBE_ENV - extra VAR=value words for the guest;
#   DARLING_NODE_LOCK - lock of the guest root when several build directories share it; DARLING_SMOKE_REFRESH=1 - stage
#   the guest root anew (over a minute); by default it is reused, each tree checked against the overlay by md5.
#   PROBE_SERVER_KILL=<secs> - the probe asks for its server to be killed with a "<verdict> kill-server" line; every
#   process of the run must then end within <secs>, at least two of them saying that the server is gone.
#   Prints the verdict line. Exit 0 pass, 1 fail or no verdict, 2 not run (setup, stale guest images, lock busy),
#   3 ran without meeting the case under test.
# END_AI_HEADER
NAME="${1:?usage: guest-probe.sh <probe> [wait-secs] [verdict]}"; WAIT="${2:-180}"; VERDICT="${3:-PROBE}"
SRC="${DARLING_SRC_DIR:?}"; BD="${DARLING_BUILD_DIR:?}"; OD="${DARLING_OVERLAY:?}"
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
. "${SRC}/build-freebsd/probe-launch.sh"
SUDO="${PROBE_SUDO-sudo}"

# START_CONTRACT_LIST
# sh build-freebsd/guest-probe.sh --list=<file> [wait-secs]
# <file> (a path, or a name in build-freebsd) has a line "<probe> <limit seconds> [full] [VAR=value ...]" per probe.
# tests/src/guest-contracts-runner.c runs them one after another in one guest, each in its own process group with the
# words of its line in its environment. A "full" line runs only with GUEST_CONTRACTS_FULL=1. The verdict of a probe is
# its own "PROBE-OK"/"PROBE-FAIL" line. The last line is "GUEST-CONTRACTS-VERDICT pass|FAIL ok=N [fail=M probe:why ...]
# [full-only=K]", with "PROBE-DETAIL GUEST-CONTRACTS: ..." lines for every failed probe before it. A probe whose source
# declares PROBE-ENV or PROBE-EVIDENCE cannot be listed.
# A probe that failed only because its time ran out, while the machine got less than STARVED_SHARE percent of its
# processor (build-freebsd/host-meter.c measures it all through the list), is not measured: it runs once more alone, and
# that is its result. The verdict line counts such probes: "... retried=R".
# A probe says that its own time ran out with a line "PROBE-FAIL timeout ..." or "PROBE-HANG ...".
# A line with PROBE_SERVER_KILL=<secs> among its words is the departure of the server: the probe asks for the kill with a
# "PROBE kill-server" line, and the verdict of the line is what happens then, as in a run of that probe alone, with the
# runner as one more process that has to say why it ends. The guest ends with its server, so such a line runs last,
# wherever it is written, and there is one at most. It runs as "<probe>.server-kill", so the probe may have an ordinary
# line too.
# Env also: DARLING_LOCK_HELD - the caller holds the run lock of the build directory already (the run of one probe
# honours it too); PROBE_SUDO, PROBE_CC, PROBE_LD - the commands to use (the self-test has no guest and no compiler);
# PROBE_HOST_CC - the compiler of the meter, PROBE_METER - a command that writes its lines instead (the self-test).
# Contract: a list that is empty or has a line nobody can read is a failure, never a pass of nothing.
LIST=; NAMES=; PLAN=; FULL_ONLY=0
case "$NAME" in
--list=*)
	LIST="${NAME#--list=}"; NAME=guest-contracts
	case "$LIST" in /*) ;; *) LIST="${SRC}/build-freebsd/${LIST}" ;; esac
	PLAN=$(LC_ALL=C awk -v full="${GUEST_CONTRACTS_FULL:-0}" '
		/^[[:space:]]*(#|$)/ { next }
		{
			marked = $3 == "full"
			bad = NF < 2 || $1 !~ /^[a-z0-9][a-z0-9_-]*$/ || $2 !~ /^[1-9][0-9]*$/
			departs = 0
			for (i = marked ? 4 : 3; i <= NF; i++) {
				if ($i !~ /^[A-Za-z_][A-Za-z0-9_]*=/) bad = 1
				if ($i ~ /^PROBE_SERVER_KILL=/) { departs++; if ($i !~ /=[1-9][0-9]*$/) bad = 1 }
			}
			entry = departs ? $1 ".server-kill" : $1
			if (departs > 1 || (departs && departures++) || seen[entry]++) bad = 1
			if (bad) { print "bad line " NR ": " $0 > "/dev/stderr"; failed = 1; next }
			if (marked && full != 1) { left++; next }
			if (marked) $3 = ""
			$1 = entry
			if (departs) departure = $0; else print
		}
		END { if (departure != "") print departure; if (left) print "full-only " left; exit failed }' "$LIST") &&
		FULL_ONLY=$(printf '%s\n' "$PLAN" | awk '$1 == "full-only" { n = $2 } END { print n + 0 }') &&
		PLAN=$(printf '%s\n' "$PLAN" | awk '$1 != "full-only"') && [ -n "$PLAN" ] ||
		{ echo "GUEST-CONTRACTS-VERDICT FAIL not run: the list is empty or unreadable: $LIST"; exit 2; }
	NAMES=$(printf '%s\n' "$PLAN" | awk '{ printf "%s ", $1 }') ;;
esac
# END_CONTRACT_LIST

not_run() { # reason
	[ -z "$LIST" ] || { echo "GUEST-CONTRACTS-VERDICT FAIL not run: $1"; exit 2; }
	echo "${VERDICT}-FAIL ${NAME} not run: $1"
	exit 2
}

# START_METER
# Contract: the meter runs from before the first guest of a list until the script ends, its lines in METER_LOG; it
# holds no lock and no pipe of the caller.
METER_LOG="${BD}/${NAME}.meter"
_meter_pid=
meter_start() {
	: >"$METER_LOG"
	[ -n "$METER" ] || return 0
	"$METER" 86400 >"$METER_LOG" 2>&1 8>&- 9>&- &
	_meter_pid=$!
}
meter_stop() {
	[ -n "${_meter_pid:-}" ] || return 0
	kill "$_meter_pid" 2>/dev/null
	wait "$_meter_pid" 2>/dev/null
	_meter_pid=
}
# END_METER

# START_PROCESSOR_SHARE
# Contract: meter_share <from> <to> (seconds of the day) prints "<share> <samples> <mean ms> <fastest ms>": the share of
# its processor the machine got then, in percent, as the meter's work at its fastest (5th percentile of the whole run)
# against its mean work of those seconds. Nothing when there are too few lines to say: under 100 of the run or under 20
# of the window. A time that ran out under STARVED_SHARE percent is not measured; more than AGAIN_MOST of them in one run
# are not the bad luck of one, none runs again. selftests-run.sh takes this section and START_METER for its rows.
# why 50: in paired samples with the hypervisor's own account, the share was 67 or more while the processor waited for
# less than a quarter of the time it was wanted, and 48 or less while it waited for half or more.
STARVED_SHARE=50
AGAIN_MOST=8
meter_share() {
	_fast=$(LC_ALL=C awk 'NF == 3 && $2 + 0 > 0 { print $2 }' "$METER_LOG" 2>/dev/null | LC_ALL=C sort -n |
		LC_ALL=C awk '{ w[NR] = $1 } END { if (NR >= 100) print w[int(NR / 20) + 1] }')
	[ -n "$_fast" ] || return 0
	LC_ALL=C awk -v from="$1" -v to="$2" -v fast="$_fast" '
		NF == 3 && $1 + 0 >= from + 0 && $1 + 0 <= to + 0 && $2 + 0 > 0 { n++; sum += $2 }
		END {
			if (n < 20) exit
			share = int(100 * fast * n / sum)
			printf "%d %d %.2f %.2f\n", (share > 100 ? 100 : share), n, sum / n, fast
		}' "$METER_LOG"
}
# END_PROCESSOR_SHARE

# START_CHECK_GUEST_IMAGES
# Contract: a verdict is about the tree, so no probe runs on a kernel library or dyld that is not its recorded build.
sh "${SRC}/build-freebsd/guest-images.sh" --check >&2 || not_run "guest images are stale"
# END_CHECK_GUEST_IMAGES

# START_BUILD_PROBE
SDK_FLAT="${BSD_SDK_FLAT:-${BD}/bundle-principal-class-test/sdk-flat}"
[ -d "${SDK_FLAT}/usr/include" ] || { echo "FATAL: no flattened SDK at ${SDK_FLAT}" >&2; exit 2; }
WORK=$(mktemp -d "${BD}/${NAME}-test.XXXXXX") || exit 2
trap 'probe_owned_kill; meter_stop; rm -rf "$WORK"' EXIT
trap 'exit 2' INT TERM HUP
build_probe() { # name [entry]: tests/src/<name>.c -> tests/<entry>-macho; the entry is the name unless given
	_as=${2:-$1}
	_link=
	for _l in $(sed -n 's/^ \* *PROBE-LINK: *\([^ ]*\).*/\1/p' "${SRC}/tests/src/$1.c" 2>/dev/null); do
		_link="$_link ${OD}/$_l"
	done
	_sign=
	grep -q '^ \* *PROBE-SIGNED: adhoc' "${SRC}/tests/src/$1.c" 2>/dev/null && _sign=-adhoc_codesign
	"${PROBE_CC:-clang}" -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 -O1 -w \
		-I"${SRC}/tests/vendor/fakesdk" -I"${SDK_FLAT}/usr/include" \
		-c "${SRC}/tests/src/$1.c" -o "${WORK}/${_as}.o" &&
	"${PROBE_LD:-ld64.lld}" -w -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot "${OD}" -Z ${_sign} \
		-o "${WORK}/${_as}" "${WORK}/${_as}.o" ${_link} "${OD}/usr/lib/libSystem.B.dylib" &&
	install -m 755 "${WORK}/${_as}" "${SRC}/tests/${_as}-macho"
}
BROKEN=
METER=
if [ -z "$LIST" ]; then
	build_probe "$NAME" || exit 2
else
	METER=${PROBE_METER:-}
	if [ -z "$METER" ]; then
		if "${PROBE_HOST_CC:-cc}" -O2 -o "${WORK}/host-meter" "${SRC}/build-freebsd/host-meter.c" >&2; then
			METER="${WORK}/host-meter"
		else
			echo "PROBE-DETAIL GUEST-CONTRACTS: the processor meter did not build, no probe runs again"
		fi
	fi
	build_probe guest-contracts-runner >&2 || not_run "the runner did not build"
	for _n in $NAMES; do
		# a probe that does not build fails alone, and the build of an earlier tree must not run in its place
		rm -f "${SRC}/tests/${_n}-macho"
		# one run has one launch environment and one log: it cannot hold what such a probe declares
		if grep -qE '^ \* *PROBE-(ENV|EVIDENCE):' "${SRC}/tests/src/${_n%.server-kill}.c" 2>/dev/null; then
			BROKEN="$BROKEN ${_n}:needs-own-launch"
		elif ! build_probe "${_n%.server-kill}" "$_n" >&2; then
			BROKEN="$BROKEN ${_n}:build"
		fi
	done
fi
# END_BUILD_PROBE

# START_CONTRACT_VERDICT
# Contract: a probe passes only when the log between its BEGIN and its END has its own PROBE-OK line and no PROBE-FAIL
# line, and it ended with status 0. Every listed probe is reported, whatever happened to the others. A server that
# crashed fails the list even when every probe had its say before that. A reply dropped by the server for a socket whose
# peer is still alive fails the list as server:reply-socket-unlinked, and contracts silent for 240 s fail as
# stalled-after:<probe>:no-contract-end(240s). The lines after "CONTRACT-AGAIN <name>" are a
# second run of that probe, and the first one counts no more.
# "contracts_verdict late" prints no verdict but "<name> <from> <to>" for each probe that failed only because its time
# ran out: no PROBE-FAIL line of another kind, no line of a failed case (the word FAIL, FAILED or BAD, a field that is
# "bad", "fail", "nil" or "NULL", a "<TAG>-F " line or "check failed: "), and a limit of the runner, its own alarm (signal 14), a line "PROBE-FAIL timeout ..." or
# "PROBE-HANG", or for the departure processes still running at the end of their limit.
contracts_verdict() {
	LC_ALL=C awk -v names="$NAMES" -v broken="$BROKEN" -v full_only="$FULL_ONLY" -v mode="${1:-}" -v again="${AGAIN:-}" \
		-v departure="$DEPARTURE" -v departed="$DEPARTED" -v departed_at="${DEPARTED_AT:-}" '
	{ tail1 = tail2; tail2 = tail3; if (NF) tail3 = $0 }
	# anywhere in the line: the launcher may write after a line the guest has not finished
	{ at = index($0, "[launch] DSERVER-CRASH ") }
	at { crash = substr($0, at); next }
	{ at = index($0, "[dserver-rpc] FAIL reply-socket-unlinked ") }
	at { replygone = substr($0, at); next }
	{ at = index($0, "[launch] GUEST-CONTRACTS-STALL ") }
	at { stalled = substr($0, at); sub(/^\[launch\] GUEST-CONTRACTS-STALL /, "", stalled); next }
	$1 == "CONTRACT-BEGIN" { cur = $2; began[cur] = 1; from[cur] = $3; next }
	$1 == "CONTRACT-END" { ended[$2] = $3; to[$2] = $4; cur = ""; next }
	$1 == "CONTRACT-AGAIN" {
		x = $2
		delete began[x]; delete ended[x]; delete failed[x]; delete passed[x]; delete late[x]; delete wrong[x]
		for (k = 1; k <= 3; k++) delete last[x, k]
		cur = ""; next
	}
	cur != "" && NF {
		if (/^PROBE-FAIL/) {
			if (failed[cur] == "") failed[cur] = $0
			if (/^PROBE-FAIL timeout /) late[cur] = 1
			else wrong[cur] = 1
		}
		else if (/^PROBE-HANG/) late[cur] = 1
		else if (/^PROBE-OK/) passed[cur] = $0
		# the line of one case that failed, ahead of the last word of the probe
		else if (/(^|[^A-Za-z_])(FAIL|FAILED|BAD)([^A-Za-z_]|$)|^[A-Z]+-F |check failed: /) wrong[cur] = 1
		else if (/(^|[ \t])(bad|fail|nil|NULL)([ \t]|$)/) wrong[cur] = 1
		last[cur, 1] = last[cur, 2]; last[cur, 2] = last[cur, 3]; last[cur, 3] = $0
	}
	END {
		n = split(names, name, " ")
		m = split(broken, item, " ")
		for (i = 1; i <= m; i++) { split(item[i], part, ":"); not_built[part[1]] = part[2] }
		for (i = 1; i <= n; i++) {
			x = name[i]; why = ""
			if (x in not_built) why = not_built[x]
			else if (failed[x] != "") why = "fail"
			else if (!(x in began)) why = "not-started"
			# the guest ends with its server: the host says how that went, the probe has no END and no verdict
			else if (x == departure && index(departed, "PROBE-OK ") == 1) passed[x] = departed
			else if (x == departure) why = departed == "" ? "no-kill-request" : "departure"
			else if (!(x in ended)) why = "did-not-end"
			else if (passed[x] == "") why = "no-verdict(" ended[x] ")"
			else if (ended[x] != "exit=0") why = ended[x]
			if (mode == "late") {
				if (why == "" || (x in not_built) || crash != "") continue
				outoftime = !(x in wrong) && ((x in late) || ended[x] ~ /^timeout=/ || ended[x] == "signal=14")
				end = to[x]
				# the departure has no END line once the kill was asked for: the host says what ran out
				if (x == departure && departed != "") {
					outoftime = !(x in wrong) && departed ~ /^PROBE-FAIL .* still running [0-9]+s after /
					end = departed_at
				}
				if (outoftime && from[x] != "" && end != "") print x, from[x], end
				continue
			}
			if (why == "") { good++; print passed[x]; continue }
			bad = bad " " x ":" why
			say = "PROBE-DETAIL GUEST-CONTRACTS: " x ": "
			if (failed[x] != "") { print say failed[x]; continue }
			if (why == "departure") { print say departed; continue }
			print say why
			for (k = 1; k <= 3; k++) if (last[x, k] != "") print say last[x, k]
			if (why == "not-started") lost = 1
		}
		if (mode == "late") exit 0
		if (lost) {
			say = "PROBE-DETAIL GUEST-CONTRACTS: end of the log: "
			if (tail1 != "") print say tail1
			if (tail2 != "") print say tail2
			if (tail3 != "") print say tail3
		}
		if (crash != "") { bad = bad " server:crash"; print "PROBE-DETAIL GUEST-CONTRACTS: server: " crash }
		if (replygone != "") { bad = bad " server:reply-socket-unlinked"; print "PROBE-DETAIL GUEST-CONTRACTS: server: " replygone }
		if (stalled != "") { bad = bad " stalled-after:" stalled; print "PROBE-DETAIL GUEST-CONTRACTS: stalled-after: " stalled }
		left = full_only > 0 ? " full-only=" full_only : ""
		retried = split(again, one, " ")
		if (retried > 0) left = left " retried=" retried
		if (n > 0 && bad == "") { print "GUEST-CONTRACTS-VERDICT pass ok=" good left; exit 0 }
		print "GUEST-CONTRACTS-VERDICT FAIL ok=" (good + 0) " fail=" (n - good) bad left
		exit 1
	}' "$LOG"
}
# END_CONTRACT_VERDICT

# START_SERVER_DEPARTURE
# Contract: the run loses its darlingserver the hard way and every guest process ends by itself, _need of them (2 when
# unset) saying why. The tree is taken before the kill, orphans leave it. What is still running after the wait is
# killed by pid.
server_departure() {
	_server= _guests=
	for _p in $(_pl_descendants "$_pl_pid"); do
		case "$(ps -o comm= -p "$_p" 2>/dev/null)" in
			darlingserver) _server="$_server $_p" ;;
			sudo|timeout|launch-dynamic|"") ;;
			*) _guests="$_guests $_p" ;;
		esac
	done
	if [ -z "$_server" ] || [ -z "$_guests" ]; then
		echo "${VERDICT}-FAIL ${NAME} not run: no server or no guest process in the run"
		return 2
	fi
	probe_server_end $_server
	_until=$(($(date +%s) + PROBE_SERVER_KILL))
	while :; do
		_left=
		for _p in $_guests; do
			case "$(ps -o state= -p "$_p" 2>/dev/null)" in ""|Z*) ;; *) _left="$_left $_p" ;; esac
		done
		[ -n "$_left" ] && [ "$(date +%s)" -lt "$_until" ] || break
		sleep 1
	done
	_said=$(grep -ac "darlingserver is gone" "$LOG")
	if [ -n "$_left" ]; then
		for _p in $_left; do
			echo "still running: $(ps -o pid=,state=,command= -p "$_p" 2>/dev/null)" >&2
			${SUDO:+$SUDO -n} kill -KILL "$_p" 2>/dev/null
		done
		echo "${VERDICT}-FAIL ${NAME} still running ${PROBE_SERVER_KILL}s after the server was killed:$_left"
		return 1
	fi
	if [ "$_said" -lt "${_need:-2}" ]; then
		echo "${VERDICT}-FAIL ${NAME} processes ended without saying that the server is gone ($_said lines)"
		return 1
	fi
	echo "${VERDICT}-OK ${NAME} server killed: $(echo $_guests | wc -w | tr -d ' ') processes ended, $_said said why"
}
# END_SERVER_DEPARTURE

# START_RUN_LOCKS
# Contract: the shell holds the locks on its descriptors, so they are freed however the run ends. A caller that holds
# the run lock of the build directory says so with DARLING_LOCK_HELD: asking for it again would wait on the caller.
take_locks() {
	exec 8>>"${DARLING_NODE_LOCK:-/dev/null}" 9>>"${BD}/.darling-run.lock"
	_fds="${DARLING_NODE_LOCK:+8}"
	[ -n "${DARLING_LOCK_HELD:-}" ] || _fds="$_fds 9"
	for _fd in $_fds; do
		lockf -t "${PROBE_LOCK_WAIT:-300}" $_fd || not_run "another run holds the lock"
	done
}
# END_RUN_LOCKS

# START_RUN_PLAN
# run_plan <plan lines> <seconds to wait>: one guest start for these lines, its output in LOG; DEPARTURE is the entry
# of the server kill among them, DEPARTED and DEPARTED_AT what the host saw of it and when.
# The wait also ends on the server's reply-socket-unlinked marker and on contracts silent for 240 s
# (the guard in probe_launch, which leaves _pl_stall for the verdict).
run_plan() {
	EXTRA=$(printf '%s\n' "$1" | awk '{ printf "%s%s-macho", (NR > 1 ? ":" : ""), $1 }')
	# only the end of the whole plan ends the wait: a crash that one probe logs must not stop the next ones. The
	# request to kill the server is such an end: it comes from the entry that runs last.
	DEPARTURE=$(printf '%s\n' "$1" | awk '$1 ~ /[.]server-kill$/ { print $1 }')
	DEPARTED=; DEPARTED_AT=
	_end='^CONTRACT-DONE \|^\[dserver-rpc\] FAIL reply-socket-unlinked '
	[ -z "$DEPARTURE" ] || _end="${_end}\|^PROBE kill-server"
	_pl_rc=0
	_pl_stall=
	PROBE_CONTRACT_LIMITS=$1
	probe_launch "$LOG" "$2" "$_end" \
		$SUDO timeout -k 5 "$(probe_outer_limit "$2")" env "DARLING_SRC_DIR=${SRC}" "DARLING_OVERLAY=${OD}" \
		"DARLING_BUILD_DIR=${BD}" "DARLING_TEST_BINARY=guest-contracts-runner-macho" \
		${DARLING_SMOKE_REFRESH:+"DARLING_SMOKE_REFRESH=$DARLING_SMOKE_REFRESH"} "DARLING_TEST_EXTRA_BINARIES=${EXTRA}" \
		"GUEST_CONTRACTS_PLAN=$1" ${PROBE_ENV} "${BD}/launch-dynamic" 8>&- 9>&- || _pl_rc=$?
	unset PROBE_CONTRACT_LIMITS
	if [ "$_pl_rc" = 4 ] && [ -n "$_pl_stall" ]; then
		printf '[launch] GUEST-CONTRACTS-STALL %s\n' "$_pl_stall" >> "$LOG"
	fi
	if [ "$_pl_rc" = 3 ]; then
		probe_owned_kill
		_pl_step=$(grep -a 'STAGE-STEP' "$LOG" 2>/dev/null | tail -1)
		not_run "the guest root did not stage in ${PROBE_STAGING_LIMIT:-300}s${_pl_step:+; last: $_pl_step}"
	fi
	if [ -n "$DEPARTURE" ] && grep -qa '^PROBE kill-server' "$LOG"; then
		_secs=$(printf '%s\n' "$1" | sed -n 's/^[^ ]*[.]server-kill .* PROBE_SERVER_KILL=\([0-9]*\).*/\1/p')
		# the runner waits for the probe: in a list it is one more process that has to say it
		DEPARTED=$(NAME=$DEPARTURE; VERDICT=PROBE; PROBE_SERVER_KILL=$_secs; _need=3; server_departure)
		DEPARTED_AT=$(date +%s)
	fi
	probe_owned_kill
}
# END_RUN_PLAN

# START_ASK_AGAIN
# Contract: a probe whose time ran out while the machine got less than STARVED_SHARE percent of its processor is not
# measured: it runs once more, alone, the same way, and that run is its result. Nothing else runs twice: not a wrong
# value, not a crash or another signal, not a time that ran out on a machine that had its processor, nothing when the
# server crashed or the meter cannot say, and nothing when more than AGAIN_MOST times ran out: that is a server that
# answers nobody, not the luck of one probe. A line for every time that ran out says what was measured.
AGAIN=
ask_again() {
	_late=$(contracts_verdict late)
	[ -n "$_late" ] || return 0
	_times=$(printf '%s\n' "$_late" | grep -c .)
	if [ "$_times" -gt "$AGAIN_MOST" ]; then
		echo "PROBE-DETAIL GUEST-CONTRACTS: $_times probes ran out of time, more than $AGAIN_MOST: none runs again"
		return 0
	fi
	for _x in $(printf '%s\n' "$_late" | awk '{ print $1 }'); do
		_from=$(printf '%s\n' "$_late" | awk -v x="$_x" '$1 == x { print $2 }')
		_to=$(printf '%s\n' "$_late" | awk -v x="$_x" '$1 == x { print $3 }')
		_said="PROBE-DETAIL GUEST-CONTRACTS: $_x: out of time after $(echo "$_from $_to" | awk '{ printf "%d", $2 - $1 }') s"
		_got=$(meter_share "$_from" "$_to")
		if [ -z "$_got" ]; then
			echo "$_said, the processor of those seconds is not measured"
			continue
		fi
		set -- $_got
		_said="$_said, the machine got $1% of its processor then ($2 samples of $3 ms of work against $4 ms)"
		if [ "$1" -ge "$STARVED_SHARE" ]; then
			echo "$_said"
			continue
		fi
		echo "$_said: not measured, running it again alone"
		AGAIN="$AGAIN $_x"
	done
	_main=$LOG; _departure=$DEPARTURE; _departed=$DEPARTED; _departed_at=$DEPARTED_AT
	for _x in $AGAIN; do
		_line=$(printf '%s\n' "$RUN_PLAN" | awk -v x="$_x" '$1 == x')
		LOG="${BD}/${NAME}-again.log"
		: >"$LOG"
		run_plan "$_line" "$(printf '%s\n' "$_line" | awk '{ print $2 + 60 }')"
		{ printf '\nCONTRACT-AGAIN %s\n' "$_x"; cat "$LOG"; } >>"$_main"
		[ "$_x" != "$_departure" ] || { _departed=$DEPARTED; _departed_at=$DEPARTED_AT; }
	done
	LOG=$_main; DEPARTURE=$_departure; DEPARTED=$_departed; DEPARTED_AT=$_departed_at
}
# END_ASK_AGAIN

# START_RUN_LIST
if [ -n "$LIST" ]; then
	take_locks
	meter_start
	LOG="${BD}/${NAME}.log"
	: >"$LOG"
	DEPARTURE=; DEPARTED=; DEPARTED_AT=
	# the probes that were built; the limit of the whole run is what their own limits add up to, plus the guest start
	RUN_PLAN=$(printf '%s\n' "$PLAN" | awk -v broken="$BROKEN " '!index(" " broken, " " $1 ":")')
	WAIT="${2:-$(printf '%s\n' "$PLAN" | awk '{ sum += $2 } END { print sum + 60 }')}"
	if [ -n "$RUN_PLAN" ]; then
		run_plan "$RUN_PLAN" "$WAIT"
		ask_again
		echo "log=$LOG" >&2
	fi
	contracts_verdict
	exit $?
fi
# END_RUN_LIST

# START_RUN_PROBE
take_locks
LOG="${BD}/${NAME}.log"
DECLARED_ENV=$(sed -n 's/^ \* *PROBE-ENV: *//p' "${SRC}/tests/src/${NAME}.c")
EVIDENCE=$(sed -n 's/^ \* *PROBE-EVIDENCE: *//p' "${SRC}/tests/src/${NAME}.c" | head -1)
_wait_for="^${VERDICT}-OK\|^${VERDICT}-RAN \|^${VERDICT}-FAIL\|^${VERDICT} pass\|^${VERDICT} fail\|^${VERDICT} FAIL"
[ -z "${PROBE_SERVER_KILL:-}" ] || _wait_for="${_wait_for}\|^${VERDICT} kill-server"
_pl_rc=0
probe_launch "$LOG" "$WAIT" "$_wait_for" \
	$SUDO timeout -k 5 "$(probe_outer_limit "$WAIT")" env "DARLING_SRC_DIR=${SRC}" "DARLING_OVERLAY=${OD}" "DARLING_BUILD_DIR=${BD}" \
	"DARLING_TEST_BINARY=${NAME}-macho" ${DARLING_SMOKE_REFRESH:+"DARLING_SMOKE_REFRESH=$DARLING_SMOKE_REFRESH"} ${DECLARED_ENV} ${PROBE_ENV} \
	${PROBE_SERVER_KILL:+PROBE_SERVER_KILL=$PROBE_SERVER_KILL} \
	"${BD}/launch-dynamic" 8>&- 9>&- || _pl_rc=$?
if [ "$_pl_rc" != 0 ] && ! grep -qa 'GUEST-EXEC' "$LOG"; then
	probe_owned_kill
	echo "log=$LOG" >&2
	_pl_step=$(grep -a 'STAGE-STEP' "$LOG" 2>/dev/null | tail -1)
	if [ "$_pl_rc" = 3 ]; then
		not_run "the guest root did not stage in ${PROBE_STAGING_LIMIT:-300}s${_pl_step:+; last: $_pl_step}"
	fi
	not_run "the guest did not start: the launcher ended with status ${_pl_rc}${_pl_step:+; last: $_pl_step}"
fi
if [ -n "${PROBE_SERVER_KILL:-}" ]; then
	# the departure is what such a run is for: a probe that never asked for the kill showed nothing about it
	if ! grep -qa "^${VERDICT} kill-server" "$LOG"; then
		probe_owned_kill
		echo "log=$LOG" >&2
		# a server that crashed before the request is the finding, not a run that did not happen
		_crash=$(probe_server_crash "$LOG") && { echo "${VERDICT}-FAIL ${NAME} the server crashed: ${_crash}"; exit 1; }
		echo "${VERDICT}-FAIL ${NAME} not run: the probe never asked for the kill"
		exit 2
	fi
	server_departure; _status=$?
	probe_owned_kill
	echo "log=$LOG" >&2
	exit $_status
fi
probe_owned_kill
echo "log=$LOG" >&2
# the fixed-string filter goes first: an alternation over a log of this size takes minutes
_line=$(grep -aF "${VERDICT}" "$LOG" | grep -a "^${VERDICT}-OK\|^${VERDICT}-RAN \|^${VERDICT}-FAIL\|^${VERDICT} pass\|^${VERDICT} fail\|^${VERDICT} FAIL" | head -1)
_crash=$(probe_server_crash "$LOG") && { echo "${VERDICT}-FAIL ${NAME} the server crashed: ${_crash} (verdict: ${_line:-none})"; exit 1; }
# START_EVIDENCE_VERDICT
# why: a run that never met the case under test says nothing about it, so it must not read as green
case "$_line" in
"${VERDICT}-RAN "*)
	_hits=0
	[ -z "$EVIDENCE" ] || _hits=$(grep -a -F -c -- "$EVIDENCE" "$LOG")
	if [ "${_hits:-0}" -eq 0 ]; then
		echo "${VERDICT}-UNTESTED ${_line#"${VERDICT}-RAN "}: the run log has no \"${EVIDENCE}\""
		exit 3
	fi
	_line="${VERDICT}-OK ${_line#"${VERDICT}-RAN "} hits=${_hits}" ;;
esac
# END_EVIDENCE_VERDICT
echo "${_line:-${VERDICT}-FAIL ${NAME} no verdict: the probe died or hung}"
case "$_line" in "${VERDICT}-OK"*|"${VERDICT} pass"*) exit 0;; esac
exit 1
# END_RUN_PROBE
