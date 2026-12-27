#!/bin/sh
# guest-contracts-test.sh - the list mode of guest-probe.sh, its runner, the gate line, the run lock and the link lines
# of a probe, and the launcher's copy of the extra programs, without a guest: the probes are shell scripts and one C file, the "compiler" copies or builds them
# for the host, the "launcher" copies what it is asked for into a directory and runs the runner built for the host. The
# processor meter of a list is a script that writes the lines a case needs (FAKE_METER), but for one case with the real one.
# Prints one line: GUEST-CONTRACTS-TEST pass|fail [checks]; exit 0 on pass.
HERE=$(cd "$(dirname "$0")" && pwd)
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
T=$(mktemp -d "${TMPDIR:-/tmp}/guest-contracts-test.XXXXXX") || { echo "GUEST-CONTRACTS-TEST fail mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT
ulimit -c 0
unset DARLING_LOCK_HELD DARLING_NODE_LOCK PROBE_ENV DARLING_SMOKE_REFRESH GUEST_CONTRACTS_FULL STAGE_GATE_FULL \
	STAGE_GATE_CONTRACTS_RUN STAGE_GATE_RUN_ALL FAKE_SERVER FAKE_METER PROBE_METER PROBE_HOST_CC
tfail=""
ck() { # name rc-of-the-condition(0 = ok)
	[ "$2" = 0 ] || tfail="$tfail $1"
}
has() { grep -qF -- "$2" "$1"; } # file text
# Join backslash-continued lines into whole commands, then print guest launches (timeout +
# launch-dynamic) whose outer timeout does not call the shared probe_outer_limit formula.
outer_bad_lines() { # file
	awk '{ l=$0; while (l ~ /\\$/) { sub(/\\$/,"",l); if ((getline n) <= 0) break; l=l " " n } print l }' "$1" |
		awk '
			/^[[:space:]]*#/ { next }
			/(^|[^A-Za-z0-9_.-])timeout[[:space:]]/ && /launch-dynamic/ && $0 !~ /probe_outer_limit/ { print }
		'
}
# The one registry of debug helpers that the outer-limit rule does not cover, and why. The
# caller walk and the registry check below both read it; a missing or already-migrated name is red.
outer_exception_list='
log-writer.sh|debug log writer, gives no probe verdict
tty-fast.sh|debug tty helper, gives no probe verdict
tty-watch.sh|debug tty watcher, gives no probe verdict
target-exit.sh|debug target helper, gives no probe verdict
wchan-watch.sh|debug wait-channel watcher, gives no probe verdict
dyld-bindings-probe.sh|debug dyld binding helper, gives no probe verdict
'
outer_exception_reason() { # file
	while IFS='|' read -r _en _er; do
		[ "$_en" = "$1" ] && { printf '%s\n' "$_er"; return 0; }
	done <<EOF
$outer_exception_list
EOF
	return 1
}

SRC="$T/src"; mkdir -p "$SRC/build-freebsd" "$SRC/tests/src" "$T/bd" "$T/sdk/usr/include" "$T/overlay"
cp "$HERE/guest-probe.sh" "$HERE/host-meter.c" "$SRC/build-freebsd/"
"${CC:-cc}" -Wall -o "$T/runner" "$HERE/../tests/src/guest-contracts-runner.c" 2>"$T/cc.log" ||
	{ cat "$T/cc.log" >&2; echo "GUEST-CONTRACTS-TEST fail runner-does-not-build"; exit 1; }
: >"$SRC/tests/src/guest-contracts-runner.c"
echo 'exit ${FAKE_IMAGES_RC:-0}' >"$SRC/build-freebsd/guest-images.sh"
cat >"$SRC/build-freebsd/probe-launch.sh" <<'EOT'
probe_launch() {
	_pl_log=$1; _pl_wait=$2; _pl_pat=$3; shift 3
	printf '%s\n' "$_pl_wait" >"$FAKE_DIR/wait.seen"; printf '%s\n' "$_pl_pat" >"$FAKE_DIR/pattern.seen"
	# the staging/timing cases run the real launcher: its GUEST-EXEC wait and staging limit are not copied here
	if [ -n "${PROBE_STAGING_LIMIT:-}" ]; then
		_real_probe_launch "$_pl_log" "$_pl_wait" "$_pl_pat" "$@"
		_pl_rc=$?
		_pl_staging_pid=$_pl_pid
		_pl_pid=
		return $_pl_rc
	fi
	_pat=$_pl_pat
	[ -n "$FAKE_SERVER" ] || { "$@" >"$_pl_log" 2>&1; return 0; }
	# as the real one: the run stays behind when the pattern is there
	"$@" >"$_pl_log" 2>&1 &
	_pl_pid=$!
	_until=$(($(date +%s) + 20))
	while ! grep -q "$_pat" "$_pl_log"; do
		case "$(ps -o state= -p "$_pl_pid" 2>/dev/null)" in ""|Z*) return 1 ;; esac
		[ "$(date +%s)" -lt "$_until" ] || return 2
		sleep 1
	done
}
probe_owned_kill() {
	[ -n "${_pl_staging_pid:-}" ] || return 0
	_pl_target=$_pl_staging_pid
	_pl_staging_pid=
	for _p in "$_pl_target" $(_pl_descendants "$_pl_target"); do
		kill -KILL "$_p" 2>/dev/null
	done
	wait "$_pl_target" 2>/dev/null
}
probe_sweep_run_dirs() { :; }
EOT
# the walk over the processes of the run is the real one
sed -n '/^_pl_descendants() {/,/^}/p' "$HERE/probe-launch.sh" >>"$SRC/build-freebsd/probe-launch.sh"
# the real launch timing for the staging cases: the fake routes those to it, its wait loop is not copied
sed -n '/^probe_launch() {/,/^}/p' "$HERE/probe-launch.sh" | sed 's/^probe_launch() {/_real_probe_launch() {/' >>"$SRC/build-freebsd/probe-launch.sh"
sed -n '/^_pl_seen() {/,/^}/p' "$HERE/probe-launch.sh" >>"$SRC/build-freebsd/probe-launch.sh"
sed -n '/^_pl_contract_stall() {/,/^}/p' "$HERE/probe-launch.sh" >>"$SRC/build-freebsd/probe-launch.sh"
sed -n '/^probe_outer_limit() {/,/^}/p' "$HERE/probe-launch.sh" >>"$SRC/build-freebsd/probe-launch.sh"
# the functions that look for a crash of the server are the real ones
sed -n '/^# START_SERVER_CRASH/,/^# END_SERVER_CRASH/p' "$HERE/probe-launch.sh" >>"$SRC/build-freebsd/probe-launch.sh"
sed -n '/^# START_SERVER_END/,/^# END_SERVER_END/p' "$HERE/probe-launch.sh" >>"$SRC/build-freebsd/probe-launch.sh"
cat >"$T/cc" <<'EOT'
#!/bin/sh
echo "$*" >>"$FAKE_DIR/cc.seen"
out=; in=
while [ $# -gt 0 ]; do
	case "$1" in -o) out=$2; shift ;; *.c|*.o) in=$1 ;; *libSystem*) ;; esac
	shift
done
[ -f "$in" ] || exit 1
grep -q FAKE-BROKEN "$in" && exit 1
if grep -qF '/* NATIVE */' "$in" 2>/dev/null && [ "${in%.c}" != "$in" ]; then
	exec "${CC:-cc}" -x c "$in" -o "$out"
fi
cp "$in" "$out"
EOT
cat >"$T/bd/launch-dynamic" <<'EOT'
#!/bin/sh
: >"$FAKE_DIR/launched"
printf '%s\n' "$DARLING_TEST_BINARY" >"$FAKE_DIR/binary.seen"
printf '%s\n' "$DARLING_TEST_EXTRA_BINARIES" >"$FAKE_DIR/extra.seen"
printf '%s\n' "$GUEST_CONTRACTS_PLAN" >"$FAKE_DIR/plan.seen"
[ -z "$FAKE_NO_GUEST" ] || { echo "the guest did not start"; exit 1; }
# one probe alone is the test binary itself
[ "$DARLING_TEST_BINARY" = guest-contracts-runner-macho ] || exec "$DARLING_SRC_DIR/tests/$DARLING_TEST_BINARY"
rm -rf "$FAKE_DIR/guest"; mkdir -p "$FAKE_DIR/guest"
for _b in $(printf '%s' "$DARLING_TEST_EXTRA_BINARIES" | tr ':' ' '); do
	cp "$DARLING_SRC_DIR/tests/$_b" "$FAKE_DIR/guest/$_b"
done
if [ -n "$FAKE_SERVER" ]; then
	rm -f "$FAKE_DIR/lifetime"; mkfifo "$FAKE_DIR/lifetime" || exit 1
	"$FAKE_DIR/darlingserver" "$FAKE_DIR/lifetime" </dev/null >/dev/null 2>&1 &
	echo $! >"$FAKE_DIR/server.pid"
