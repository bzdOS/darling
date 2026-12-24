#!/bin/sh
# mach-abort-probe.sh LOG - append the MACH-ABORT-PROBE block for the first
# abort-style death of a chrome-wl run log. Two kinds, in order of preference:
#  (1) a guest abort: mldr KILL-AUDIT sig=6 (the guest reached ___simple_abort
#      and its kill; family D). The abort moment is already in the log WHEN the
#      overlay dylib carries the abort-path instrumentation of
#      build-freebsd/patches/xnu-abort-*.patch: the guest's libsystem_kernel
#      ___simple_abort then raw-writes the reason to fd 2 (ABORT-MARKER lines --
#      they do not depend on the RPC being alive, unlike the old
#      ___simple_printf-to-fd-1 notes family D runs lost) and mldr's kill trap
#      prints KILL-AUDIT/KILL-STACK unconditionally. The darling trunk by
#      itself carries NONE of that instrumentation: the dylib must be rebuilt
#      from a tree whose patch series holds it (guest-images.sh --rebuild).
#      Without it the reason lines are absent and the block reports
#      "none" -- it does not imply trunk prints them.
#  (2) a ud2 abort death: mldr "FATAL signal 4" from a Darwin abort routine
#      (e.g. __os_unfair_lock_recursive_abort). These never call kill, so the
#      kill trap and MLDR_ABORT_TRACE cannot see them; the FATAL block +
#      guest-abort-symbolize.sh (fatal-stack frames, needs CHROME_APP) is the
#      only decode. Reported as "not family D" explicitly -- a run that dies
#      this way cannot reproduce family D, whatever else it proves.
# Both branches add what neither side can print at the moment: the decoded
# chain, and the Mach receives that failed in darlingserver. The server records
# them in its diagnostic ring (DSERVER_DIAG_RING), decoded beside the run log as
# <log>-diag-ring.log; the ring carries no tie to lines of the run log, so the
# block states the whole run and claims nothing about the moment of death.
# The run itself must have DYLD_PRINT_SEGMENTS=1 (dyld: Mapping lines feed the
# decoders) and, for kill-based deaths, MLDR_ABORT_TRACE=1. Env: DARLING_SRC_DIR,
# DARLING_OVERLAY required; CHROME_APP optional (enables
# guest-abort-symbolize.sh; without it the decode step notes it was skipped).
# Appends the block to LOG and prints it. Exit 0: block written; 1: no abort
# and no FATAL signal in the log (nothing to probe); 2: usage/IO error.
set -u
L="${1:?usage: mach-abort-probe.sh LOG}"
SRC="${DARLING_SRC_DIR:?set DARLING_SRC_DIR}"
OV="${DARLING_OVERLAY:?set DARLING_OVERLAY}"
[ -r "$L" ] || { echo "mach-abort-probe: unreadable log $L" >&2; exit 2; }

KIND=abort; N=$(grep -n 'KILL-AUDIT' "$L" | awk -F: '$0 ~ /sig=6/ {print $1; exit}')
if [ -z "$N" ]; then
	KIND=fatal
	N=$(grep -n 'FATAL signal' "$L" | head -1 | cut -d: -f1)
fi
[ -n "$N" ] || { echo "mach-abort-probe: no KILL-AUDIT sig=6 and no FATAL signal in $L (nothing to probe)"; exit 1; }
HDR=$(sed -n "${N}p" "$L")

# Reason lines the guest raw-wrote just before the death: ABORT-MARKER (note
# from ___simple_abort/__simple_abort_note) and the transport-degraded line
# (mach traps no longer abort, but when they did -- and for psynch, which
# still does -- the reason is one of these). Window 80 lines: the notes are
# written immediately before the kill, but the log interleaves two FIFO
# readers, so the line can land a few lines around KILL-AUDIT, not adjacent.
LO=$((N - 80)); [ "$LO" -lt 1 ] && LO=1
REASON=$(sed -n "${LO},${N}p" "$L" | awk -v lo="$LO" '/ABORT-MARKER:|failed \(internally\)/ {printf "  L%d %s\n", NR + lo - 1, $0}')

