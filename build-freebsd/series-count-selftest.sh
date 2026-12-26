#!/bin/sh
# series-count-selftest.sh - valid must never exceed N: prefix collisions and the batch summary log
# are not runs; fwdmiss counts the unique OBJC-FWD-MISS selectors of the runs only.
# Verdict: SERIES-COUNT-SELFTEST pass|FAIL ...
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/series-count.sh"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
. "$HERE/keep-one-sandbox.sh"; keepone_sandbox "$T"
for f in fix3 fix31 fix32 fix33 fix34 fix35 fix36 fix37 fix38 fix39 fix310; do
	printf 'GUEST-EXEC\nWRAPPER_RC=139\nWRAPPER_DURATION=5\n' > "$T/chrome-sr-$f.log"
done
# two runs with misses (one selector repeated in both, one log line with a prefix), and a miss in the batch summary log
printf 'OBJC-FWD-MISS -[NSColor foo]\nOBJC-FWD-MISS +[NSImage bar:baz:]\n' >> "$T/chrome-sr-fix31.log"
printf '[x] OBJC-FWD-MISS -[NSColor foo]\nOBJC-FWD-MISS -[NSColor foo]\nOBJC-FWD-MISS -[NSView qux]\n' >> "$T/chrome-sr-fix32.log"
printf 'OBJC-FWD-MISS -[NSOnlyInSummary x]\n' >> "$T/chrome-sr-fix3.log"
old=0; for L in "$T"/chrome-sr-fix3*.log; do grep -aq GUEST-EXEC "$L" && old=$((old+1)); done
series_count "$T" fix3 10
if [ "$valid" -eq 10 ] && [ "$old" -eq 11 ] && [ "$fwdmiss" -eq 3 ] && ! printf '%s\n' "$fwdlist" | grep -q OnlyInSummary \
	&& printf '%s\n' "$fwdlist" | grep -qx '+\[NSImage bar:baz:\]'; then
	echo "SERIES-COUNT-SELFTEST pass N=10 valid=$valid fwdmiss=$fwdmiss (old glob counted $old)"
else
	echo "SERIES-COUNT-SELFTEST FAIL N=10 valid=$valid old=$old fwdmiss=$fwdmiss"; exit 1
fi
# window count: the textual count over get_tree JSON includes a floating node (modal panel) next to a tiled one (same expression as chrome-sr-batch.sh)
TREE_J="{\"nodes\":[{\"type\":\"workspace\",\"nodes\":[{\"type\":\"con\",\"shell\":\"xdg_shell\",\"nodes\":[],\"floating_nodes\":[]}],\"floating_nodes\":[{\"type\":\"floating_con\",\"shell\":\"xdg_shell\",\"nodes\":[],\"floating_nodes\":[]}]}]}"
fw=$(printf "%s\n" "$TREE_J" | tr "," "\n" | grep -c "\"shell\"")
if [ "$fw" -eq 2 ]; then echo "WINDOW-COUNT-SELFTEST pass tiled+floating=$fw"; else echo "WINDOW-COUNT-SELFTEST FAIL got=$fw want=2"; exit 1; fi
# invalid runs (RUN-INVALID, e.g. sway-down) are not counted, and a retry beyond N still is
T2=$(mktemp -d); trap 'rm -rf "$T" "$T2"' EXIT
for i in 1 2 3 4; do printf 'GUEST-EXEC\nWRAPPER_RC=139\nWRAPPER_DURATION=5\n' > "$T2/chrome-sr-iv$i.log"; done
printf 'RUN-INVALID reason=sway-down\n' >> "$T2/chrome-sr-iv2.log"
printf 'WRAPPER_RC=1\n' > "$T2/chrome-sr-iv5.log"
series_count "$T2" iv 3
if [ "$valid" -eq 3 ]; then echo "SERIES-INVALID-SELFTEST pass N=3 valid=$valid (run 2 RUN-INVALID skipped, retry run 4 counted)"; else echo "SERIES-INVALID-SELFTEST FAIL valid=$valid want=3"; exit 1; fi
# durable summary file: SERIES line plus per-run table
SERIES_SUMMARY_DIR="$T2/sum" series_summary_write "$T2" iv 3 "SERIES iv N=3 valid=$valid"
F=$T2/sum/iv.txt
if grep -q '^SERIES iv N=3 valid=3' "$F" && grep -q '^run 2 invalid:sway-down rc=139' "$F" && grep -q '^run 5 noexec rc=1' "$F" && grep -q '^run 4 valid rc=139 dur=5' "$F"; then
	echo "SERIES-SUMMARY-SELFTEST pass file=<dir>/iv.txt lines=$(wc -l < "$F")"
else echo "SERIES-SUMMARY-SELFTEST FAIL"; cat "$F"; exit 1; fi
# CHROME_APP pointing nowhere: SERIES-ABORT reason=chrome-app, exit 1, summary file written (no Chrome run, no lock needed)
out=$(DARLING_LOCK_HELD=1 DARLING_SRC_DIR="$HERE/.." DARLING_BUILD_DIR="$T2" CHROME_APP=/nonexistent/x.app SERIES_SUMMARY_DIR="$T2/sum2" sh "$HERE/chrome-series.sh" abortp 1 2>&1); rc=$?
if [ $rc -eq 1 ] && printf '%s\n' "$out" | grep -q 'SERIES-ABORT reason=chrome-app' && grep -q 'SERIES-ABORT reason=chrome-app' "$T2/sum2/abortp.txt"; then
	echo "SERIES-ABORT-SELFTEST pass rc=$rc reason=chrome-app summary written"