fi
GUEST_CONTRACTS_DIR="$FAKE_DIR/guest" exec "$FAKE_DIR/runner"
EOT
# the lines of host-meter.c, around now: 1.00 ms is the machine at its fastest, 5.00 ms a fifth of its processor
cat >"$T/meter" <<'EOT'
#!/bin/sh
awk -v now="$(date +%s)" -v how="${FAKE_METER:-healthy}" 'BEGIN {
	if (how == "none") exit
	for (i = 0; i < 1000; i++) printf "%.3f 1.000 0.000\n", now - 100000 + i / 10
	for (i = -1000; i < 6000; i++) {
		work = how == "starved" || (how == "starved-before" && i < -250) ? "5.000" : how == "half" ? "2.000" : "1.000"
		printf "%.3f %s 0.000\n", now + i / 50, work
	}
}'
EOT
chmod 755 "$T/cc" "$T/bd/launch-dynamic" "$T/meter"
# a process that the wrapper takes for the server of the run by its name; as the server does with its guests, it holds
# the write end of the pipe it is given until it dies
printf '#include <fcntl.h>\n#include <unistd.h>\nint main(int c, char** v) { alarm(60); if (c > 1) (void)open(v[1], O_WRONLY); pause(); return 0; }\n' >"$T/darlingserver.c"
"${CC:-cc}" -o "$T/darlingserver" "$T/darlingserver.c" 2>"$T/cc.log" ||
	{ cat "$T/cc.log" >&2; echo "GUEST-CONTRACTS-TEST fail server-does-not-build"; exit 1; }

probe() { # name, the body from stdin
	{ echo '#!/bin/sh'; cat; } >"$SRC/tests/src/$1.c"
}
# C: getenv() takes the first of two variables of one name, a shell takes the last
cat >"$SRC/tests/src/ok-probe.c" <<'EOT'
/* NATIVE */
#include <stdio.h>
#include <stdlib.h>
int main(void) { printf("PROBE-OK ok: env=%s\n", getenv("WHAT")); return 0; }
EOT
probe two-probe <<'EOT'
echo "PROBE-OK two: all cases"
EOT
probe fail-probe <<'EOT'
echo "PROBE-FAIL fail: 1 of 2 cases"
exit 3
EOT
probe crash-probe <<'EOT'
echo "about to crash"
kill -SEGV $$
EOT
probe silent-probe <<'EOT'
echo "nothing to say"
EOT
probe liar-probe <<'EOT'
echo "PROBE-OK liar: all cases"
exit 3
EOT
probe hang-probe <<'EOT'
exec sleep 3600
EOT
probe group-probe <<'EOT'
echo "PROBE-OK group: signalled its group"
kill -TERM 0
sleep 5
EOT
probe spawner-probe <<'EOT'
( sleep 1; echo "PROBE-OK late: written after the end" ) &
echo "PROBE-OK spawner: done"
EOT
probe quiet-probe <<'EOT'
sleep 2
EOT
probe crashed-server-probe <<'EOT'
echo "PROBE-OK crashed-server: all cases"
echo "[launch] DSERVER-CRASH pid=1 signal=11 core"
EOT
probe glued-server-probe <<'EOT'
echo "PROBE-OK glued-server: all cases"
printf 'half a line'
echo "[launch] DSERVER-CRASH pid=1 signal=6"
EOT
probe broken-probe <<'EOT'
FAKE-BROKEN
EOT
probe env-probe <<'EOT'
 * PROBE-ENV: X=1
EOT
# with PROBE_SERVER_KILL: asks for the kill, then FAKE_SAY processes say that the server is gone and end, as the guest's
# watch on its server makes each of them do (one of them stands for the runner, which has no such watch here); with
# FAKE_SAY=never nothing notices. The probe itself is the first to end, as it may be in the guest: the others are left
# alone. Nothing here is a matter of time: the end of the server is the end of file on its pipe, the others wait for the
# probe to be gone
probe departing-probe <<'EOT'
[ -n "${PROBE_SERVER_KILL:-}" ] || { echo "PROBE-OK departing: all cases"; exit 0; }
# the first run of a never-once line is a never one, the second ends as it should
if [ "${FAKE_SAY:-}" = never-once ]; then
	[ -e "$FAKE_DIR/once.departing" ] && FAKE_SAY=3 || { : >"$FAKE_DIR/once.departing"; FAKE_SAY=never; }
fi
[ "${FAKE_SAY:-3}" != never ] || { echo "PROBE kill-server"; exec sleep 3600; }
# open before the kill is asked for: an end of file is not missed
exec 5<"$FAKE_DIR/lifetime"
watch() { # number: 0 is the probe itself
	read -r _ <&5
	[ "$1" = 0 ] || while kill -0 $$ 2>/dev/null; do sleep 0.1; done
	echo "darling: darlingserver is gone, terminating process $1"
}
n=1
while [ "$n" -lt "${FAKE_SAY:-3}" ]; do watch "$n" & n=$((n + 1)); done
echo "PROBE kill-server"
watch 0
EOT
# ends without asking for the kill, and looks two seconds later whether the runner is still there and left this alone
probe early-probe <<'EOT'
( sleep 2; kill -0 "$PPID" && : >"$FAKE_DIR/extra.stayed" ) >/dev/null 2>&1 &
echo "PROBE-OK early: all cases"
EOT
run_list() { # list text [VAR=value ...]; sets rc, the output is in $T/out
	printf '%s\n' "$1" >"$T/list"; shift
	rm -f "$T/launched" "$T"/once.* "$T"/runs.*
	env "DARLING_SRC_DIR=$SRC" "DARLING_BUILD_DIR=$T/bd" "DARLING_OVERLAY=$T/overlay" "BSD_SDK_FLAT=$T/sdk" \
		"FAKE_DIR=$T" "PROBE_SUDO=" "PROBE_CC=$T/cc" "PROBE_LD=$T/cc" "PROBE_METER=$T/meter" WHAT=outer DARLING_LOCK_HELD=1 "$@" \
		sh "$SRC/build-freebsd/guest-probe.sh" "--list=$T/list" >"$T/out" 2>"$T/err"
	rc=$?
}
verdict() { grep '^GUEST-CONTRACTS-VERDICT' "$T/out"; }

# START_SECOND_RUN_CASES
# The cases of the second run of a probe wait out as many time limits as all the cases after them, so they run beside
# those, in a process and a directory of their own.
if [ "${1:-}" = second-run ]; then
# a probe whose time ran out while the meter says the machine did not get its processor runs once more, alone
slow() { # name, the line of the first run, the status of the first run: the second one passes
	probe "$1" <<EOT
echo run >>"\$FAKE_DIR/runs.$1"
[ -e "\$FAKE_DIR/once.$1" ] && { echo "PROBE-OK $1: env=\$WHAT"; exit 0; }
: >"\$FAKE_DIR/once.$1"
$2
exit $3
EOT
}
runs() { wc -l <"$T/runs.$1" 2>/dev/null | tr -d ' '; }
never() { # name, the body: every run of it is counted
	{ echo "echo run >>\"\$FAKE_DIR/runs.$1\""; cat; } | probe "$1"
}
slow slow-probe 'exec sleep 3600' 0
slow limit-probe 'sleep 1; echo "PROBE-FAIL timeout limit: hung in case one"' 1
slow hung-probe 'sleep 1; echo "PROBE-HANG: no progress"' 3
slow alarm-probe 'sleep 1; kill -ALRM $$' 0
# words that only look like the line of a failed case
slow words-probe 'echo "ok wait: EBADF (9), BADLY failed to init, FAILSAFE, a check failed, bad=0"; exec sleep 3600' 0
never stuck-probe <<'EOT'
exec sleep 3600
EOT
never wrong-probe <<'EOT'
echo "PROBE-FAIL wrong: got=3 want=4"
exit 1
EOT
never wrong-late-probe <<'EOT'
echo "PROBE-FAIL wrong-late: got=3 want=4"
echo "PROBE-FAIL timeout wrong-late: hung in case two"
exit 1
EOT
never wrong-stuck-probe <<'EOT'
echo "PROBE-FAIL wrong-stuck: got=3 want=4"
exec sleep 3600
EOT
never segv-probe <<'EOT'
kill -SEGV $$
EOT
# the line of a failed case, before a time runs out: each way the probes write one
never case-fail-probe <<'EOT'
echo "PROBE case vanish FAIL n=0 errno=0"
exec sleep 3600
EOT
never case-bad-probe <<'EOT'
echo "TSW-BAD case=sleep result=4"
echo "PROBE-FAIL timeout case-bad: hung in case sleep"
exit 1
EOT
never case-tag-probe <<'EOT'
echo "PIPROBE-F taskinfo line=12 errno=3"
kill -ALRM $$
EOT
never case-check-probe <<'EOT'
echo "check failed: the lock is held (case lock, line 7)"
exec sleep 3600
EOT
never case-lower-probe <<'EOT'
echo "SPA vanish bad value=3"
exec sleep 3600
EOT
never status-probe <<'EOT'
echo "PROBE-OK status: all cases"
exit 3
EOT

