#!/bin/sh
# guest-contracts-test.sh - the list mode of guest-probe.sh, its runner, the gate line, the run lock and the link lines
# of a probe, and the launcher's copy of the extra programs, without a guest: the probes are shell scripts and one C file, the "compiler" copies or builds them
# for the host, the "launcher" copies what it is asked for into a directory and runs the runner built for the host.
# Prints one line: GUEST-CONTRACTS-TEST pass|fail [checks]; exit 0 on pass.
HERE=$(cd "$(dirname "$0")" && pwd)
PATH="/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"; export PATH
T=$(mktemp -d "${TMPDIR:-/tmp}/guest-contracts-test.XXXXXX") || { echo "GUEST-CONTRACTS-TEST fail mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT
ulimit -c 0
unset DARLING_LOCK_HELD DARLING_NODE_LOCK PROBE_ENV DARLING_SMOKE_REFRESH GUEST_CONTRACTS_FULL STAGE_GATE_FULL \
	STAGE_GATE_CONTRACTS_RUN STAGE_GATE_RUN_ALL FAKE_SERVER
tfail=""
ck() { # name rc-of-the-condition(0 = ok)
	[ "$2" = 0 ] || tfail="$tfail $1"
}
has() { grep -qF -- "$2" "$1"; } # file text

SRC="$T/src"; mkdir -p "$SRC/build-freebsd" "$SRC/tests/src" "$T/bd" "$T/sdk/usr/include" "$T/overlay"
cp "$HERE/guest-probe.sh" "$SRC/build-freebsd/"
"${CC:-cc}" -Wall -o "$T/runner" "$HERE/../tests/src/guest-contracts-runner.c" 2>"$T/cc.log" ||
	{ cat "$T/cc.log" >&2; echo "GUEST-CONTRACTS-TEST fail runner-does-not-build"; exit 1; }
: >"$SRC/tests/src/guest-contracts-runner.c"
echo 'exit ${FAKE_IMAGES_RC:-0}' >"$SRC/build-freebsd/guest-images.sh"
cat >"$SRC/build-freebsd/probe-launch.sh" <<'EOT'
probe_launch() {
	_pl_log=$1; printf '%s\n' "$2" >"$FAKE_DIR/wait.seen"; printf '%s\n' "$3" >"$FAKE_DIR/pattern.seen"
	_pat=$3; shift 3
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
probe_owned_kill() { :; }
EOT
# the walk over the processes of the run is the real one
sed -n '/^_pl_descendants() {/,/^}/p' "$HERE/probe-launch.sh" >>"$SRC/build-freebsd/probe-launch.sh"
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
	"$FAKE_DIR/darlingserver" </dev/null >/dev/null 2>&1 &
	echo $! >"$FAKE_DIR/server.pid"
fi
GUEST_CONTRACTS_DIR="$FAKE_DIR/guest" exec "$FAKE_DIR/runner"
EOT
chmod 755 "$T/cc" "$T/bd/launch-dynamic"
# a process that the wrapper takes for the server of the run by its name
printf '#include <unistd.h>\nint main(void) { alarm(60); pause(); return 0; }\n' >"$T/darlingserver.c"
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
sleep 20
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
# FAKE_SAY=never nothing notices. The probe itself is the first to end, as it may be in the guest: the others are left alone
probe departing-probe <<'EOT'
[ -n "${PROBE_SERVER_KILL:-}" ] || { echo "PROBE-OK departing: all cases"; exit 0; }
[ "${FAKE_SAY:-3}" != never ] || { echo "PROBE kill-server"; exec sleep 60; }
watch() {
	while :; do
		case "$(ps -o state= -p "$(cat "$FAKE_DIR/server.pid")" 2>/dev/null)" in ""|Z*) break ;; esac
		sleep 1
	done
	sleep "$2"
	echo "darling: darlingserver is gone, terminating process $1"
}
n=1
while [ "$n" -lt "${FAKE_SAY:-3}" ]; do watch "$n" 1 & n=$((n + 1)); done
sleep 1
echo "PROBE kill-server"
watch 0 0
EOT
# ends without asking for the kill, and looks two seconds later whether the runner is still there and left this alone
probe early-probe <<'EOT'
( sleep 2; kill -0 "$PPID" && : >"$FAKE_DIR/extra.stayed" ) >/dev/null 2>&1 &
echo "PROBE-OK early: all cases"
EOT
run_list() { # list text [VAR=value ...]; sets rc, the output is in $T/out
	printf '%s\n' "$1" >"$T/list"; shift
	rm -f "$T/launched"
	env "DARLING_SRC_DIR=$SRC" "DARLING_BUILD_DIR=$T/bd" "DARLING_OVERLAY=$T/overlay" "BSD_SDK_FLAT=$T/sdk" \
		"FAKE_DIR=$T" "PROBE_SUDO=" "PROBE_CC=$T/cc" "PROBE_LD=$T/cc" WHAT=outer DARLING_LOCK_HELD=1 "$@" \
		sh "$SRC/build-freebsd/guest-probe.sh" "--list=$T/list" >"$T/out" 2>"$T/err"
	rc=$?
}
verdict() { grep '^GUEST-CONTRACTS-VERDICT' "$T/out"; }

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
has "$T/out" "processes ended without saying that the server is gone (2 lines)"; ck departure-silent-detail $?
# a probe that never asks for the kill showed nothing about it
run_list 'early-probe 10 PROBE_SERVER_KILL=5' FAKE_SERVER=1
[ "$rc" = 1 ] && [ "$(verdict)" = "GUEST-CONTRACTS-VERDICT FAIL ok=0 fail=1 early-probe.server-kill:no-kill-request" ]; ck departure-not-asked $?
[ -f "$T/extra.stayed" ]; ck departure-runner-stays $?
kill "$(cat "$T/server.pid")" 2>/dev/null
# without such a line the request is not an end of the wait
run_list 'ok-probe 10'
! echo "PROBE kill-server" | grep -q "$(cat "$T/pattern.seen")"; ck no-departure-pattern $?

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
	while [ ! -e "$T/lock.held" ] && kill -0 $! 2>/dev/null; do sleep 0.1; done
	[ -e "$T/lock.held" ]; ck lock-holder-starts $?
}
free_lock() { : >"$T/lock.free"; wait; }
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
		export DARLING_BUILD_DIR DARLING_OVERLAY BSD_SDK_FLAT FAKE_DIR PROBE_SUDO PROBE_CC PROBE_LD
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

