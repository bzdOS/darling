#!/bin/sh
# mldr-quiet-start-test.sh - host-side source contract for a quiet mldr start.
#
# The loader printed 11-12 lines per healthy guest process although nothing had
# gone wrong. This checks from the sources only (no guest, no build) that every
# print on the successful start path is either behind a log switch or one of the
# three lines crash analysis and run counting keep. The stale write-probe is
# gone entirely. Reverting any removed or gated line makes this test fail.
#
# Prints one verdict line: QUIET-START-TEST pass|fail ; exit 0 only on pass.
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
SRC="${DARLING_SRC_DIR:-$(cd "$HERE/../.." && pwd)}"
MLD="$SRC/src/startup/mldr"
F_TRAP="$MLD/freebsd_syscall_trap.c"
F_LOADER="$MLD/loader.c"
F_MAIN="$MLD/mldr.c"
F_HDR="$MLD/freebsd_syscall_trap.h"

fail=0
ok()   { echo "ok: $*"; }
bad()  { echo "FAIL: $*"; fail=1; }

[ -f "$F_TRAP" ] && [ -f "$F_LOADER" ] && [ -f "$F_MAIN" ] || {
	echo "QUIET-START-TEST fail missing sources under $MLD"
	exit 1
}

# 1. The stale write-probe (a hardcoded-offset diagnostic of a long-closed
#    defect) is removed from the loader and the trap source, markers included.
if grep -nE "mldr-write-probe|WRITE_PROBE" "$F_TRAP" "$F_LOADER" "$F_MAIN" "$F_HDR" >/dev/null 2>&1; then
	bad "removed write-probe code is still present:"
	grep -nE "mldr-write-probe|WRITE_PROBE" "$F_TRAP" "$F_LOADER" "$F_MAIN" "$F_HDR" | head
else
	ok "write-probe blocks removed"
fi

# 2. Success-path diagnostics print only under a log switch. check_gated FILE
#    PRINT GATE finds each PRINT site and requires GATE in the controlling lines
#    above it (the enclosing if / switch). A failure branch (FATAL, trap trace) is
#    not on the success path and stays ungated by design.
check_gated() {
	file="$1"; pat="$2"; gate="$3"
	awk -v pat="$pat" -v gate="$gate" -v win=14 '
		{ ln[NR] = $0 }
		END {
			sites = 0; bad = 0
			for (i = 1; i <= NR; i++) {
				if (index(ln[i], pat) == 0) continue
				sites++
				lo = i - win; if (lo < 1) lo = 1
				ctx = ""
				for (j = lo; j <= i; j++) ctx = ctx "\n" ln[j]
				if (index(ctx, gate) == 0) {
					bad++
					print "FAIL: ungated print: " pat " (line " i ", no " gate " above)"
				}
			}
			if (sites == 0) { print "FAIL: print site not found: " pat; exit 2 }
			if (bad > 0) exit 1
			exit 0
		}
	' "$file"
	if [ $? -eq 0 ]; then ok "gated ($gate): $pat"; else fail=1; fi
}

check_gated "$F_TRAP"   "SIGTRAP-AUDIT: rt_sigaction"            "mldr_trap_log_enabled"
check_gated "$F_TRAP"   "patched raw-syscall trampolines to ud2" "mldr_trap_log_enabled"
check_gated "$F_TRAP"   "inherited mask blocked trap signals"    "mldr_trap_log_enabled"
check_gated "$F_TRAP"   "macOS BSD syscall trap installed"       "mldr_trap_log_enabled"
check_gated "$F_TRAP"   "no known raw-syscall"                   "mldr_log_mappings"
check_gated "$F_MAIN"   "is free%s"                              "mldr_trap_log_enabled"

# 3. The no-trampoline warning stays significant for the two images that are
#    required to carry these trampolines (dyld and the guest's libsystem_kernel);
#    every other mapping is reported only under MLDR_LOG_MAPPINGS.
if grep -q 'libsystem_kernel.dylib' "$F_TRAP" && grep -q '"dyld"' "$F_TRAP"; then
	ok "required-image trampoline names (dyld, libsystem_kernel.dylib)"
else
	bad "required-image name check missing in mldr_patch_linux_raw_syscalls"
fi

# 4. The old once-per-process "first unmatched mapping" default is gone: it
#    fired for a random image every process and carried no information.
if grep -q "__atomic_exchange_n(&said" "$F_TRAP"; then
	bad "old first-mapping rate limit (static said) still present"
else
	ok "first-unmatched default removed"
fi

# 5. The only ungated success-path prints: the two lines decode-crash.py reads
#    and the per-image pid line the run checks count processes by. They stay,
#    and the DEBUG pair is one write so two processes cannot interleave it.
for s in "DEBUG dyld mh=" "DEBUG pre-start:" "mldr: guest image pid="; do
	if grep -qF "$s" "$F_TRAP" "$F_LOADER" "$F_MAIN"; then
		ok "kept ungated line: $s"
	else
		bad "missing kept line: $s"
	fi
done

if [ "$fail" -ne 0 ]; then
	echo "QUIET-START-TEST fail"
	exit 1
fi
echo "QUIET-START-TEST pass"
exit 0
