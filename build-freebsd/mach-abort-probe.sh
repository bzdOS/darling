#!/bin/sh
# mach-abort-probe.sh LOG - append the MACH-ABORT-PROBE block for the first
# guest abort (mldr KILL-AUDIT sig=6) of a chrome-wl run log. The abort
# moment itself is already in the log: the guest's libsystem_kernel
# ___simple_abort raw-writes the reason to fd 2 (ABORT-MARKER lines, they do
# not depend on the RPC being alive, unlike the old ___simple_printf-to-fd-1
# notes that family D runs lost at the abort) and mldr's kill trap prints
# KILL-AUDIT/KILL-STACK unconditionally. This script adds what neither side
# can print at that moment: the decoded kill-chain (decode-crash.py resolves
# the KILL-STACK frames against the log's own dyld: Mapping lines, so the run
# needs DYLD_PRINT_SEGMENTS=1), the migprobe recv-fail recency window (the
# [migprobe] lines come from darlingserver, a different process the guest
# cannot see -- their tie to the abort is a log-line window, stated as such,
# not a causal claim), and the ABORT-TRACE/ABORT-STR lines a run with
# MLDR_ABORT_TRACE=1 printed.
# Usage: DARLING_SRC_DIR=... DARLING_OVERLAY=... sh build-freebsd/mach-abort-probe.sh LOG
# Appends the block to LOG and prints it. Exit 0: block written; 1: the log
# has no KILL-AUDIT sig=6 abort (nothing to probe); 2: usage/IO error.
set -u
L="${1:?usage: mach-abort-probe.sh LOG}"
SRC="${DARLING_SRC_DIR:?set DARLING_SRC_DIR}"
OV="${DARLING_OVERLAY:?set DARLING_OVERLAY}"
[ -r "$L" ] || { echo "mach-abort-probe: unreadable log $L" >&2; exit 2; }

# First abort: line number + the KILL-AUDIT line itself. sig=6 only: other
# KILL-AUDIT lines (e.g. the wrapper's timeout kill, sig=15/9) are not family D.
N=$(grep -n 'KILL-AUDIT' "$L" | awk -F: '$0 ~ /sig=6/ {print $1; exit}')
[ -n "$N" ] || { echo "mach-abort-probe: no KILL-AUDIT sig=6 in $L (no abort to probe)"; exit 1; }
KA=$(sed -n "${N}p" "$L")

# Reason lines the guest raw-wrote just before the kill: ABORT-MARKER (note
# from ___simple_abort/__simple_abort_note) and the transport-degraded line
# (mach traps no longer abort, but when they did -- and for psynch, which
# still does -- the reason is one of these). Window 80 lines: the notes are
# written immediately before the kill, but the log interleaves two FIFO
# readers, so the line can land a few lines around KILL-AUDIT, not adjacent.
LO=$((N - 80)); [ "$LO" -lt 1 ] && LO=1
REASON=$(sed -n "${LO},${N}p" "$L" | awk -v lo="$LO" '/ABORT-MARKER:|failed \(internally\)/ {printf "  L%d %s\n", NR + lo - 1, $0}')

# migprobe recv-fail window before the abort (server-side lines; see header).
WLO=$((N - 400)); [ "$WLO" -lt 1 ] && WLO=1
MIG=$(sed -n "${WLO},${N}p" "$L" | awk -v lo="$WLO" '/\[migprobe\] recv-fail/ {n++; last=NR + lo - 1; line=$0}
	END {if (n) {printf "  window=L%d..L%d count=%d last=L%d %s\n", lo, lo + NR - 1, n, last, line}
	     else printf "  window=L%d..L%d count=0 (no [migprobe] recv-fail line in the window)\n", lo, lo + NR - 1}')
MIGTOT=$(grep -c '\[migprobe\] recv-fail' "$L" || true)

# ABORT-TRACE lines (only present with MLDR_ABORT_TRACE=1 in the run).
ATR=$(sed -n "${LO},${N}p" "$L" | awk -v lo="$LO" '/^ABORT-(TRACE|FRAME|STR|REG)/ {printf "  L%d %s\n", NR + lo - 1, $0}')

# Wrapper verdict lines (end of the run; a timeout rc=124 means the abort did
# not take the whole run down and says nothing about the family D window).
WRAP=$(grep -E '^WRAPPER_(RC|DURATION)=' "$L" | sed 's/^/  /')

# Decoded kill-chain: decode-crash.py reads the KILL-STACK and the dyld:
# Mapping lines from the same log. 2>err: keep its stderr in the block too --
# a decode that failed is a result, not a gap.
DEC=$(python3 "$SRC/build-freebsd/decode-crash.py" "$L" "$OV" "$SRC/tests" 2>&1)
DECST=$?

BLK=$(cat <<EOF
MACH-ABORT-PROBE BEGIN (first abort; appended post-run by mach-abort-probe.sh)
log $L
abort L$N $KA
reason (guest raw-write, fd 2, see header):
${REASON:-  none in L${LO}..L${N} -- aborting module printed nothing (or an old dylib: ___simple_printf to fd 1, which family D runs lost)}
migprobe recv-fail before abort (server-side lines, window is a log-line tie, not causal):
$MIG
  whole-log recv-fail total=$MIGTOT
abort-trace (needs MLDR_ABORT_TRACE=1 in the run):
${ATR:-  none (run without MLDR_ABORT_TRACE)}
wrapper:
${WRAP:-  no WRAPPER_ lines}
decode-crash.py exit=$DECST
$(printf '%s\n' "$DEC" | sed 's/^/  /')
MACH-ABORT-PROBE END
EOF
)
printf '%s\n' "$BLK" >> "$L" || exit 2
printf '%s\n' "$BLK"
exit 0