# Failed Mach receives of the whole run (server-side records; see header). A poll
# that found nothing (mr=0x10004003) is counted apart: it is most of them.
RING="${L%.log}-diag-ring.log"
if [ -r "$RING" ]; then
	MIG=$(awk '/\[migprobe\] recv-fail/ {all++; if ($0 ~ /mr=0x10004003 /) next; last[++n % 5] = $0}
		END {printf "  recv-fail total=%d empty-poll=%d other=%d\n", all, all - n, n
		     for (i = (n > 5 ? n - 4 : 1); i <= n; i++) print "  " last[i % 5]}' "$RING")
else
	MIG="  no decoded ring $RING: the run needs DSERVER_DIAG_RING set"
fi

# ABORT-TRACE lines (only present when the run had MLDR_ABORT_TRACE=1 and the
# death went through kill -- a ud2 death never reaches the kill trap).
ATR=$(sed -n "${LO},${N}p" "$L" | awk -v lo="$LO" '/^ABORT-(TRACE|FRAME|STR|REG)/ {printf "  L%d %s\n", NR + lo - 1, $0}')

# Wrapper verdict lines (end of the run; a timeout rc=124 means the death did
# not take the whole run down and says nothing about the death window).
WRAP=$(grep -E '^WRAPPER_(RC|DURATION)=' "$L" | sed 's/^/  /')

# Decodes. Branch (1): decode-crash.py resolves the KILL-STACK against the
# log's own dyld: Mapping lines. Branch (2): guest-abort-symbolize.sh resolves
# the FATAL stack (and annotates kill-based aborts too, so it runs in both
# branches when CHROME_APP is set). stderr is kept in the block: a decode that
# failed is a result, not a gap.
if [ "$KIND" = abort ]; then
	DEC=$(python3 "$SRC/build-freebsd/decode-crash.py" "$L" "$OV" "$SRC/tests" 2>&1)
	DECST=$?
else
	DEC="decode-crash.py skipped: death is a ud2 FATAL signal, not a kill/SIGABRT (no KILL-STACK to decode)"
	DECST=0
fi
if [ -n "${CHROME_APP:-}" ]; then
	GAS=$(CHROME_APP="$CHROME_APP" DARLING_OVERLAY="$OV" sh "$SRC/build-freebsd/guest-abort-symbolize.sh" "$L" 2>&1)
	GASST=$?
else
	GAS="guest-abort-symbolize.sh skipped: CHROME_APP not set"
	GASST=0
fi

# PROVENANCE of the probe itself: the tree the block is generated from and the
# md5 of the overlay dylib that actually ran the guest (the instrumentation the
# reason lines depend on lives in that dylib, not in the trunk -- see header).
# START_PROBE_PROVENANCE
GH=$(git -C "$SRC" rev-parse HEAD 2>/dev/null || echo unknown)
_p() { [ -f "$1" ] && { md5 -q "$1" 2>/dev/null || md5sum "$1" 2>/dev/null | cut -d' ' -f1; } || echo MISSING; }
LSKMD5=$(_p "$OV/usr/lib/system/libsystem_kernel.dylib")
# END_PROBE_PROVENANCE

BLK=$(cat <<EOF
MACH-ABORT-PROBE BEGIN (first ${KIND}-style death; appended post-run by mach-abort-probe.sh)
PROVENANCE git_head=${GH} overlay_lsk=${LSKMD5}
log $L
death L$N $HDR
reason (guest raw-write, fd 2, see header):
${REASON:-  none in L${LO}..L${N} -- aborting module printed nothing (or an old dylib: ___simple_printf to fd 1, which family D runs lost)}
server recv-fail records of the run (diagnostic ring; not tied to the moment of death):
$MIG
abort-trace (kill-based deaths only; needs MLDR_ABORT_TRACE=1 in the run):
${ATR:-  none (run without MLDR_ABORT_TRACE, or the death was a ud2 FATAL that never called kill)}
wrapper:
${WRAP:-  no WRAPPER_ lines}
decode-crash.py exit=$DECST
$(printf '%s\n' "$DEC" | sed 's/^/  /')
guest-abort-symbolize.sh exit=$GASST
$(printf '%s\n' "$GAS" | sed 's/^/  /')
MACH-ABORT-PROBE END
EOF
)
printf '%s\n' "$BLK" >> "$L" || exit 2
printf '%s\n' "$BLK"
exit 0