else echo "SERIES-ABORT-SELFTEST FAIL rc=$rc out=$out"; exit 1; fi
# CHROME_GPU_ARGS in chrome-sr-batch.sh: unset keeps --disable-gpu, set and empty drops it, a value replaces it
gpu_args() (
	unset CHROME_GPU_ARGS; CHROME_EXTRA_ARGS=--extra
	[ $# -eq 0 ] || CHROME_GPU_ARGS=$1
	eval "$(sed -n '/START_CHROME_ARGS/,/END_CHROME_ARGS/p' "$HERE/chrome-sr-batch.sh")"
	printf '%s\n' $CHROME_ARGS | tr '\n' ' '
)
ga_unset=$(gpu_args); ga_empty=$(gpu_args ''); ga_set=$(gpu_args '--use-angle=swiftshader')
ga_ok=1
case " $ga_unset" in *" --disable-gpu "*" --extra file://"*) ;; *) ga_ok=0;; esac
case " $ga_empty" in *disable-gpu*) ga_ok=0;; *" --user-data-dir=/wlprofile --no-first-run "*" --extra file://"*) ;; *) ga_ok=0;; esac
case " $ga_set" in *disable-gpu*) ga_ok=0;; *" --use-angle=swiftshader --no-first-run "*) ;; *) ga_ok=0;; esac
if [ "$ga_ok" = 1 ]; then echo "SERIES-GPU-ARGS-SELFTEST pass unset=disable-gpu empty=none set=replaced"
else echo "SERIES-GPU-ARGS-SELFTEST FAIL unset=$ga_unset empty=$ga_empty set=$ga_set"; exit 1; fi
# a run's log in whatever form it has when it is counted: compressed by the series (.xz), rotated by a later run (.gz);
# a run without an exit status is counted and named as cut off
T3=$(mktemp -d); trap 'rm -rf "$T" "$T2" "$T3"' EXIT
printf 'GUEST-EXEC\nOBJC-FWD-MISS -[NSColor zed]\nWRAPPER_RC=124\nWRAPPER_DURATION=30s TIMEOUT=30s\n' >"$T3/chrome-sr-z1.log"
xz "$T3/chrome-sr-z1.log"
printf 'GUEST-EXEC\nSNAP windows=1 png=x\nWRAPPER_RC=139\nWRAPPER_DURATION=5s TIMEOUT=30s\n' | gzip -c >"$T3/chrome-sr-z2.log.20250101000000.gz"
printf 'GUEST-EXEC\n' >"$T3/chrome-sr-z3.log"
series_cut_mark "$T3" z 3 series-run-timeout; series_cut_mark "$T3" z 3 series-signal
series_count "$T3" z 3
SERIES_SUMMARY_DIR="$T3/sum" series_summary_write "$T3" z 3 "SERIES z N=3"
F=$T3/sum/z.txt
if [ "$valid" -eq 3 ] && [ "$surv" -eq 1 ] && [ "$wins" -eq 1 ] && [ "$fwdmiss" -eq 1 ] && [ "$timedout" = " 1" ] \
	&& [ "$cut" -eq 1 ] && [ "$cutlist" = " z3:series-run-timeout" ] && [ "$(grep -c '^RUN-CUT ' "$T3/chrome-sr-z3.log")" = 1 ] \
	&& grep -q '^run 1 valid rc=124 dur=30$' "$F" && grep -q '^run 2 valid rc=139 dur=5$' "$F" \
	&& grep -q '^run 3 valid rc= dur= cut:series-run-timeout$' "$F"; then
	echo "SERIES-LOG-FORMS-SELFTEST pass xz, rotated gz and cut run counted valid=$valid cut=$cut"
else echo "SERIES-LOG-FORMS-SELFTEST FAIL valid=$valid surv=$surv wins=$wins timedout=$timedout cut=$cut list=$cutlist"; cat "$F"; exit 1; fi
# the window diagnosis reads a run's log in the same forms
for i in 1 2; do
	out=$(DARLING_BUILD_DIR="$T3" DARLING_OVERLAY="$T3" DARLING_SRC_DIR="$HERE/.." sh "$HERE/nowindow-diag.sh" analyze "$T3/chrome-sr-z$i.log" 2>&1)
	case $out in *"NOWINDOW-DIAG "*) ;; *) echo "SERIES-DIAG-FORMS-SELFTEST FAIL run=$i out=$out"; exit 1;; esac
done
echo "SERIES-DIAG-FORMS-SELFTEST pass xz and rotated gz read"
# the wrapper's log rotation leaves the logs of the running series alone: its own output goes to one, the count reads them
T4=$(mktemp -d); trap 'rm -rf "$T" "$T2" "$T3" "$T4"' EXIT
for f in z1 z2-runwrap old1; do echo x >"$T4/chrome-sr-$f.log"; done
( DARLING_BUILD_DIR="$T4" CHROME_LOG_PREFIX=chrome-sr CHROME_SR_SERIES=z LOG="$T4/chrome-sr-z2.log"
  eval "$(sed -n '/^# START_LOG_ROTATE/,/^# END_LOG_ROTATE/p' "$HERE/chrome-wl-run.sh")" )
if [ -f "$T4/chrome-sr-z1.log" ] && [ -f "$T4/chrome-sr-z2-runwrap.log" ] && [ ! -f "$T4/chrome-sr-old1.log" ] \
	&& ls "$T4"/chrome-sr-old1.log.*.gz >/dev/null 2>&1; then
	echo "SERIES-ROTATE-SELFTEST pass running series kept, earlier one compressed"
else echo "SERIES-ROTATE-SELFTEST FAIL $(ls "$T4" | tr '\n' ' ')"; exit 1; fi
