# MACH-ABORT-PROBE — family D (silent mach_msg abort): probe result

Task: find the cause of family D — the guest dying in a silent `abort()`
inside the mach_msg/psynch RPC path — by instrumenting the abort point so the
run log names the caller, the RPC context and the errno at the moment of the
abort, instead of a bare `KILL-AUDIT sig=6`.

## What family D was (postb evidence, old overlay dylib)

The two postb aborts, decoded by `build-freebsd/decode-crash.py` against the
run logs' own `dyld: Mapping` lines:

- postb-3, L27184-85:
  `mach_msg_overwrite failed (internally): -70` immediately before
  `KILL-AUDIT: pid=29988 sig=6 from libsystem_kernel.dylib+0x2d3e3`.
  Kill chain: `_mach_msg_overwrite_trap_impl+0xa1 <- _mach_msg_trap_impl+0x12
  <- __darling_mach_syscall+0x39 <- Chrome`. Before it: a
  `[migprobe] recv-fail mr=0x10004003` storm — 175 lines in the 400-line
  window, the last one at L27183, two lines above the kill (273 in the whole
  log).
- postb-1, L27196: kill chain
  `_sys_psynch_mutexwait+0x4e <- __darling_bsd_syscall+0x32 <- libsystem_pthread
  <- Chrome`; the matching `psynch_mutexwait failed internally: -70` reason
  line was LOST at abort time (the old dylib printed it via
  `___simple_printf` to fd 1; the same text only surfaced at teardown,
  L30213). 7 recv-fail lines right before the kill.

So the sequence is: darlingserver's `mach_msg` receives time out server-side
(`mr=0x10004003` = MACH_RCV_TIMED_OUT, printed by darlingserver's migprobe in
`src/external/darlingserver/duct-tape/xnu/osfmk/ipc/mach_msg.c`) — the guest
RPC then fails transport-level with **-70 = ECOMM** — and the then-current
libsystem_kernel aborted on that error (`mach_msg_overwrite failed
(internally)` / `psynch_mutexwait failed internally`). Family D is the abort
SITE of a transport-degraded RPC exchange, not a lock or memory bug of its own.

## What the probe did

1. Refreshed the guest dylib. The overlay's
    `usr/lib/system/libsystem_kernel.dylib` was a Nov 27 build that predated
    the abort-path instrumentation; the runs above died through its OLD quiet
    `___simple_abort` (getpid/kill/ud2, reason printed to fd 1 where it could
    be lost). Rebuilt via `build-freebsd/relink-libsystem-kernel-dirty.sh`
    (all 23 dirty xnu objects, thin x86_64, post-link fixups, installed into
    the overlay; previous copy kept as `<outdir>/libsystem_kernel.dylib.prev`).
    The instrumentation itself — every `___simple_abort` site naming itself
    and the failing status, the marker raw-written to fd 2, the
    `__simple_backtrace_note` caller trace, the dladdr top-frame resolve, and
    the mach traps returning `mach_trap_transport_failed` instead of aborting —
    is carried by THIS branch as `build-freebsd/patches/xnu-abort-*.patch`
    (5 patches, series entries with comments; exported verbatim from the xnu
    clone commits where they were developed). A trunk-built overlay dylib has
    none of it; the probe block's PROVENANCE line names the md5 of the dylib
    it actually ran. The current dylib:
   - `_mach_msg_overwrite_trap_impl` no longer aborts — it calls
     `_mach_trap_transport_failed` and returns the error (verified by
     disassembly: no `___simple_abort` call left in the mach trap);
   - `_sys_psynch_mutexwait` aborts via `___simple_abort_note`;
   - `___simple_abort`/notes raw-write to fd 2 through `_linux_syscall`
     (strings: `ABORT-MARKER: %s failed code=%ld (aborting)`,
     `ABORT-MARKER: abortor module=%s offset=0x%lx`, `%s failed (internally):
     %d (transport degraded: returning %d)`) — the fd 2 lane demonstrably
     reaches the log even at abort time (KILL-AUDIT/KILL-STACK always did).