run_list 'slow-probe 1 WHAT=again
limit-probe 10
hung-probe 10
alarm-probe 10
words-probe 1
two-probe 10' FAKE_METER=starved
[ "$rc" = 0 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT pass ok=6 retried=5" ]; ck starved-runs-again $?
[ "$(runs slow-probe) $(runs limit-probe) $(runs hung-probe) $(runs alarm-probe) $(runs words-probe)" = "2 2 2 2 2" ]; ck each-once $?
has "$T/out" "PROBE-OK slow-probe: env=again" && [ "$(cat "$T/extra.seen")" = words-probe-macho ]; ck again-alone-same-way $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: slow-probe: out of time after " &&
	has "$T/out" "the machine got 20% of its processor then (" && has "$T/out" "not measured, running it again alone"
ck starved-detail $?

run_list 'stuck-probe 1
wrong-probe 10
wrong-late-probe 10
wrong-stuck-probe 1
segv-probe 10
status-probe 10
case-fail-probe 1
case-bad-probe 10
case-tag-probe 10
case-check-probe 1
case-lower-probe 1
two-probe 10' FAKE_METER=starved
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=11 stuck-probe:no-verdict(timeout=1) wrong-probe:fail wrong-late-probe:fail wrong-stuck-probe:fail segv-probe:no-verdict(signal=11) status-probe:exit=3 case-fail-probe:no-verdict(timeout=1) case-bad-probe:fail case-tag-probe:no-verdict(signal=14) case-check-probe:no-verdict(timeout=1) case-lower-probe:no-verdict(timeout=1) retried=1" ]
ck only-a-time-is-run-again $?
[ "$(runs stuck-probe)" = 2 ]; ck again-only-once $?
[ "$(runs wrong-probe) $(runs wrong-late-probe) $(runs wrong-stuck-probe) $(runs segv-probe) $(runs status-probe)" = "1 1 1 1 1" ]
ck wrong-answer-ran-once $?
[ "$(runs case-fail-probe) $(runs case-bad-probe) $(runs case-tag-probe) $(runs case-check-probe) $(runs case-lower-probe)" = "1 1 1 1 1" ]
ck failed-case-ran-once $?

# more times that ran out than one starved machine explains: a server that answers nobody
many=
for i in 1 2 3 4 5 6 7 8 9; do
	slow "many$i-probe" 'echo "PROBE-HANG: no progress"' 3
	many="${many}many$i-probe 10
"
done
run_list "${many}two-probe 10" FAKE_METER=starved
[ "$rc" = 1 ] && [ "$(runs many1-probe) $(runs many9-probe)" = "1 1" ] &&
	has "$T/out" "9 probes ran out of time, more than 8: none runs again"; ck too-many-run-once $?

for meter in starved-before half none; do
	run_list 'slow-probe 1
two-probe 10' FAKE_METER=$meter
	[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=1 slow-probe:no-verdict(timeout=1)" ] &&
		[ "$(runs slow-probe)" = 1 ]; ck "not-starved[$meter]" $?
	case "$meter" in
	starved-before) has "$T/out" "the machine got 100% of its processor then (" ;;
	half) has "$T/out" "the machine got 50% of its processor then (" ;;
	none) has "$T/out" "the processor of those seconds is not measured" ;;
	esac
	ck "not-starved-detail[$meter]" $?
done

run_list 'stuck-probe 1
crashed-server-probe 10' FAKE_METER=starved
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=1 stuck-probe:no-verdict(timeout=1) server:crash" ] &&
	[ "$(runs stuck-probe)" = 1 ]; ck no-second-run-after-a-crash $?

# a crash of the server in the second run fails the list
probe crash-again-probe <<'EOT'
[ -e "$FAKE_DIR/once.crash-again-probe" ] && { echo "PROBE-OK crash-again: all cases"; echo "[launch] DSERVER-CRASH pid=1 signal=11"; exit 0; }
: >"$FAKE_DIR/once.crash-again-probe"
exec sleep 3600
EOT
run_list 'crash-again-probe 1' FAKE_METER=starved
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=0 server:crash retried=1" ]; ck crash-in-second-run $?