# probe_server_crash and probe_server_gate, the way every probe reads the launcher's last word about the server
crash_of() { # log lines; sets rc, the line found is in $T/out
	printf '%s\n' "$@" >"$T/srv.log"
	(. "$HERE/probe-launch.sh"; PROBE_CRASH_WAIT=${CRASH_WAIT:-10} probe_server_crash "$T/srv.log") >"$T/out" 2>"$T/err"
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
(sleep 1; echo "[launch] DSERVER-CRASH pid=$srv signal=11" >>"$T/srv.log") &
crash_of "[launch] DSERVER pid=$srv" "[launch] DSERVER-EXIT pid=$srv SIGKILL"
[ "$rc" = 0 ] && [ "$(cat "$T/out")" = "DSERVER-CRASH pid=$srv signal=11" ]; ck crash-line-waited-for $?
CRASH_WAIT=1 crash_of "[launch] DSERVER pid=$srv"
[ "$rc" = 1 ] && has "$T/err" "did not say how server pid $srv ended"; ck wait-is-bounded $?
kill "$srv" 2>/dev/null; wait 2>/dev/null
printf '%s\n' "[launch] DSERVER pid=$gone" "[launch] DSERVER-CRASH pid=$gone signal=11" >"$T/srv.log"
(. "$HERE/probe-launch.sh"; probe_server_gate "$T/srv.log" "X-VERDICT FAIL"; echo went-on) >"$T/out" 2>&1
[ $? = 1 ] && [ "$(cat "$T/out")" = "X-VERDICT FAIL server crashed: DSERVER-CRASH pid=$gone signal=11 log=$T/srv.log" ]; ck gate-red $?
printf '%s\n' "[launch] DSERVER pid=$gone" "[launch] DSERVER-EXIT pid=$gone graceful" >"$T/srv.log"
(. "$HERE/probe-launch.sh"; probe_server_gate "$T/srv.log" "X-VERDICT FAIL"; echo went-on) >"$T/out" 2>&1
[ $? = 0 ] && [ "$(cat "$T/out")" = went-on ]; ck gate-silent $?
# every probe that starts a guest and gives a verdict asks: whoever launches through probe_launch, and whoever the
# stage gate runs (sig-reentry-probe-run.sh is neither)
n=0
for f in $({ grep -lE '^[[:space:]]*probe_launch ' "$HERE"/*.sh
	grep -oE '\$HERE/[A-Za-z0-9._/-]+\.sh' "$HERE/stage-gate.sh"
	sed -n 's/.*gate_probe [A-Z0-9-]* \([A-Za-z0-9._-]*\.sh\).*/\1/p' "$HERE/stage-gate.sh"
	echo sig-reentry-probe-run.sh; } | sed "s|^$HERE/||; s|^\$HERE/||" | sort -u); do
	case "$f" in probe-log-race-test.sh) continue ;; esac # tests probe_launch itself, starts no server
	grep -qE '^[^#]*(probe_launch |launch-dynamic)' "$HERE/$f" 2>/dev/null || continue
	n=$((n + 1))
	grep -qE 'probe_server_(gate|crash) "\$LOG"' "$HERE/$f"; ck "asks-about-the-server:$f" $?
done
[ "$n" -ge 40 ]; ck "asks-about-the-server-list:$n" $?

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
# and whoever uses probe_server_end has it by then
hits=$(cd "$HERE" && awk '
	FNR == 1 { loop = 0 }
	/^[[:space:]]*#/ { next }
	/for [A-Za-z_]+ in (\$\(pgrep [^)]*darlingserver|\$_server)/ { loop = 1 }
	/kill (-9|-KILL|-s KILL) / && (loop || /\$_(pids|server)|darlingserver/) { print FILENAME ":" FNR }
	loop && /(^|[ \t;])done([ \t;]|$)/ { loop = 0 }
' $(ls *.sh probes/*.sh | grep -v '^guest-contracts-test\.sh$') | tr '\n' ' ')
[ -z "$hits" ]; ck "server-killed-without-order:$hits" $?
n=0
for f in $(cd "$HERE" && grep -l '^[^#]*probe_server_end ' *.sh probes/*.sh); do
	case "$f" in probe-launch.sh | guest-contracts-test.sh) continue ;; esac
	n=$((n + 1))
	awk '/^\. .*probe-launch\.sh/ { s = 1 } /^[^#]*probe_server_end / && !s { bad = 1 } END { exit bad }' "$HERE/$f"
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

if [ -z "$tfail" ]; then echo "GUEST-CONTRACTS-TEST pass"; exit 0; fi
echo "GUEST-CONTRACTS-TEST fail$tfail"
exit 1