2. Added `build-freebsd/mach-abort-probe.sh LOG`: appends the
   MACH-ABORT-PROBE block to a run log — the death line, the guest's
   raw-written reason lines, the migprobe recv-fail recency window (the
   `[migprobe] lines are server-side, the guest cannot see them; the block
   states the window is a log-line tie, not a causal claim), wrapper verdict,
   `decode-crash.py` output and `guest-abort-symbolize.sh` output. Handles
   both death kinds: a kill-based abort (KILL-AUDIT sig=6, family D) and a
   ud2 abort (mldr `FATAL signal 4` — Darwin abort routines like
   `__os_unfair_lock_recursive_abort` never call kill, so the kill trap and
   MLDR_ABORT_TRACE cannot see them; the FATAL block is the only trace).
   Self-test on a copy of the postb-3 log: reason L27184, last recv-fail
   L27183, window count 175.
3. Ran the probe: `MLDR_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1 sh
   build-freebsd/chrome-wl-run.sh mlp1|mlp2|mlp3 600` (same scenario as the
   postb series, live sway, fresh staging so the rebuilt dylib actually runs —
   with DARLING_KEEP_LOCAL the /tmp staged overlay keeps the old dylib).

## Result: family D did NOT reproduce — a new deterministic death preempts it

All three runs died identically, at the same log line:

- `FATAL signal 4 (code=5)`, L15188 in all three logs,
  `GUEST-EXIT status=0x4 t=26-42s`, `WRAPPER_RC=132` (SIGILL).
- Decoded (guest-abort-symbolize.sh, from the FATAL stack):
  `__os_unfair_lock_recursive_abort+0x7 <- __os_unfair_lock_lock_slow+0xfa <-
  _os_unfair_lock_lock_with_options+0xc4 <- ChromeFW+0x161e42 <- ChromeFW <- ...
  <- dlopen_internal+0x136 <- _dlopen+0x1f <- chrome-macho+0x79c <- _start` —
  Chrome's startup `dlopen` of Vision/UserNotifications frameworks takes an
  os_unfair_lock whose word already names this thread as owner.
- RPC context at death: **no `[migprobe] recv-fail` line before it** (window
  count 0, whole-log total 1 — the teardown one). The transport was healthy;
  the unfair-lock death is NOT the family-D transport failure manifesting
  differently. It is its own regression, introduced by the dylib refresh
  delta (the Nov 27 thin dylib -> the Dec 2 tree state: xnu 2be4388
  "unfair-lock fallbacks" plus the dirty `ulock_wait.c`/`___ulock_wait.S`
  among the 23 relinked objects).

Zero `KILL-AUDIT` lines in all three runs: with the rebuilt dylib, the
mach_msg abort path is gone and the psynch abort never fired — the startup
death at t=26-42s ends the run long before the family D window (the postb
aborts happened deep inside 637-749s runs).

## Next step (not done here, out of probe scope)

Bisect the refresh delta against the unfair-lock death. It is cheap now: a
relinked dylib plus one run is ~1 minute to the death (dies at t=26-42s, no
need to wait out the 600s timeout). Candidates ordered by suspicion: the
dirty `ulock_wait.c`/`___ulock_wait.S` objects, then xnu 2be4388. If the
regression is cleared, family D's reproduction window reopens with the
instrumentation in place: the abort would print `ABORT-MARKER:
psynch_mutexwait failed code=-70` + `abortor module=... offset=...` to fd 2
and mldr would add KILL-STACK/ABORT-TRACE lines.

## Repro

```
DARLING_SRC_DIR=... DARLING_OVERLAY=... DARLING_BUILD_DIR=... \
CHROME_APP=... XDG_RUNTIME_DIR=... WAYLAND_DISPLAY=... \
  sh build-freebsd/chrome-wl-run.sh mlp1 600 MLDR_ABORT_TRACE=1 DYLD_PRINT_SEGMENTS=1
# then
DARLING_SRC_DIR=... DARLING_OVERLAY=... CHROME_APP=... \
  sh build-freebsd/mach-abort-probe.sh $DARLING_BUILD_DIR/chrome-wl-mlp1.log
```

`FATAL signal 4 (code=5)` at the same log position, WRAPPER_RC=132; the block
appended by mach-abort-probe.sh carries the decoded chain and the empty
recv-fail window. The three probe logs: chrome-wl-mlp{1,2,3}.log (each with
its MACH-ABORT-PROBE block at the end).