# the departure: processes still there at the end of their limit is a time that ran out, silence about the server is not
run_list 'two-probe 10
departing-probe 30 PROBE_SERVER_KILL=10 FAKE_SAY=never-once' FAKE_SERVER=1 FAKE_METER=starved
[ "$rc" = 0 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT pass ok=2 retried=1" ]; ck departure-runs-again $?
has "$T/out" "PROBE-OK departing-probe.server-kill server killed: "; ck departure-second-run-is-the-result $?
run_list 'two-probe 10
departing-probe 30 PROBE_SERVER_KILL=10 FAKE_SAY=2' FAKE_SERVER=1 FAKE_METER=starved
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=1 departing-probe.server-kill:departure" ]
ck departure-silent-runs-once $?

# the meter of the tree: it builds, writes its lines while the list runs, and is gone with the script
probe sleepy-probe <<'EOT'
sleep 3
echo "PROBE-OK sleepy: all cases"
EOT
run_list 'sleepy-probe 30' PROBE_METER=
[ "$rc" = 0 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT pass ok=1" ]; ck real-meter-run $?
awk -v now="$(date +%s)" 'NF == 3 && $1 > now - 60 && $1 <= now + 1 && $2 > 0 && $3 >= 0 { n++ } END { exit !(n >= 10 && NR - n <= 1) }' \
	"$T/bd/guest-contracts.meter"; ck real-meter-lines $?
! pgrep -f "$T/bd/guest-contracts-test[.][^/]*/host-meter" >/dev/null; ck real-meter-stopped $?

# the share, from lines made by hand: 1.00 ms is the fastest of the run, the window of seconds 100..110 takes 4.00 ms
{ i=0; while [ $i -lt 200 ]; do echo "$((i / 10)).$((i % 10)) 1.000 0.010"; i=$((i + 1)); done
	i=1000; while [ $i -lt 1100 ]; do echo "$((i / 10)).$((i % 10)) 4.000 9.000"; i=$((i + 1)); done
	echo "host-meter: a line of no sample"; } >"$T/meter.lines"
share() { # from to [lines]
	(METER_LOG=${3:-$T/meter.lines}; eval "$(sed -n '/^# START_PROCESSOR_SHARE/,/^# END_PROCESSOR_SHARE/p' "$HERE/guest-probe.sh")"
		meter_share "$1" "$2")
}
[ "$(share 100 110)" = "25 100 4.00 1.00" ]; ck share-of-a-window "$?"
[ "$(share 0 20)" = "100 200 1.00 1.00" ]; ck share-of-a-free-window $?
[ -z "$(share 100 101)" ]; ck share-needs-lines-of-the-window $?
head -99 "$T/meter.lines" >"$T/meter.short"
[ -z "$(share 0 20 "$T/meter.short")" ]; ck share-needs-lines-of-the-run $?

# every probe of the list that ends a hung case of its own says that its time ran out (the watchdog of xlate-probe lets
# a read return and the probe goes on)
own=$(cd "$HERE/../tests/src" && grep -lE '^static (void[* ]*)(watch|watchdog|stall_guard|hang_guard|on_hang|too_long|on_alarm|onalrm)\(void|^static void (on_hang|too_long|on_alarm|onalrm)\(int|signal\(SIGALRM, *on_signal\)' \
	$(awk '!/^[[:space:]]*(#|$)/ && $1 != "xlate-probe" { print $1 ".c" }' "$HERE/guest-contracts.txt" | sort -u))
unsaid=$(cd "$HERE/../tests/src" && grep -LE 'PROBE-FAIL timeout |PROBE-HANG|SIGALRM \? "timeout "' $own)
[ -z "$unsaid" ]; ck "own-limit-unsaid:$(echo $unsaid)" $?
[ "$(echo "$own" | grep -c .)" -ge 25 ]; ck own-limit-list $?
# every probe of the list writes a failed case with a word that the verdict knows
unknown=$(cd "$HERE/../tests/src" && grep -hoE '\? "(ok|OK|pass|PASS)" : "[^"]*"' \
	$(awk '!/^[[:space:]]*(#|$)/ { sub(/[.]server-kill$/, "", $1); print $1 ".c" }' "$HERE/guest-contracts.txt" | sort -u) |
	sed 's/.* : "//; s/"$//' | grep -vE '^(FAIL|FAILED|BAD|bad|fail|nil|NULL)( |$)' | sort -u)
[ -z "$unknown" ]; ck "case-word-unknown:$(echo $unknown)" $?

[ -z "$tfail" ] || { echo "$tfail"; exit 1; }
echo SECOND-RUN-CASES-OK
exit 0
fi
sh "$0" second-run >"$T/second.out" 2>"$T/second.err" &
second=$!
# END_SECOND_RUN_CASES

run_list '# comment
ok-probe 10 WHAT=list

two-probe 20'
[ "$rc" = 0 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT pass ok=2" ]; ck all-pass $?
has "$T/out" "PROBE-OK ok: env=list"; ck env-of-the-line $?
[ "$(cat "$T/binary.seen")" = guest-contracts-runner-macho ]; ck runner-is-launched $?
[ "$(cat "$T/extra.seen")" = ok-probe-macho:two-probe-macho ]; ck extras $?
[ "$(cat "$T/wait.seen")" = 90 ]; ck wait-is-sum-of-limits $?
pat=$(cat "$T/pattern.seen")
echo "CONTRACT-DONE 2" | grep -q "$pat"; ck pattern-sees-the-end $?
! echo "mldr: FATAL signal 11" | grep -q "$pat"; ck pattern-ignores-a-crash $?

run_list 'fail-probe 10
crash-probe 10
silent-probe 10
liar-probe 10
hang-probe 1
group-probe 10
ok-probe 10'
[ "$rc" = 1 ]; ck mixed-rc $?
[ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=6 fail-probe:fail crash-probe:no-verdict(signal=11) silent-probe:no-verdict(exit=0) liar-probe:exit=3 hang-probe:no-verdict(timeout=1) group-probe:signal=15" ]
ck mixed-verdict $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: fail-probe: PROBE-FAIL fail: 1 of 2 cases"; ck detail-of-a-failure $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: crash-probe: about to crash"; ck detail-of-no-verdict $?

run_list 'ok-probe 10
crashed-server-probe 10'
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=2 fail=0 server:crash" ]; ck server-crash $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: server: [launch] DSERVER-CRASH pid=1 signal=11 core"; ck server-crash-detail $?

run_list 'glued-server-probe 10'
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=0 server:crash" ]; ck server-crash-glued $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: server: [launch] DSERVER-CRASH pid=1 signal=6"; ck server-crash-glued-detail $?

run_list 'spawner-probe 10
quiet-probe 10'
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=1 quiet-probe:no-verdict(exit=0)" ]; ck leftover-is-killed $?

echo stale >"$SRC/tests/broken-probe-macho"
run_list 'broken-probe 10
nosuch-probe 10
env-probe 10
ok-probe 10'
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=3 broken-probe:build nosuch-probe:build env-probe:needs-own-launch" ]; ck not-built $?
[ ! -f "$SRC/tests/broken-probe-macho" ]; ck old-build-removed $?
[ "$(cat "$T/extra.seen")" = ok-probe-macho ]; ck plan-has-only-built $?

run_list 'ok-probe 10
two-probe 10' FAKE_NO_GUEST=1
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=0 fail=2 ok-probe:not-started two-probe:not-started" ]; ck no-guest $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: end of the log: the guest did not start"; ck no-guest-detail $?

# a "full" line runs only when asked for, and is counted when it does not
run_list 'ok-probe 10 full WHAT=marked
two-probe 20'
[ "$rc" = 0 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT pass ok=1 full-only=1" ]; ck full-line-left-out $?
[ "$(cat "$T/extra.seen")" = two-probe-macho ] && [ "$(cat "$T/wait.seen")" = 80 ]; ck full-line-not-run $?
run_list 'ok-probe 10 full WHAT=marked
two-probe 20' GUEST_CONTRACTS_FULL=1
[ "$rc" = 0 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT pass ok=2" ]; ck full-line-runs $?
has "$T/out" "PROBE-OK ok: env=marked"; ck env-after-full $?

# the server departs: the line runs last under a name of its own, and its verdict is what the host saw
run_list 'departing-probe 10 PROBE_SERVER_KILL=10
ok-probe 10
departing-probe 10' FAKE_SERVER=1
[ "$rc" = 0 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT pass ok=3" ]; ck departure-green $?
has "$T/out" "PROBE-OK departing-probe.server-kill server killed: "; ck departure-says-what-was-seen $?
[ "$(cat "$T/extra.seen")" = ok-probe-macho:departing-probe-macho:departing-probe.server-kill-macho ]; ck departure-runs-last $?
pat=$(cat "$T/pattern.seen")
echo "PROBE kill-server" | grep -q "$pat" && echo "CONTRACT-DONE 3" | grep -q "$pat"; ck departure-pattern $?
! kill -0 "$(cat "$T/server.pid")" 2>/dev/null; ck departure-server-killed $?
run_list 'departing-probe 10 PROBE_SERVER_KILL=2 FAKE_SAY=never' FAKE_SERVER=1
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=0 fail=1 departing-probe.server-kill:departure" ]; ck departure-unnoticed $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: departing-probe.server-kill: PROBE-FAIL departing-probe.server-kill still running 2s"
ck departure-unnoticed-detail $?
! kill -0 "$(cat "$T/server.pid")" 2>/dev/null; ck departure-unnoticed-server-killed $?
run_list 'ok-probe 10
departing-probe 10 PROBE_SERVER_KILL=10 FAKE_SAY=2' FAKE_SERVER=1
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=1 departing-probe.server-kill:departure" ]; ck departure-silent $?
has "$T/out" "processes ended without saying that the server is gone (2 lines)"
ck "departure-silent-detail[$(sed -n 's/^PROBE-DETAIL GUEST-CONTRACTS: departing-probe[^:]*: PROBE-FAIL departing-probe[^ ]* //p' "$T/out")]" $?
# a probe that never asks for the kill showed nothing about it
run_list 'early-probe 10 PROBE_SERVER_KILL=5' FAKE_SERVER=1
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=0 fail=1 early-probe.server-kill:no-kill-request" ]; ck departure-not-asked $?
[ -f "$T/extra.stayed" ]; ck departure-runner-stays $?
kill "$(cat "$T/server.pid")" 2>/dev/null
# without such a line the request is not an end of the wait
run_list 'ok-probe 10'
! echo "PROBE kill-server" | grep -q "$(cat "$T/pattern.seen")"; ck no-departure-pattern $?

# guest root staging has its own limit, and the probe wait starts at GUEST-EXEC
probe stage-slow-probe <<'EOT'
echo "[launch] STAGE-STEP trees t=6s"
sleep 6
printf '[launch] GUEST-EXEC pid=1 t=6s\nPROBE-OK stage-slow: all cases\n'
EOT
probe stage-over-probe <<'EOT'
echo "[launch] STAGE-STEP trees t=1s"
exec sleep 3600
EOT
probe stage-silent-probe <<'EOT'
echo "[launch] GUEST-EXEC pid=1 t=0s"
exec sleep 3600
EOT
run_probe_guest() { # probe wait [PROBE_STAGING_LIMIT]; rc and outputs in $T/out $T/err
	env "DARLING_SRC_DIR=$SRC" "DARLING_BUILD_DIR=$T/bd" "DARLING_OVERLAY=$T/overlay" "BSD_SDK_FLAT=$T/sdk" \
		"FAKE_DIR=$T" "PROBE_SUDO=" "PROBE_CC=$T/cc" "PROBE_LD=$T/cc" DARLING_LOCK_HELD=1 "${3:-}" \
		sh "$SRC/build-freebsd/guest-probe.sh" "$1" "$2" >"$T/out" 2>"$T/err"
	rc=$?
}
# staging longer than the probe wait, probe green: the wait counts from GUEST-EXEC (old code fails this)
run_probe_guest stage-slow-probe 1 PROBE_STAGING_LIMIT=60
[ "$rc" = 0 ] && [ "$(cat "$T/out")" = "PROBE-OK stage-slow: all cases" ]; ck stage-green-despite-staging $?
# stdout is exactly the one PROBE-OK line: GUEST-EXEC is the launcher's word in the probe journal, not in out
has "$T/bd/stage-slow-probe.log" "GUEST-EXEC"; ck stage-gexec-seen $?
# staging longer than its own limit: not run, code 2, with the last STAGE-STEP on stderr and in the verdict
run_probe_guest stage-over-probe 10 PROBE_STAGING_LIMIT=2
[ "$rc" = 2 ] && [ "$(head -1 "$T/out")" = "PROBE-FAIL stage-over-probe not run: the guest root did not stage in 2s; last: [launch] STAGE-STEP trees t=1s" ]; ck stage-over-limit $?
has "$T/err" "probe-launch: the guest root did not stage in 2s; last: [launch] STAGE-STEP trees t=1s"; ck stage-over-stderr $?
# guest silent beyond the wait: FAIL, code 1
run_probe_guest stage-silent-probe 2 PROBE_STAGING_LIMIT=30
[ "$rc" = 1 ] && [ "$(head -1 "$T/out")" = "PROBE-FAIL stage-silent-probe no verdict: the probe died or hung" ]; ck stage-silent-fail $?

# a reply the server dropped for a socket whose peer is still alive ends the list at once with a named FAIL
probe marker-probe <<'EOT'
echo "[launch] GUEST-EXEC pid=1 t=0s"
echo "[dserver-rpc] FAIL reply-socket-unlinked errno=2 call=62 addr=/tmp/darling-mldr-1-1 (live session)"
exec sleep 3600
EOT
probe drop-probe <<'EOT'
echo "[dserver-rpc] send-drop errno=2 call=58 addr=/tmp/darling-mldr-1-1 (peer gone/stale; reply dropped)"
echo "PROBE-OK drop: all cases"
EOT
probe stall-probe <<'EOT'
echo "[launch] GUEST-EXEC pid=1 t=0s"
printf 'CONTRACT-BEGIN stall-probe %s\n' "$(($(date +%s) - 600))"
exec sleep 3600
EOT
# send-drop of a departed peer stays an ordinary diagnostic and does not fail the list
run_list 'drop-probe 10'
[ "$rc" = 0 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT pass ok=1" ]; ck send-drop-alone-passes $?
# the marker breaks the wait well before the plan's limit (30 s here) and names server:reply-socket-unlinked
marker_from=$(date +%s)
run_list 'marker-probe 30' PROBE_STAGING_LIMIT=60
marker_elapsed=$(($(date +%s) - marker_from))
[ "$rc" = 1 ] && [ "$marker_elapsed" -lt 10 ] && verdict | grep -q 'server:reply-socket-unlinked'; ck reply-dropped-fails-fast $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: server: [dserver-rpc] FAIL reply-socket-unlinked errno=2 call=62"; ck reply-dropped-detail $?
# silence past 240 s fails as stalled-after at once, without waiting out the plan's limit
stall_from=$(date +%s)
run_list 'stall-probe 2' PROBE_STAGING_LIMIT=60
stall_elapsed=$(($(date +%s) - stall_from))
[ "$rc" = 1 ] && [ "$stall_elapsed" -lt 10 ] && verdict | grep -q 'stalled-after:stall-probe:no-contract-end('; ck stalled-after-fails-fast $?
has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: stalled-after: stall-probe:no-contract-end("; ck stalled-after-detail $?
# GUEST-EXEC before any CONTRACT-BEGIN is progress too: the guard names the first probe of the plan after 240 s of silence
. "$SRC/build-freebsd/probe-launch.sh"
mkdir -p "$T/gexec-bd"
cat >"$T/gexec-bd/launch-dynamic" <<'EOT'
#!/bin/sh
echo "[launch] GUEST-EXEC pid=1 t=0s"
exec sleep 3600
EOT
chmod 755 "$T/gexec-bd/launch-dynamic"
gexec_log="$T/gexec-bd/gexec-only-probe.log"
_pl_gexec_at=0
gexec_rc=0
FAKE_DIR=$T PROBE_STAGING_LIMIT=60 probe_launch "$gexec_log" 30 'GUEST-EXEC' "$T/gexec-bd/launch-dynamic" || gexec_rc=$?
probe_owned_kill
[ "$gexec_rc" = 0 ] && [ "$_pl_gexec_at" -gt 0 ]; ck gexec-only-seen-at $?
gexec_stall=$(_pl_contract_stall "$gexec_log" 'gexec-only-probe 30' $((_pl_gexec_at - 300)))
[ "$gexec_stall" = 'gexec-only-probe:no-contract-end(240s)' ]; ck gexec-only-stall $?

for bad in '# only a comment' '' 'ok-probe' 'ok-probe ten' 'ok-probe 0' 'ok-probe 10 nonsense' '../ok 10' 'ok-probe 10
ok-probe 10' 'ok-probe 10 full nonsense' 'ok-probe 10 full' 'ok-probe 10 WHAT=1 full' 'ok-probe 10 PROBE_SERVER_KILL=5
two-probe 10 PROBE_SERVER_KILL=5' 'ok-probe 10 PROBE_SERVER_KILL=5 PROBE_SERVER_KILL=6' 'ok-probe 10 PROBE_SERVER_KILL=0' \
	'ok-probe 10 PROBE_SERVER_KILL=soon' 'ok-probe.server-kill 10'; do
	run_list "$bad"
	{ [ "$rc" != 0 ] && [ ! -f "$T/launched" ] && verdict | grep -q "^GUEST-CONTRACTS-VERDICT FAIL "; } || ck "bad-list[$bad]" 1
done
run_list 'ok-probe 10' FAKE_IMAGES_RC=1
[ "$rc" = 2 ] && [ ! -f "$T/launched" ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL not run: guest images are stale" ]; ck stale-images $?

# the run lock is taken unless the caller says it holds it (lockf is the host command of FreeBSD)
# held until free_lock, and not for a number of seconds: on a busy host the run under test may take longer than that
hold_lock() {
	rm -f "$T/lock.held" "$T/lock.free"
	lockf -k "$T/bd/.darling-run.lock" sh -c ': >"$1/lock.held"; while [ -d "$1" ] && [ ! -e "$1/lock.free" ]; do sleep 0.2; done' hold "$T" &
	holder=$!
	while [ ! -e "$T/lock.held" ] && kill -0 "$holder" 2>/dev/null; do sleep 0.1; done
	[ -e "$T/lock.held" ]; ck lock-holder-starts $?
}
free_lock() { : >"$T/lock.free"; wait "$holder"; }
if command -v lockf >/dev/null 2>&1; then
	hold_lock
	run_list 'ok-probe 10' DARLING_LOCK_HELD= PROBE_LOCK_WAIT=1
	[ "$rc" = 2 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL not run: another run holds the lock" ]; ck lock-busy $?
	run_list 'ok-probe 10'
	[ "$rc" = 0 ]; ck lock-held-by-the-caller $?
	free_lock
fi

# one probe alone: it takes the same lock, and leaves it to a caller that says it holds it
run_one() { # probe [VAR=value ...]; sets rc, the output is in $T/out
	_p=$1; shift
	rm -f "$T/launched" "$T/cc.seen"
	env "DARLING_SRC_DIR=$SRC" "DARLING_BUILD_DIR=$T/bd" "DARLING_OVERLAY=$T/overlay" "BSD_SDK_FLAT=$T/sdk" \
		"FAKE_DIR=$T" "PROBE_SUDO=" "PROBE_CC=$T/cc" "PROBE_LD=$T/cc" DARLING_LOCK_HELD=1 "$@" \
		sh "$SRC/build-freebsd/guest-probe.sh" "$_p" 10 ${_word:-} >"$T/out" 2>"$T/err"
	rc=$?
}
probe linked-probe <<'EOT'
: <<'HEAD'
 * PROBE-LINK: usr/lib/libfirst.dylib
 * PROBE-LINK: usr/lib/libsecond.dylib */
HEAD
echo "PROBE-OK linked: all cases"
EOT
run_one linked-probe
[ "$rc" = 0 ] && has "$T/out" "PROBE-OK linked: all cases"; ck one-probe $?
has "$T/cc.seen" "$T/overlay/usr/lib/libfirst.dylib $T/overlay/usr/lib/libsecond.dylib $T/overlay/usr/lib/libSystem.B.dylib"
ck link-lines $?
has "$T/cc.seen" "-adhoc_codesign"; [ $? != 0 ]; ck no-signature-unasked $?
probe signed-probe <<'EOT'
: <<'HEAD'
 * PROBE-SIGNED: adhoc
HEAD
echo "PROBE-OK signed: all cases"
EOT
run_one signed-probe
[ "$rc" = 0 ] && has "$T/cc.seen" "-adhoc_codesign"; ck signature-line $?
# a probe with a verdict word of its own says why it failed, in capitals too
probe worded-probe <<'EOT'
echo "WORD-VERDICT FAIL signal=11 stage=2"
EOT
_word=WORD-VERDICT; run_one worded-probe; _word=
[ "$rc" = 1 ] && has "$T/out" "WORD-VERDICT FAIL signal=11 stage=2" && has "$T/pattern.seen" "^WORD-VERDICT FAIL"
ck one-probe-fail-in-capitals $?
# a report about a fault is printed by a live process too: a probe which handles the fault goes on to its verdict
probe handled-fault-probe <<'EOT'
echo "[darling-mldr] FATAL signal 11 (code=1) at addr=0x10"
echo "Terminating due to uncaught exception"
sleep 3
echo "PROBE-OK handled-fault: all cases"
EOT
run_one handled-fault-probe FAKE_SERVER=1
[ "$rc" = 0 ] && has "$T/out" "PROBE-OK handled-fault: all cases"; ck one-probe-waits-past-a-fault-report $?
if command -v lockf >/dev/null 2>&1; then
	hold_lock
	run_one linked-probe DARLING_LOCK_HELD= PROBE_LOCK_WAIT=1
	[ "$rc" = 2 ] && [ ! -f "$T/launched" ] && has "$T/out" "PROBE-FAIL linked-probe not run: another run holds the lock"; ck one-lock-busy $?
	run_one linked-probe PROBE_LOCK_WAIT=1
	[ "$rc" = 0 ]; ck one-lock-held-by-the-caller $?
	free_lock
fi

# the gate step, with the gate's own gate_probe
sed -n '/^# START_GATE_PROBE/,/^# END_GATE_PROBE/p' "$HERE/stage-gate.sh" >"$T/gate.sh"
sed -n '/^# START_GATE_CONTRACTS/,/^# END_GATE_CONTRACTS/p' "$HERE/stage-gate.sh" >"$T/step.sh"
[ -s "$T/gate.sh" ] && grep -q gate_probe "$T/step.sh"; ck gate-step $?
gate() { # list text, DARLING_LOCK_HELD: the gate has two ways to call a probe; [STAGE_GATE_FULL]
	printf '%s\n' "$1" >"$SRC/build-freebsd/guest-contracts.txt"
	(
		orphan_begin() { :; }; orphan_end() { :; }; stage_fail() { echo STAGE-FAILED; }
		lockf() { shift 3; "$@"; }
		. "$T/gate.sh"
		HERE="$SRC/build-freebsd"; SRCD="$SRC"; DARLING_LOCK_HELD=$2; export DARLING_LOCK_HELD
		STAGE_GATE_FULL=$3; export STAGE_GATE_FULL
		DARLING_BUILD_DIR="$T/bd"; DARLING_OVERLAY="$T/overlay"; BSD_SDK_FLAT="$T/sdk"
		FAKE_DIR="$T"; PROBE_SUDO=; PROBE_CC="$T/cc"; PROBE_LD="$T/cc"
		PROBE_METER="$T/meter"
		export DARLING_BUILD_DIR DARLING_OVERLAY BSD_SDK_FLAT FAKE_DIR PROBE_SUDO PROBE_CC PROBE_LD PROBE_METER
		. "$T/step.sh"
	) >"$T/out" 2>&1
}
for held in 1 ''; do
	gate 'ok-probe 10' "$held"
	[ "$(cat "$T/out")" = "GUEST-CONTRACTS-VERDICT pass ok=1" ]; ck "gate-green[held=$held]" $?
	gate 'fail-probe 10
ok-probe 10' "$held"
	has "$T/out" "GUEST-CONTRACTS-VERDICT FAIL ok=1 fail=1 fail-probe:fail" && has "$T/out" STAGE-FAILED &&
		has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: fail-probe: PROBE-FAIL fail: 1 of 2 cases"; ck "gate-red[held=$held]" $?
done
gate 'ok-probe 10
fail-probe 10 full' 1
[ "$(cat "$T/out")" = "GUEST-CONTRACTS-VERDICT pass ok=1 full-only=1" ]; ck gate-quick $?
gate 'ok-probe 10
two-probe 10 full' 1 1
[ "$(cat "$T/out")" = "GUEST-CONTRACTS-VERDICT pass ok=2" ]; ck gate-full $?
# a second run does not fail the gate, and the gate shows what was measured
rm -f "$T"/once.*
printf 'PROBE-OK gate-slow: all cases\n' >"$T/gate-slow.line"
probe gate-slow-probe <<'EOT'
[ -e "$FAKE_DIR/once.gate-slow" ] && { cat "$FAKE_DIR/gate-slow.line"; exit 0; }
: >"$FAKE_DIR/once.gate-slow"
exec sleep 3600
EOT
FAKE_METER=starved; export FAKE_METER
gate 'gate-slow-probe 1' 1
has "$T/out" "GUEST-CONTRACTS-VERDICT pass ok=1 retried=1" && has "$T/out" "PROBE-DETAIL GUEST-CONTRACTS: gate-slow-probe: out of time" &&
	! has "$T/out" STAGE-FAILED; ck gate-starved $?
unset FAKE_METER

# START_HOST_CHECKS_ORDER_TEST
# Contract: the host self-checks of the tail run before the first guest probe, so a red one
# stops the gate in its first minute instead of after the guest work.
awk '!/^[[:space:]]*#/ && /gate_probe [A-Z]/ { if (!p) p = NR } /^host_checks "/ { h = NR } END { exit !(h && p && h < p) }' "$HERE/stage-gate.sh"
ck host-checks-before-guests $?
# END_HOST_CHECKS_ORDER_TEST

# probe_server_crash and probe_server_gate, the way every probe reads the launcher's last word about the server
crash_of() { # log lines; sets rc, the line found is in $T/out
	printf '%s\n' "$@" >"$T/srv.log"
	(. "$HERE/probe-launch.sh"; [ -z "${CRASH_NOTIFY:-}" ] || : >"$CRASH_NOTIFY"; PROBE_CRASH_WAIT=${CRASH_WAIT:-10} probe_server_crash "$T/srv.log") >"$T/out" 2>"$T/err"
	rc=$?
}
gone=$(sh -c 'echo $$') # a pid with no process behind it
crash_of "[launch] DSERVER pid=$gone" "PROBE-OK all cases" "[launch] DSERVER-CRASH pid=$gone signal=11 core"
[ "$rc" = 0 ] && [ "$(cat "$T/out")" = "DSERVER-CRASH pid=$gone signal=11 core" ]; ck crash-line $?
crash_of "[launch] DSERVER pid=$gone" "half a line[launch] DSERVER-CRASH pid=$gone signal=6"
[ "$rc" = 0 ] && [ "$(cat "$T/out")" = "DSERVER-CRASH pid=$gone signal=6" ]; ck crash-line-glued $?
for end in graceful signal=9 status=1 "status unknown"; do
	crash_of "[launch] DSERVER pid=$gone" "[launch] DSERVER-EXIT pid=$gone $end"
	[ "$rc" = 1 ] && [ ! -s "$T/out" ]; ck "no-crash[$end]" $?
done
crash_of "the launcher never got as far as a server"
[ "$rc" = 1 ] && [ ! -s "$T/out" ] && [ ! -s "$T/err" ]; ck no-server $?
crash_of "[launch] DSERVER pid=$gone" "PROBE-OK all cases"
[ "$rc" = 1 ] && has "$T/err" "did not say how server pid $gone ended"; ck server-gone-without-a-word $?
# the line comes after the question, while the server pid is still there; a line on the way there ends nothing
sleep 5 & srv=$!
rm -f "$T/crash.ready"
(while [ ! -e "$T/crash.ready" ]; do sleep 0.1; done; echo "[launch] DSERVER-CRASH pid=$srv signal=11" >>"$T/srv.log") &
writer=$!
CRASH_NOTIFY="$T/crash.ready" crash_of "[launch] DSERVER pid=$srv" "[launch] DSERVER-EXIT pid=$srv SIGKILL"
wait "$writer"
unset CRASH_NOTIFY
[ "$rc" = 0 ] && [ "$(cat "$T/out")" = "DSERVER-CRASH pid=$srv signal=11" ]; ck crash-line-waited-for $?
CRASH_WAIT=1 crash_of "[launch] DSERVER pid=$srv"
[ "$rc" = 1 ] && has "$T/err" "did not say how server pid $srv ended"; ck wait-is-bounded $?
kill "$srv" 2>/dev/null; wait "$srv" 2>/dev/null
printf '%s\n' "[launch] DSERVER pid=$gone" "[launch] DSERVER-CRASH pid=$gone signal=11" >"$T/srv.log"
(. "$HERE/probe-launch.sh"; probe_server_gate "$T/srv.log" "X-VERDICT FAIL"; echo went-on) >"$T/out" 2>&1
[ $? = 1 ] && [ "$(cat "$T/out")" = "X-VERDICT FAIL server crashed: DSERVER-CRASH pid=$gone signal=11 log=$T/srv.log" ]; ck gate-red $?
printf '%s\n' "[launch] DSERVER pid=$gone" "[launch] DSERVER-EXIT pid=$gone graceful" >"$T/srv.log"
(. "$HERE/probe-launch.sh"; probe_server_gate "$T/srv.log" "X-VERDICT FAIL"; echo went-on) >"$T/out" 2>&1
[ $? = 0 ] && [ "$(cat "$T/out")" = went-on ]; ck gate-silent $?
# every probe that starts a guest and gives a verdict asks: whoever launches through probe_launch, and whoever the
# stage gate runs
n=0
for f in $({ grep -lE '^[[:space:]]*probe_launch ' "$HERE"/*.sh
	grep -oE '\$HERE/[A-Za-z0-9._/-]+\.sh' "$HERE/stage-gate.sh"
	sed -n 's/.*gate_probe [A-Z0-9-]* \([A-Za-z0-9._-]*\.sh\).*/\1/p' "$HERE/stage-gate.sh"
	echo sig-reentry-probe-run.sh; } | sed "s|^$HERE/||; s|^\$HERE/||" | sort -u); do
	case "$f" in probe-log-race-test.sh) continue ;; esac # tests probe_launch itself, starts no server
	grep -qE '^[^#]*(probe_launch |launch-dynamic)' "$HERE/$f" 2>/dev/null || continue
	n=$((n + 1))
	grep -qE 'probe_server_(gate|crash) "\$LOG"' "$HERE/$f"; ck "asks-about-the-server:$f" $?
	# Outer timeout of a guest launch through probe_launch uses the shared staging-aware formula.
	# outer_bad_lines joins backslash continuations first: guest-probe and the draw probes put
	# probe_launch, timeout and launch-dynamic on separate lines, and any timeout form is covered.
	# The single exception registry holds the debug helpers this class does not cover.
	if outer_exception_reason "$f" >/dev/null; then
		:
	elif grep -qE 'probe_launch ' "$HERE/$f" && grep -qE 'launch-dynamic' "$HERE/$f" && grep -q 'timeout' "$HERE/$f"; then
		if [ -n "$(outer_bad_lines "$HERE/$f")" ]; then ck "outer-limit-is-shared:$f" 1; else ck "outer-limit-is-shared:$f" 0; fi
	fi
done
[ "$n" -ge 40 ]; ck "asks-about-the-server-list:$n" $?

# the named exception registry must not rot: every exact name exists and is still outside
# the rule; a missing file or an already-migrated (probe_outer_limit) entry is red
while IFS='|' read -r _en _er; do
	[ -n "$_en" ] || continue
	if [ -f "$HERE/$_en" ]; then ck "outer-exception-exists:$_en" 0; else ck "outer-exception-exists:$_en" 1; fi
	if grep -q probe_outer_limit "$HERE/$_en" 2>/dev/null; then ck "outer-exception-still-out:$_en" 1; else ck "outer-exception-still-out:$_en" 0; fi
done <<EOF
$outer_exception_list
EOF

# guard negative/positive control: a start-based hardcoded limit in the multi-line guest-probe
# launch is caught (red); the same copy with the shared formula and the real tree file are clean
cp "$HERE/guest-probe.sh" "$T/gp-good.sh"
cp "$HERE/guest-probe.sh" "$T/gp-bad.sh"
sed 's/probe_outer_limit "\$2"/120/; s/probe_outer_limit "\$WAIT"/120/' "$T/gp-bad.sh" > "$T/gp-bad.tmp" && mv "$T/gp-bad.tmp" "$T/gp-bad.sh"
if [ -n "$(outer_bad_lines "$T/gp-bad.sh")" ]; then ck outer-limit-negative-control 0; else ck outer-limit-negative-control 1; fi
if [ -z "$(outer_bad_lines "$T/gp-good.sh")" ] && [ -z "$(outer_bad_lines "$HERE/guest-probe.sh")" ]; then ck outer-limit-positive-control 0; else ck outer-limit-positive-control 1; fi

# every probe of the tree's list has its source
n=0
for p in $(awk '!/^[[:space:]]*(#|$)/ { print $1 }' "$HERE/guest-contracts.txt"); do
	n=$((n + 1))
	[ -f "$HERE/../tests/src/$p.c" ]; ck "no-source:$p" $?
done
[ "$n" -gt 0 ]; ck list-of-the-tree $?

SMOKE="$HERE/../tests/launch-dynamic-smoke.c"

# the layout of the guest root, cut out of the launcher and built for the host: a new root gets the /private
# directories and the links into them, one made without them is not reused, one made with them is
{
	printf '#include <errno.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <sys/stat.h>\n#include <unistd.h>\n'
	printf '#include "%s"\n' "$HERE/../src/include/darling/env_switch.h"
	sed -n '/\/\* START_GUEST_ROOT_LAYOUT/,/\/\* END_STAGE_KEEP_POLICY/p' "$SMOKE"
	printf 'int main(int argc, char **argv) {\n(void)argv;\nif (argc > 1) return lay_out_guest_root() != 0;\n'
	printf 'const char *why = full_stage_reason();\nputs(why ? why : "keep");\nreturn 0;\n}\n'
} >"$T/layout.c"
if "${CC:-cc}" -DLOCAL_OVERLAY="\"$T/sysroot\"" -o "$T/layout" "$T/layout.c" 2>"$T/cc.log"; then
	mkdir -p "$T/sysroot/usr/lib" "$T/sysroot/tmp"; : >"$T/sysroot/usr/lib/libSystem.B.dylib"
	env -u DARLING_SMOKE_REFRESH "$T/layout" | grep -q /private; ck root-without-layout-is-staged-again $?
	rmdir "$T/sysroot/tmp"; "$T/layout" make; ck root-layout-made $?
	: >"$T/sysroot/tmp/through-link"; [ -f "$T/sysroot/private/tmp/through-link" ] && [ -k "$T/sysroot/private/tmp" ] &&
		[ -k "$T/sysroot/private/var/tmp" ] && [ -d "$T/sysroot/etc" ] && [ "$(readlink "$T/sysroot/var")" = private/var ]
	ck root-layout-is-the-macos-one $?
	[ "$(env -u DARLING_SMOKE_REFRESH "$T/layout")" = keep ]; ck root-with-layout-is-kept $?
	"$T/layout" make; ck root-layout-made-twice $?
else
	cat "$T/cc.log" >&2; ck layout-block-builds 1
fi

# the launcher's copy of the extra programs, cut out of the launcher and built for the host
{
	printf '#include <fcntl.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <sys/stat.h>\n#include <unistd.h>\n'
	printf '#define LOCAL_OVERLAY getenv("FAKE_OVERLAY")\n'
	sed -n '/^static int copy_file(/,/^}/p' "$SMOKE"
	printf 'int main(void) {\nconst char *sd = getenv("DARLING_SRC_DIR");\n'
	sed -n '/\/\* START_EXTRA_BINARIES/,/\/\* END_EXTRA_BINARIES/p' "$SMOKE"
	printf 'return 0;\n}\n'
} >"$T/extra.c"
mkdir -p "$T/copied"; echo outside >"$SRC/x"; echo new-a >"$SRC/tests/a-macho"; echo new-b >"$SRC/tests/b-macho"; echo old >"$T/copied/gone-macho"
if "${CC:-cc}" -o "$T/extra" "$T/extra.c" 2>"$T/cc.log"; then
	FAKE_OVERLAY="$T/copied" DARLING_SRC_DIR="$SRC" DARLING_TEST_EXTRA_BINARIES="a-macho::gone-macho:../x:b-macho" \
		"$T/extra" >"$T/out" 2>&1
	[ "$(cat "$T/copied/a-macho" 2>/dev/null)" = new-a ] && [ "$(cat "$T/copied/b-macho" 2>/dev/null)" = new-b ]; ck extra-copied $?
	[ ! -f "$T/copied/gone-macho" ]; ck extra-old-copy-removed $?
	[ ! -f "$T/x" ]; ck extra-stays-inside $?
else
	cat "$T/cc.log" >&2; ck extra-block-builds 1
fi

# the launcher's words about the end of its server, cut out of the launcher and built for the host under its name (the
# name is how probe_server_end knows a launcher): a server that ends first is named first, and an end nobody asked
# for is a crash whatever its signal or status
{
	printf '#include <errno.h>\n#include <signal.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <sys/wait.h>\n#include <unistd.h>\n'
	printf 'static volatile pid_t g_guest_pid = 0;\n'
	sed -n '/\/\* START_SERVER_END_ORDERED/,/\/\* END_SERVER_END_ORDERED/p' "$SMOKE"
	sed -n '/\/\* START_REPORT_DSERVER_END/,/\/\* END_REPORT_DSERVER_END/p' "$SMOKE"
	sed -n '/\/\* START_GUEST_WAIT/,/\/\* END_GUEST_WAIT/p' "$SMOKE"
	printf '#define usleep(us) usleep((us) / 10)\n' # the same steps of the stop, ten times as fast
	sed -n '/^static void stop_dserver(/,/^}/p' "$SMOKE"
	printf '#undef usleep\n'
	cat <<'EOT'
static void leave0(int sig) { (void)sig; _exit(0); }
static void leave1(int sig) { (void)sig; _exit(1); }
/* leaves with 0 when the pipe closes, as darlingserver does, unless its mode says otherwise */
static pid_t server(const char *mode, int *wfd) {
	int p[2];
	char c;
	if (pipe(p)) exit(2);
	if (!strcmp(mode, "deaf-kill")) signal(SIGTERM, SIG_IGN);
	pid_t s = fork();
	if (s == 0) {
		close(p[1]);
		if (!strncmp(mode, "deaf-", 5))
			for (;;) pause();
		while (read(p[0], &c, 1) != 0) ;
		if (!strcmp(mode, "eof-killed")) raise(SIGKILL);
		_exit(!strcmp(mode, "eof-fail"));
	}
	close(p[0]);
	*wfd = p[1];
	return s;
}
/* wait FILE: the server's pid goes to FILE, and the guest stays until that server has been reaped */
static int told_from_outside(const char *file) {
EOT
	sed -n '/\/\* START_SERVER_END_ORDER_HANDLER/,/\/\* END_SERVER_END_ORDER_HANDLER/p' "$SMOKE"
	cat <<'EOT'
	signal(SIGUSR1, leave0);
	signal(SIGUSR2, leave1);
	int w, i;
	pid_t s = server("eof", &w), watched = s;
	pid_t guest = fork();
	if (guest == 0) {
		close(w);
		setpgid(0, 0);
		signal(SIGTERM, SIG_IGN);
		for (i = 0; i < 1000 && kill(watched, 0) == 0; i++) usleep(10000);
		_exit(0);
	}
	setpgid(guest, guest);
	g_guest_pid = guest;
	signal(SIGTERM, forward_signal);
	char tmp[1024];
	snprintf(tmp, sizeof(tmp), "%s.new", file);
	FILE *f = fopen(tmp, "w");
	if (!f) return 2;
	fprintf(f, "%d\n", (int)s);
	fclose(f);
	rename(tmp, file);
	wait_for_guest(guest, &s);
	if (s > 0) stop_dserver(s, w);
	return 0;
}
int main(int argc, char **argv) {
	int w, st;
	if (argc == 3 && !strcmp(argv[1], "wait"))
		return told_from_outside(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "stop")) {
		pid_t s = server(argv[2], &w);
		stop_dserver(s, w);
		return 0;
	}
	pid_t dead = fork();
	if (dead == 0) abort();
	pid_t guest = fork();
	if (guest == 0) { sleep(1); fputs("guest-end\n", stderr); _exit(3); }
	pid_t s = dead;
	st = wait_for_guest(guest, &s);
	fprintf(stderr, "guest=%d reaped=%d\n", WEXITSTATUS(st), s == -1);
	pid_t alive = fork();
	if (alive == 0) { pause(); _exit(0); }
	guest = fork();
	if (guest == 0) _exit(5);
	s = alive;
	st = wait_for_guest(guest, &s);
	fprintf(stderr, "guest=%d left=%d\n", WEXITSTATUS(st), s == alive);
	kill(alive, SIGKILL);
	waitpid(alive, &st, 0);
	return 0;
}
EOT
} >"$T/wait.c"
said() { sed 's/pid=[0-9]*/pid=N/; s/ core$//; s/^\[launch\] //' "$T/out" | tr '\n' ';'; }
if "${CC:-cc}" -o "$T/launch-dynamic" "$T/wait.c" 2>"$T/cc.log"; then
	"$T/launch-dynamic" >"$T/out" 2>&1
	[ "$(said)" = "DSERVER-CRASH pid=N signal=6;guest-end;guest=3 reaped=1;guest=5 left=1;" ]; ck server-end-named-at-once $?
	# the launcher's own stop of its server: how it may end then, and what is still a crash
	stopped() { # server-mode expected
		"$T/launch-dynamic" stop "$1" >"$T/out" 2>&1
		[ "$(said)" = "$2" ]; ck "server-stopped[$1:$(said)]" $?
	}
	stopped eof "DSERVER-EXIT pid=N graceful;"
	stopped eof-killed "DSERVER-CRASH pid=N signal=9 unasked;"
	stopped eof-fail "DSERVER-CRASH pid=N status=1;"
	stopped deaf-term "DSERVER-EXIT pid=N no exit on pipe close, SIGTERM;DSERVER-EXIT pid=N signal=15;"
	stopped deaf-kill "DSERVER-EXIT pid=N no exit on pipe close, SIGTERM;DSERVER-EXIT pid=N SIGKILL;DSERVER-EXIT pid=N signal=9;"
	# the server ends while the guest runs: who asked decides, not the signal
	ended() { # name what-is-done expected; $l is the launcher, $s its server
		rm -f "$T/spid"
		"$T/launch-dynamic" wait "$T/spid" >"$T/out" 2>&1 &
		l=$!
		i=0
		while [ ! -s "$T/spid" ] && [ "$i" -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
		s=$(cat "$T/spid")
		eval "$2"
		wait "$l"
		[ "$(said)" = "$3" ]; ck "server-ended[$1:$(said)]" $?
	}
	ended ordered '(. "$HERE/probe-launch.sh"; PROBE_SUDO=; probe_server_end "$s")' "DSERVER-EXIT pid=N signal=9;"
	ended killed 'kill -KILL "$s"' "DSERVER-CRASH pid=N signal=9 unasked;"
	ended termed 'kill -TERM "$s"' "DSERVER-CRASH pid=N signal=15 unasked;"
	ended run-stopped 'kill -TERM "$l"; kill -KILL "$s"' "DSERVER-EXIT pid=N signal=9;"
	ended left-by-itself 'kill -USR1 "$s"' "DSERVER-CRASH pid=N status=0 unasked;"
	ended failed 'kill -USR2 "$s"' "DSERVER-CRASH pid=N status=1;"
	ended segv-under-order 'kill -URG "$l"; kill -SEGV "$s"' "DSERVER-CRASH pid=N signal=11;"
else
	cat "$T/cc.log" >&2; ck guest-wait-builds 1
fi
awk '/START_SERVER_END_ORDER_HANDLER/ { h = NR } /pid_t dserver_pid = fork\(\);/ && !f { f = NR } END { exit !(h && f && h < f) }' "$SMOKE"
ck order-handler-before-the-server $?

# no script stops a server behind its launcher's back (by name: the NOKILL check of stage-gate.sh, for every process),
# and whoever stops a server through probe_server_end or the owned tree stop has it by then
hits=$(cd "$HERE" && awk '
	FNR == 1 { loop = 0 }
	/^[[:space:]]*#/ { next }
	/for [A-Za-z_]+ in (\$\(pgrep [^)]*darlingserver|\$_server)/ { loop = 1 }
	/kill (-9|-KILL|-s KILL) / && (loop || /\$_(pids|server)|darlingserver/) { print FILENAME ":" FNR }
	loop && /(^|[ \t;])done([ \t;]|$)/ { loop = 0 }
' $(ls *.sh probes/*.sh | grep -v '^guest-contracts-test\.sh$') | tr '\n' ' ')
[ -z "$hits" ]; ck "server-killed-without-order:$hits" $?
n=0
for f in $(cd "$HERE" && grep -lE '^[^#]*(probe_server_end|probe_owned_kill)([ \t]|$)' *.sh probes/*.sh); do
	case "$f" in probe-launch.sh | guest-contracts-test.sh) continue ;; esac
	n=$((n + 1))
	awk '/^\. .*probe-launch\.sh/ { s = 1 } /^[^#]*(probe_server_end|probe_owned_kill)([ \t]|$)/ && !s { bad = 1 } END { exit bad }' "$HERE/$f"
	ck "server-end-not-sourced:$f" $?
done
[ "$n" -ge 20 ]; ck "server-end-users:$n" $?

# the same for every script: no wait ends on such a report
hits=$(cd "$HERE" && awk '
	FNR == 1 { held = "" }
	/^[[:space:]]*#/ { next }
	held != "" { if ($1 == "break") print held; held = "" }
	/FATAL signal|Terminating due to|uncaught exception/ {
		if (/(^|[ \t;])(probe_launch |_wait_for=)/ || /&&[ \t]*break/) print FILENAME ":" FNR
		else if (/grep .*;[ \t]*then$/) held = FILENAME ":" FNR
	}
' $(ls *.sh probes/*.sh | grep -v '^guest-contracts-test\.sh$') | tr '\n' ' ')
[ -z "$hits" ]; ck "wait-ends-on-a-fault-report:$hits" $?

wait "$second" 2>/dev/null
grep -qx SECOND-RUN-CASES-OK "$T/second.out" || { cat "$T/second.err" >&2; ck "second-run-cases:$(cat "$T/second.out")" 1; }
if [ -z "$tfail" ]; then echo "GUEST-CONTRACTS-TEST pass"; exit 0; fi
echo "GUEST-CONTRACTS-TEST fail$tfail"
exit 1
