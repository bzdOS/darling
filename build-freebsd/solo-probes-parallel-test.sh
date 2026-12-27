#!/bin/sh
# solo-probes-parallel-test.sh - host check of the solo-probe parallel queue.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TMP="$(mktemp -d -t solo-probes-parallel.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT INT TERM

sed -n '/START_SOLO_HELPER/,/END_SOLO_HELPER/p' "$HERE/solo-probes-parallel.sh" \
    | grep -v 'START_SOLO_HELPER\|END_SOLO_HELPER' > "$TMP/helper.sh"

gate_tmpdir() { echo "$TMP"; }
orphan_begin() { :; }
orphan_end() { :; }
FAILS=0
stage_fail() { FAILS=$((FAILS + 1)); echo "STAGECHK FAIL $*"; }

VERDICTS='FORK-VERDICT pass n=3 bad=0 []
FONT-RESOLVE-VERDICT pass ct=nonnil nsfont=nonnil img=CoreTextExtras.dylib extras-loaded=1
PTATTACH pass calls=1600 fail=0
PSYNCH-RING pass expected=100 got=800 psynch=802/0 park=2585/0 susp=0/0
RWLABEL pass
CATX-KVC-PROOF sel=setValue:forKey: throws=n confirmed=n
FONT-FAMILIES-VERDICT pass threw=n count=1 imp=Wayland
IMAGEIO-DECODE pass w=4 h=3 want=4x3 count=1 garbage=null nsimage=1
IMGREP-NULL pass rc=0 canInit=0
IMAGEIO-PAK pass images=5
IMAGEIO-PREMULT pass semi=7163 bad=0
LAYER-DRAW-VERDICT pass green=835840 red=8000'

printf '%s\n' "$VERDICTS" > "$TMP/verdicts.txt"
cat > "$TMP/driver.sh" <<DRIVER
. "$TMP/helper.sh"
gate_tmpdir() { echo "$TMP"; }
orphan_begin() { :; }
orphan_end() { :; }
FAILS=0
stage_fail() { FAILS=\$((FAILS + 1)); echo "STAGECHK FAIL \$*"; }
VERDICTS=\$(cat "$TMP/verdicts.txt")
# The first probe ends only after it has seen the last one running: a wall clock compared under load proves nothing.
meet() { # verdict-name
    case "\$1" in
        LAYER-DRAW-VERDICT) : > "\$MEET.last" ;;
        FORK-VERDICT) [ "\$STAGE_GATE_SOLO_PARALLEL" = 1 ] || return 0
            _n=0; while [ ! -e "\$MEET.last" ] && [ "\$_n" -lt "\$MEET_TRIES" ]; do sleep 0.1; _n=\$((_n + 1)); done
            [ ! -e "\$MEET.last" ] || : > "\$MEET.overlap" ;;
    esac
}
fake_probe() { meet "\$1"; printf '%s\n' "\$VERDICTS" | grep -aF "\$1"; }
bad_probe() { meet "\$1"; echo "NOTHING"; }
solo_parallel_begin
solo_parallel_launch FORK "fake_probe FORK-VERDICT"
solo_parallel_launch FONT-RESOLVE "fake_probe FONT-RESOLVE-VERDICT"
solo_parallel_launch PTATTACH "fake_probe PTATTACH pass"
solo_parallel_launch PSYNCH-RING "fake_probe PSYNCH-RING pass"
solo_parallel_launch CATX-KVC "fake_probe CATX-KVC-PROOF"
solo_parallel_launch FONT-FAMILIES "fake_probe FONT-FAMILIES-VERDICT"
solo_parallel_launch IMAGEIO "fake_probe IMAGEIO-; fake_probe IMGREP-NULL"
solo_parallel_launch LAYER-DRAW "\$LAYER_CMD LAYER-DRAW-VERDICT"
solo_parallel_finish FORK
echo "GUEST-CONTRACTS-VERDICT pass ok=164 full-only=5"
solo_parallel_finish FONT-RESOLVE
solo_parallel_finish PTATTACH
solo_parallel_finish PSYNCH-RING
solo_parallel_finish CATX-KVC
solo_parallel_finish FONT-FAMILIES
solo_parallel_finish IMAGEIO
solo_parallel_finish LAYER-DRAW
echo "SOLO-FAILS=\$FAILS"
DRIVER

