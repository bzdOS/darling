#!/bin/sh
# keep-one-classify-test.sh - keep-one-check.sh answers as before while it does less work; no gate, no guest.
#  1. is_probe, is_probe_old and run_kind agree with the expressions they stand for, over every stem and suffix below,
#     and start no process (they run with a PATH that finds nothing).
#  2. --with-apply-check: a failed verdict carries the answer of --apply-check for the same tree (ok / refused), a
#     passed one carries none, and nothing is deleted.
#  3. what the machine does counts only through KEEPONE_LIVE_PROCS and KEEPONE_SOCKETS: a live process stops --apply, a
#     socket of a dead process fails the verdict, and neither is seen elsewhere.
# Prints one line: KEEPONE-CLASSIFY-TEST pass|fail      exit 0 on pass.
D=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/keepone-classify.XXXXXX") || { echo "KEEPONE-CLASSIFY-TEST fail mktemp"; exit 1; }
S=
trap 'rm -rf "$T"; [ -z "$S" ] || rm -f "$D/$S"' EXIT
. "$D/keep-one-sandbox.sh"; keepone_sandbox "$T"
v=pass; bad() { v=fail; echo "  $*"; }

# --- 1. the classification
sed -n '/^# START_PROBE_CLASSIFY$/,/^# END_PROBE_CLASSIFY$/p' "$D/keep-one-check.sh" >"$T/classify.sh"
[ -s "$T/classify.sh" ] || bad "no PROBE_CLASSIFY section"
: >"$T/stems"
for s in "" a sig sig-reentry sig-reentry-1122-002606 nw10-1122-002606 x- x--y -x 1x X sigA a_b a.b 'a b' \
	x-1122-00260 x-112-002606 x-1122-002606-9 x1122-002606 cnt cnt1-2 cnt-2 cnt12- cnt-2-3 cnt1-2-3 cnt1x-2 cnt1-x \
	xcnt1-2 cancelrpc-5 cancelrpc3-10 abold7-1 abnew- sigre9-9 sigre9-x abold abold1 abold-1a; do
	printf '%s\n' "$s" >>"$T/stems"
done
while IFS= read -r s; do
	for x in .log -ktrace.out -ring.bin -dserver.txt -dserver-full.txt -dserver-head.txt -procstat.txt -srvgone.txt \
		-server-stderr.txt .txt .out .logx -log .log.old -dserver-tail.txt .LOG .dump ''; do
		printf '%s\n' "$s$x"
	done
done <"$T/stems" >"$T/names"

SUF='(\.log|-ktrace\.out|-ring\.bin|-dserver\.txt|-dserver-full\.txt|-dserver-head\.txt|-procstat\.txt|-srvgone\.txt|-server-stderr\.txt)'
LC_ALL=C grep -E "^[a-z][a-z0-9-]*$SUF\$" "$T/names" >"$T/probe.want"
LC_ALL=C grep -E "^(cancelrpc|abold|abnew|cnt|sigre)[0-9]*-[0-9]+(\.log|-dserver(-head)?\.txt)\$" "$T/names" >"$T/old.want"
LC_ALL=C sed -E 's/-[0-9]{4}-[0-9]{6}$//' "$T/stems" >"$T/kind.want"
[ -s "$T/probe.want" ] && [ -s "$T/old.want" ] || bad "the expressions match nothing"
(
	PATH=/nonexistent
	. "$T/classify.sh"
	while IFS= read -r n; do is_probe "$n" && printf '%s\n' "$n"; done <"$T/names" >"$T/probe.got"
	while IFS= read -r n; do is_probe_old "$n" && printf '%s\n' "$n"; done <"$T/names" >"$T/old.got"
	while IFS= read -r n; do run_kind "$n"; printf '%s\n' "$_kd"; done <"$T/stems" >"$T/kind.got"
) 2>"$T/err"
[ -s "$T/err" ] && bad "the classification started a process or failed: $(head -3 "$T/err")"
for w in probe old kind; do
	cmp -s "$T/$w.want" "$T/$w.got" || bad "$w: $(diff "$T/$w.want" "$T/$w.got" | head -5 | tr '\n' ' ')"
done

# --- 2. one walk for the verdict and the apply check
run() { # root args...
	_r=$1; shift
	KEEPONE_ROOT="$_r" sh "$D/keep-one-check.sh" "$@" 2>/dev/null
}
R="$T/clean"; mkdir -p "$R/build" "$R/backup"
line=$(run "$R" --with-apply-check)
case "$line" in
*apply_check=*) bad "passed verdict has apply_check: $line";;
"KEEP-ONE verdict=pass "*" stale_sockets=0 "*) ;;
*) bad "clean tree: $line";;
esac

