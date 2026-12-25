#!/bin/sh
# gate-host-side-test.sh - the host-only parts of stage-gate.sh keep their conditions while they cost less; no guest.
#  1. the host checks run side by side, print in the order of the list, and every way of not passing is a FAIL.
#  2. NOKILL and STAGED-DRIFT in one pass answer like the file-by-file loops they stand for.
# Prints one line: GATE-HOST-SIDE-TEST pass|fail      exit 0 on pass.
D=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/gate-host.XXXXXX") || { echo "GATE-HOST-SIDE-TEST fail mktemp"; exit 1; }
trap 'rm -rf "$T"' EXIT
v=pass; bad() { v=fail; echo "  $*"; }
for p in SERVER_HOST_CHECKS NOKILL STAGED_DRIFT; do
	sed -n "/^# START_$p\$/,/^# END_$p\$/p" "$D/stage-gate.sh" >"$T/$p.sh"
	[ -s "$T/$p.sh" ] || bad "no section $p"
done

# --- 1. host checks: stand-ins for every "NAME script" pair of the section, that pass only when all are running at once
WANTED="RPC-REPLY SHARED-MEMORY SEND-QUEUE EVENT-LOOP USER-DIRS BUILD-INPUTS CPU-TIMES TREE-OWNER FIXED-TMP-NAMES MEDIA-WORDS CSOPS-SIGNATURE QUIET-START ABSTRACT-METHODS FRAMEWORK-RESOURCES SELFTESTS"
sed -n '/^host_checks "/,$p' "$T/SERVER_HOST_CHECKS.sh" | grep -v '^#' | grep -oE '"[A-Z-]+ [^" ]+"' | tr -d '"' >"$T/pairs"
NAMES=$(cut -d' ' -f1 "$T/pairs" | tr '\n' ' ')
[ "${NAMES% }" = "$WANTED" ] || bad "the gate runs the host checks: ${NAMES}, wanted: $WANTED"
COUNT=$(wc -l <"$T/pairs" | tr -d ' ')
mkdir -p "$T/tmp"
stand_in() { # script name seconds-after-the-meeting
	cat >"$T/h/$1" <<STUB
touch "$T/met/$2"
n=0
while [ \$(ls "$T/met" | wc -l) -lt $COUNT ]; do n=\$((n+1)); [ \$n -gt 100 ] && { echo "$2 ran alone"; exit 7; }; sleep 0.1; done
sleep $3
echo "output of $2"
[ -f "$T/how/$2" ] && . "$T/how/$2"
exit 0
STUB
}
while read -r name script; do
	mkdir -p "$(dirname "$T/h/$script")"
	case $name in RPC-REPLY) late=0.5 ;; SHARED-MEMORY) late=0.3 ;; SEND-QUEUE) late=0.2 ;; EVENT-LOOP) late=0.1 ;; *) late=0 ;; esac
	stand_in "$script" "$name" "$late"
done <"$T/pairs"
checks() { # -> $T/out, stage_fail calls counted in it
	rm -rf "$T/met"; mkdir -p "$T/met" "$T/how"
	(
		HERE="$T/h"; SRCD="$T"; TMPDIR="$T/tmp"; export TMPDIR
		stage_fail() { echo STAGE-FAIL; }
		# a background process of the gate's own shell: the host checks must not wait for it
		[ -z "$OTHER" ] || { sleep 600 </dev/null >/dev/null 2>&1 & other=$!; }
		. "$T/SERVER_HOST_CHECKS.sh"
		if [ -n "$OTHER" ]; then
			kill -0 "$other" 2>/dev/null || echo waited >"$T/waited"
			kill "$other" 2>/dev/null
		fi
	) >"$T/out" 2>&1
	rm -rf "$T/how"
}
for name in $WANTED; do echo "$name pass"; done >"$T/want"
checks
cmp -s "$T/want" "$T/out" || bad "all pass: $(tr '\n' '|' <"$T/out")"

mkdir -p "$T/how"
echo 'exit 3' >"$T/how/SHARED-MEMORY"		# a failing check
echo 'kill -9 $$' >"$T/how/SEND-QUEUE"		# a killed one
echo 'kill -9 $PPID' >"$T/how/EVENT-LOOP"	# one that leaves no status
checks
for name in $WANTED; do
	case $name in SHARED-MEMORY) rc=3 ;; SEND-QUEUE) rc=137 ;; EVENT-LOOP) rc=none ;; *) echo "$name pass"; continue ;; esac
	printf '%s\n' "$name FAIL rc=$rc" "output of $name" "STAGECHK FAIL $(echo "$name" | tr A-Z a-z)=FAIL"
done >"$T/want"
echo STAGE-FAIL >>"$T/want"
# the shell may report the killed process on stderr: compare the lines of the contract only
grep -E "^($(echo "$WANTED" | tr ' ' '|')|STAGECHK|STAGE-FAIL|output of)" "$T/out" >"$T/got"
cmp -s "$T/want" "$T/got" || bad "failures: $(tr '\n' '|' <"$T/out")"
[ -z "$(ls "$T/tmp")" ] || bad "the host checks left files: $(ls "$T/tmp")"