run_mode() { # mode [bad-name]
    _mode=$1; _bad=${2:-}
    LAYER_CMD=fake_probe
    [ -z "$_bad" ] || LAYER_CMD=bad_probe
    STAGE_GATE_SOLO_PARALLEL=$_mode STAGE_GATE_KEEP_STAGED=1 LAYER_CMD="$LAYER_CMD" \
        MEET="$TMP/meet-$_mode$_bad" MEET_TRIES="${MEET_TRIES:-600}" \
        sh "$TMP/driver.sh" > "$TMP/$_mode$([ -n "$_bad" ] && echo -bad).out"
}
run_mode 0
run_mode 1
run_mode 1 bad

grep -v '^SOLO-FAILS=' "$TMP/0.out" > "$TMP/0.verdicts"
grep -v '^SOLO-FAILS=' "$TMP/1.out" > "$TMP/1.verdicts"
if cmp -s "$TMP/0.verdicts" "$TMP/1.verdicts"; then echo "SOLO-PARALLEL-OK verdicts-identical"; else echo "SOLO-PARALLEL-FAIL verdicts-differ"; diff -u "$TMP/0.verdicts" "$TMP/1.verdicts" || true; exit 1; fi
grep -q '^FORK-VERDICT pass' "$TMP/1.out" && grep -q '^LAYER-DRAW-VERDICT pass' "$TMP/1.out" || { echo "SOLO-PARALLEL-FAIL missing-verdict"; exit 1; }
grep -q '^SOLO-FAILS=0$' "$TMP/0.out" && grep -q '^SOLO-FAILS=0$' "$TMP/1.out" || { echo "SOLO-PARALLEL-FAIL unexpected-fail"; exit 1; }
grep -q 'STAGECHK FAIL layer-draw=FAIL' "$TMP/1-bad.out" && grep -q '^SOLO-FAILS=1$' "$TMP/1-bad.out" || { echo "SOLO-PARALLEL-FAIL guard-not-red"; exit 1; }
[ -e "$TMP/meet-1.overlap" ] || { echo "SOLO-PARALLEL-FAIL no-overlap: the first probe never saw the last one running"; exit 1; }
echo "SOLO-PARALLEL-OK probes-overlap"

# P1: a red the background command left in its own log stays red in the parent.
cat > "$TMP/orphan.sh" <<ORPHAN
. "$TMP/helper.sh"
gate_tmpdir() { echo "$TMP"; }
FAILS=0
stage_fail() { FAILS=\$((FAILS + 1)); echo "STAGECHK FAIL \$*"; }
orphan_begin() { :; }
orphan_end() { echo "PROBE-ORPHAN FAIL \$1 pids=999(still alive after the probe)"; echo "STAGECHK FAIL \$(echo "\$1" | tr A-Z a-z)=orphan"; stage_fail; }
probe() { echo "FORK-VERDICT pass"; orphan_end FORK; }
solo_parallel_begin
solo_parallel_launch FORK "probe"
solo_parallel_finish FORK
echo "SOLO-FAILS=\$FAILS"
ORPHAN
STAGE_GATE_SOLO_PARALLEL=0 STAGE_GATE_KEEP_STAGED=1 sh "$TMP/orphan.sh" > "$TMP/orphan-serial.out"
STAGE_GATE_SOLO_PARALLEL=1 STAGE_GATE_KEEP_STAGED=1 sh "$TMP/orphan.sh" > "$TMP/orphan-parallel.out"
grep -q '^SOLO-FAILS=1$' "$TMP/orphan-serial.out" || { echo "SOLO-PARALLEL-FAIL orphan-serial-not-red"; exit 1; }
grep -q '^SOLO-FAILS=1$' "$TMP/orphan-parallel.out" || { echo "SOLO-PARALLEL-FAIL orphan-parallel-lost-red"; exit 1; }
grep -q '^PROBE-ORPHAN FAIL FORK pids=999' "$TMP/orphan-parallel.out" || { echo "SOLO-PARALLEL-FAIL orphan-reason-lost"; exit 1; }
grep -q '^STAGECHK FAIL fork=orphan' "$TMP/orphan-parallel.out" || { echo "SOLO-PARALLEL-FAIL orphan-verdict-lost"; exit 1; }
echo "SOLO-PARALLEL-OK orphan-red-kept serial=1 parallel=1"