R="$T/removable"; mkdir -p "$R/build" "$R/backup"; echo x >"$R/build/stale.png"; touch -t 202001010000 "$R/build/stale.png"
line=$(run "$R" --with-apply-check); rc=$?
case "$line" in "KEEP-ONE verdict=fail "*" over=0 apply_check=ok") ;; *) bad "removable candidate: $line";; esac
[ $rc = 1 ] || bad "removable candidate: rc=$rc"
plain=$(run "$R")
[ "$plain apply_check=ok" = "$line" ] || bad "without the flag: $plain"
run "$R" --apply-check >/dev/null || bad "--apply-check disagrees with apply_check=ok"
[ -f "$R/build/stale.png" ] || bad "the check deleted a file"

R="$T/refused"; mkdir -p "$R/build" "$R/backup"; echo x >"$T/outside"; ln -s "$T/outside" "$R/build/link.png"
touch -h -t 202001010000 "$R/build/link.png"
line=$(run "$R" --with-apply-check)
case "$line" in "KEEP-ONE verdict=fail "*" apply_check=refused") ;; *) bad "refused candidate: $line";; esac
run "$R" --apply-check >/dev/null; [ $? = 4 ] || bad "--apply-check disagrees with apply_check=refused"
[ -L "$R/build/link.png" ] && [ -f "$T/outside" ] || bad "the check deleted a file"

# --- 3. the machine
R="$T/machine"; mkdir -p "$R/build" "$R/backup"; echo x >"$R/build/stale.png"; touch -t 202001010000 "$R/build/stale.png"
line=$(KEEPONE_LIVE_PROCS=sh run "$R" --apply); rc=$?
case "$line" in "KEEP-ONE apply skipped: live process sh") ;; *) bad "live process: $line";; esac
[ $rc = 3 ] && [ -f "$R/build/stale.png" ] || bad "live process: rc=$rc"
sh -c 'exit 0' & dead=$!; wait $dead
S="darling-mldr-$dead-5"
line=$(
	cd "$D" || exit 1
	rm -f "$S"
	KEEPONE_SOCKETS=.; export KEEPONE_SOCKETS
	python3 -c 'import socket,sys; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).bind(sys.argv[1])' "$S" || exit 1
	touch -t 202001010000 "$S" || exit 1
	run "$T/clean"
)
case "$line" in "KEEP-ONE verdict=fail "*" stale_sockets=1 "*) ;; *) bad "stale socket: $line";; esac
line=$(run "$R" --apply); rc=$?
[ $rc = 0 ] && [ ! -e "$R/build/stale.png" ] && [ -S "$D/$S" ] || bad "apply: rc=$rc $line"

# --- 4. a socket directory list scans both directories ---
D1="$T/sock1"; D2="$T/sock2"; mkdir -p "$D1" "$D2"
sh -c 'exit 0' & d4pid=$!; wait $d4pid
S4A="darling-mldr-$d4pid-5"; S4B="darling-mldr-$d4pid-6"
( cd "$D1" && python3 -c 'import socket,sys; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).bind(sys.argv[1])' "$S4A" ) || bad "bind $S4A"
( cd "$D2" && python3 -c 'import socket,sys; socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM).bind(sys.argv[1])' "$S4B" ) || bad "bind $S4B"
touch -t 202001010000 "$D1/$S4A" "$D2/$S4B" || bad "age two-dir sockets"
line=$(KEEPONE_ROOT="$T/clean" KEEPONE_SOCKETS="$D1 $D2" sh "$D/keep-one-check.sh" 2>/dev/null)
case "$line" in *" stale_sockets=2 "*) ;; *) bad "two-dir list should see both stale sockets: $line";; esac
out=$(KEEPONE_ROOT="$T/clean" KEEPONE_SOCKETS="$D1 $D2" sh "$D/keep-one-check.sh" --clean-sockets 2>&1); rc=$?
[ $rc = 0 ] || bad "two-dir clean-sockets rc=$rc $out"
[ "$out" = "KEEP-ONE sockets removed=2 kept_live=0" ] || bad "two-dir clean-sockets out=$out"
[ ! -e "$D1/$S4A" ] && [ ! -e "$D2/$S4B" ] || bad "two-dir clean-sockets left a socket"

echo "KEEPONE-CLASSIFY-TEST $v"
[ $v = pass ]