OTHER=1; checks; OTHER=
[ ! -e "$T/waited" ] || bad "waited for a process that is not a host check"

# --- 2. one pass against the loops it replaces
ref_nokill() { # dir -> "nk:names"
	nk=ok; nkf=""
	for f in "$1"/*.sh "$1"/probes/*.sh; do
		case "$(basename "$f")" in stage-gate.sh | gate-host-side-test.sh | '*.sh') continue ;; esac
		if sed 's/#.*//' "$f" 2>/dev/null | grep -Eq '(^|[^[:alnum:]_-])(pkill|killall)([^[:alnum:]_-]|$)'; then nk=FAIL; nkf="$nkf $(basename "$f")"; fi
	done
	echo "$nk:$nkf"
}
nokill() { ( NOKILL_DIR="$1"; HERE="$1"; . "$T/NOKILL.sh"; echo "$nk:$nkf" ) 2>/dev/null; }
mkdir -p "$T/k/bad/probes" "$T/k/clean/probes" "$T/k/empty"
echo 'echo ok # pkill in a comment' >"$T/k/clean/a.sh"
echo 'xpkill; pkill-helper; my_killall; killall_x; skill 1' >"$T/k/clean/near.sh"
echo 'pkill x' | tee "$T/k/clean/stage-gate.sh" >"$T/k/clean/gate-host-side-test.sh"
echo 'kill "$pid"' >"$T/k/clean/probes/p.sh"
cp "$T/k/clean"/*.sh "$T/k/bad/"
echo 'ps; pkill foo' >"$T/k/bad/b.sh"
printf 'true &&\n\tkillall -9 x' >"$T/k/bad/c d.sh"	# no newline at the end
printf 'pkill\n' >"$T/k/bad/e.sh"
echo '(pkill x)' >"$T/k/bad/z.sh"
echo 'sudo pkill -9 x' >"$T/k/bad/probes/p.sh"
for d in bad clean; do
	[ "$(nokill "$T/k/$d")" = "$(ref_nokill "$T/k/$d")" ] || bad "nokill $d: $(nokill "$T/k/$d") != $(ref_nokill "$T/k/$d")"
done
[ "$(ref_nokill "$T/k/bad")" = "FAIL: b.sh c d.sh e.sh z.sh p.sh" ] || bad "nokill reference: $(ref_nokill "$T/k/bad")"
ln -s "$T/nowhere" "$T/k/empty/gone.sh"
case "$(nokill "$T/k/empty")" in FAIL:*) ;; *) bad "a script that cannot be read passes nokill";; esac
[ "$(nokill "$D")" = "ok:" ] || bad "a script stops processes by name: $(nokill "$D")"

ref_drift() { # dir -> "n:names"
	sd=0; sdf=""
	for f in "$1"/build-*.sh; do
		[ -f "$f" ] || continue
		c=$(sed 's/#.*//' "$f" | awk 'BEGIN{n=split("pthread-staged/|${PTHREAD_STAGED}/|$PTHREAD_STAGED/",K,"|")} {for(i=1;i<=n;i++) if(index($0,K[i])>0 && $0 ~ /\.c([^[:alnum:]_]|$)/){c++; break}} END{print c+0}')
		[ "$c" -gt 0 ] && { sd=$((sd+c)); sdf="$sdf $(basename "$f")"; }
	done
	echo "$sd:$sdf"
}
drift() { ( HERE="$1"; . "$T/STAGED_DRIFT.sh"; echo "$sd:$sdf" ) 2>/dev/null; }
mkdir -p "$T/s/bad" "$T/s/clean"
echo '# cc -c pthread-staged/x.c' >"$T/s/clean/build-a.sh"
printf 'cc pthread-staged/x.cpp\nls pthread-staged/\ncc src/y.c\n' >"$T/s/clean/build-b.sh"
echo 'cc -c pthread-staged/x.c' >"$T/s/clean/other.sh"
cp "$T/s/clean"/*.sh "$T/s/bad/"
echo 'cc -c pthread-staged/x.c' >"$T/s/bad/build-c.sh"
printf 'cc ${PTHREAD_STAGED}/y.c $PTHREAD_STAGED/v.c -o y\ncc "$PTHREAD_STAGED/w.c"\ncp pthread-staged/a.c.orig .\n' >"$T/s/bad/build-d e.sh"
for d in bad clean; do
	[ "$(drift "$T/s/$d")" = "$(ref_drift "$T/s/$d")" ] || bad "staged-drift $d: $(drift "$T/s/$d") != $(ref_drift "$T/s/$d")"
done
[ "$(ref_drift "$T/s/bad")" = "4: build-c.sh build-d e.sh" ] || bad "staged-drift reference: $(ref_drift "$T/s/bad")"
mkdir -p "$T/s/gone"; ln -s "$T/nowhere" "$T/s/gone/build-g.sh"
case "$(drift "$T/s/gone")" in 0:*) bad "a script that cannot be read passes staged-drift";; esac

echo "GATE-HOST-SIDE-TEST $v"
[ $v = pass ]