# A probe that ends while another one still holds its guest is not blamed for it; what outlives the whole group is.
sed -n '/^# START_GATE_ORPHANS/,/^# END_GATE_ORPHANS/p' "$HERE/stage-gate.sh" > "$TMP/orphans.sh"
grep -q '^orphan_check()' "$TMP/orphans.sh" || { echo "SOLO-PARALLEL-FAIL no-orphan-block"; exit 1; }
cat > "$TMP/overlap.sh" <<OVERLAP
_GSD="$TMP"
. "$TMP/orphans.sh"
. "$TMP/helper.sh"
FAILS=0
stage_fail() { FAILS=\$((FAILS + 1)); }
row() { echo "\$1 1 Sun Dec 27 01:00:00 2026 \$2 \$2 arg"; }
fake_ps() { row \$\$ sh; cat "$TMP/guests" 2>/dev/null; }
STAGE_GATE_PS_CMD=fake_ps
STAGE_GATE_ORPHAN_WAIT=0
rm -f "$TMP/guests"
short() { orphan_begin; while [ ! -s "$TMP/guests" ]; do sleep 0.05; done; echo "FORK-VERDICT pass"; orphan_end FORK; }
long() { orphan_begin; row 777 launch-dynamic > "$TMP/guests"; sleep 0.5; [ "\$KEEP" = 1 ] || rm -f "$TMP/guests"; echo "LAYER-DRAW-VERDICT pass"; }
solo_parallel_begin
solo_parallel_launch FORK short
solo_parallel_launch LAYER-DRAW long
solo_parallel_finish FORK
solo_parallel_finish LAYER-DRAW
solo_parallel_end
echo "SOLO-FAILS=\$FAILS"
OVERLAP
KEEP=0 STAGE_GATE_SOLO_PARALLEL=1 STAGE_GATE_KEEP_STAGED=1 sh "$TMP/overlap.sh" > "$TMP/overlap.out" 2>&1
KEEP=1 STAGE_GATE_SOLO_PARALLEL=1 STAGE_GATE_KEEP_STAGED=1 sh "$TMP/overlap.sh" > "$TMP/overlap-kept.out" 2>&1
grep -q '^SOLO-FAILS=0$' "$TMP/overlap.out" || { echo "SOLO-PARALLEL-FAIL neighbour-blamed"; cat "$TMP/overlap.out"; exit 1; }
grep -q '^PROBE-ORPHAN FAIL PARALLEL-PROBES pids=777 ' "$TMP/overlap-kept.out" && grep -q '^PROBE-ORPHAN-PS 777 ' "$TMP/overlap-kept.out" \
    && grep -q '^STAGECHK FAIL parallel-probes=orphan' "$TMP/overlap-kept.out" && grep -q '^SOLO-FAILS=1$' "$TMP/overlap-kept.out" \
    || { echo "SOLO-PARALLEL-FAIL leftover-not-red"; cat "$TMP/overlap-kept.out"; exit 1; }
echo "SOLO-PARALLEL-OK overlap neighbour=not-blamed leftover=red"
echo "SOLO-PARALLEL-TEST pass cases=10"
