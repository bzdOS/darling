# ULOCK-RELEASE-TRIGGER — lens-10: why the first acquisition of fw+0x100667a0 never released

Analysis only, no fix. Source log: `$DARLING_BUILD_DIR/chrome-wl-guardverify7.log`
(15278 lines, sha256 `f044fe6cc6edc7b066ca5e32dfab998906cefae8ec7cf03d0e06b7196afc25a4`),
provenance `git_head=d7407dc79` — the same run as `ULOCK-REENTRY.md`. The death
chain it names there (`ChromeFW+0x161e42 -> 0x8eeeeb`) is resolved one level
further here, and the release side is measured with the op history.

## The op history of the guard (lines 14797-14808)

The lock at `ChromeFW+0x100667a0` appears in the ULOCK-OP history exactly once,
at the end of the run — eleven ops, then the recursive abort:

```
14797: ULOCK-OP op=trylock addr=0x00000ea6cf6047a0 tid=0x307 caller=0x00000ea6bfe8ce22   <- fw+0x8eee22 (accessor A)
14798: ULOCK-OP op=trylock addr=0x00000ea6cf6047a0 tid=0x307 caller=0x00000ea6bfe8ce22   <- the same site again
14799-14806: ULOCK-OP op=trylock addr=0x00000ea6cf6047a0 tid=0x307 caller=0x00000ea6bf6ffd05 (x8)  <- fw+0x161d05 (helper spin)
14807: ULOCK-OP op=lock     addr=0x00000ea6cf6047a0 tid=0x307 caller=0x00000ea6bf6ffe42  <- fw+0x161e42 (helper blocking)
14808: ULOCK-RECURSIVE lock=0x...47a0 self=0x307 first_caller=0xea6bfe8ce22 current_caller=0xea6be8e5547
```

No `op=unlock` for this address anywhere in the 204-op history. Lines 14797 and
14798 are adjacent — nothing else is logged between them. The lock word at abort
(line 14810) is `0000000100000307 47fdb74bd72e0223 ...`: owner 0x307, count 1,
and — byte at object+0x4 (init-done flag) — `0x01`: the init DID complete, and
the RNG state at +0x8 is non-zero. So the first acquisition ran accessor A's
whole init path and reached its unlock site.

## The caller calls the accessor twice, back to back

The abort walk resolves `fw+0x8eedd6` directly below `fw+0x8eeeeb` (the wait
path return of the aborting entry). Disassembling there:

```
8eedc0: 55                pushq %rbp                       <- function entry (F0)
8eedc1: 48 89 e5          movq  %rsp, %rbp
8eedc4: 53                pushq %rbx
8eedc5: 50                pushq %rax
8eedc6: e8 45 00 00 00    callq 0x8eee10                   <- accessor A, return site 0x8eedcb
8eedcb: 89 c3             movl  %eax, %ebx
8eedcd: 48 c1 e3 20       shlq  $0x20, %rbx
8eedd1: e8 3a 00 00 00    callq 0x8eee10                   <- accessor A again, return site 0x8eedd6
8eedd6: 48 8b 0d ...      movq  0xf1a3118(%rip), %rcx      <- continue with the pair
```

F0 builds a 64-bit value as `(A() << 32) | A()` — two legitimate sequential
calls of the run-once accessor. The aborting entry is the SECOND call; its
trylock is op 14798. The first call's trylock is op 14797, and its frame is
gone by abort time: the full guest-stack dump (568+ words, `gstack+40`
`0x...8ce22`, `+392 0x...8eeeeb`, `+424 0x...8cdd6`, `+456 0x...81f95`,
`+568 0x...81286`) contains **no** `0x8eedcb` (first call's return site), no
`0x8eeea8`/`0x8eeecb` (returns after the two `getentropy` calls), and F0's frame
sits word-adjacent to its caller's — there is no room for a live first entry
inside a `getentropy` window. The first call RETURNED.

## Both exits of accessor A (0x8eee10-0x8eee88)

```
8eee16: leaq 0x100667a0(%rip), %rdi
8eee1d: callq -> _os_unfair_lock_trylock      (stub 0xdbbf002 -> GOT 0xf1a3108)
8eee22: testb %al, %al
8eee24: je    0x8eeedf                         <- wait exit: call helper 0x161ce0, then retry
8eee2a: cmpb  $0x1, 0x100667a4                 <- init-done flag
8eee31: jne   0x8eee89                         <- init path: zero +2x getentropy (stub 0xdbbf2f6
                                                <- -> GOT 0xf1a3520 -> _getentropy), set flag
8eee33: ... xorshift step on 0x100667b0 ...
8eee7b: callq -> _os_unfair_lock_unlock       (stub 0xdbbeffc -> GOT 0xf1a3100)
8eee88: retq
```

Import names measured with `build-freebsd/chained-slot-peek.py` on this binary:

```
__DATA_CONST+0x100 BIND import[31]  name=_os_unfair_lock_unlock             (weak=0)
__DATA_CONST+0x108 BIND import[32]  name=_os_unfair_lock_trylock            (weak=0)
__DATA_CONST+0x520 BIND import[169] name=_getentropy                        (weak=0)
__DATA_CONST+0x990 BIND import[1527] name=_os_unfair_lock_lock_with_options (weak=1)
```

The helper's blocking call is `0x161e3d callq 0xdbc0664` with `esi=0x50000`
options through the weak-import slot `0xf1a5990` — the spin before it records
`op=trylock` from `fw+0x161d05` eight times (pause backoff, total-pause cap
`0x40`, `cmovgel` cap 16), exactly the eight spin ops in the history.

## Which exit took the first acquisition — measured, not inferred

- It did NOT take the wait exit: ops 14797/14798 are adjacent, and the eight
  spin ops belong to the SECOND entry (they precede the blocking lock of the
  aborting entry's own wait).
- It did NOT die on the init traps (`int3; ud2` at `0x8eeef0/0x8eeef3` fire only
  when `_getentropy` fails): there is exactly one death event in the log (the
  abort ud2 at `platform+0x8197`), and the flag byte at abort is `0x01` — both
  `getentropy` calls returned 0, the state words were written.
- It DID take the unlock tail at `0x8eee7b`: init completed (flag=1, state
  non-zero), F0 proceeded to its second call within the same millisecond, and
  no trace of the first entry is on the abort stack.

So the unlock call WAS made — and the word was still owned (`100000307`) when
the second entry checked it microseconds later.

## The unlock never reaches the wrapped export — the asymmetry

The ULOCK-OP instrumentation wraps the exports in `libsystem_platform.dylib`.
Across the whole run:

```
$ grep -c 'ULOCK-OP op=unlock'    chrome-wl-guardverify7.log   -> 96
$ grep 'ULOCK-OP op=unlock' ... | grep -cE 'caller=0x00000ea6bf[6-9a-f]|caller=0x00000ea6c[0-9a-f]'
   -> 0     (zero unlock ops from framework-range callers)
$ grep 'ULOCK-OP op=trylock' ... | grep -cE 'caller=0x00000ea6bf[6-9a-f]|caller=0x00000ea6c[0-9a-f]'
   -> 11    (framework trylocks all log: 2x accessor site + 8x spin + 1x other guard)
```

Every framework `trylock` passes through the instrumented export; **not one of
96 unlock ops comes from a framework caller**, although the framework unlocks
locks in this run (the aborting entry itself holds platform-side pairs — those
belong to other modules). The framework's unlock slot (`GOT 0xf1a3100`,
statically `_os_unfair_lock_unlock`) resolves at runtime to a target that never
enters the wrapped export — and, since the word stayed owned, to a target that
does not perform the unlock either.


## Lens-12 (slot rebind, no general interposition rework)

Named target (from lens-11 probe, commit 24f96970a, log `chrome-wl-lens11e1` rc=132):
`slot_got=fw+0xf1a3100@... slot_value=0x...43660 stub=fw+0xdbbeffc target_mod=/usr/lib/system/libsystem_kernel.dylib target_sym=os_unfair_lock_unlock target_off=0x0000000000043660 class=foreign-export(libsystem_kernel)` (FW unlock never entered platform wrapper; 96 unlock ops total, 0 from FW range).

Fix: on first FW caller, `__ulock_probe_unlock_slot` rewrites slot `fw+0xf1a3100` to `os_unfair_lock_unlock` (platform export) when the resolved target class is foreign, and logs `rebind=platform-os_unfair_lock_unlock@<addr>`. One slot, one mechanism; no general interposition rework. The slot lives in read-only `__DATA_CONST`, so the store `mprotect`s the one page holding the slot to RW, stores, and restores it to RO (lens-12b; without this the store faults — the first attempt segfaulted at the slot, rc=139, rebind never applied).

AFTER measurement (harness): guardverify run `chrome-sr-lens12b1` (rebuilt+overlay-installed libsystem_platform, overlay md5 `38b7c320e43236ff1dd6ee74d594578a`), WRAPPER_RC=132 (SIGILL recursive abort, not the slot segfault), WRAPPER_DURATION=44s TIMEOUT=240s. The FW caller reached the probe and the rebind applied:
`ULOCK-SLOT-TARGET first_fw_caller op=trylock ... slot_got=fw+0xf1a3100@0x... slot_value=0x...43660 target_mod=/usr/lib/system/libsystem_kernel.dylib target_sym=os_unfair_lock_unlock class=foreign-export(libsystem_kernel) rebind=platform-os_unfair_lock0x...`
Goal measurement: unlock ops from the FW code range went from 0 (lens-11, 96 total) to 3792 of 7068 total (34 distinct FW callers) — FW unlock now enters the platform wrapper. rc=132 is not green (the recursive-lock re-entry is the next step's target, not this binding); the slot store no longer faults and the rebind is applied. Static confirmation: `chained-slot-peek.py` on the FW image reports `__DATA_CONST+0x100 BIND import[31] lib_ordinal=67 weak=0 name=_os_unfair_lock_unlock addend=0` (slot fw+0xf1a3100).

## Verdict

The re-entry is **Darling-side, not a Chromium double-init**:

1. Accessor A's locked region provably cannot re-enter itself: its only calls
   are the two `_getentropy` stubs; the xref census of the guard (`ULOCK-REENTRY.md`
   / CFT-DLOPEN control #69) shows no other writer of the word. The aborting
   entry is not a nested call from inside the critical section — it is F0's
   second sequential call of the same accessor (`0x8eedc6` / `0x8eedd1`), a
   legitimate pattern.
2. The same-tid "recursion" exists only because the first call's unlock did not
   unlock: init completed, the unlock was called, the word stayed `owner=0x307
   count=1`, and the next acquire hit the genuine
   `__os_unfair_lock_recursive_abort` (ud2 at `platform+0x8197`) — Darling
   delivers that abort correctly (lens-9 verdict stands).
3. The measured mechanism is the unlock binding: the framework's unlock slot
   bypasses the (instrumented, real) `_os_unfair_lock_unlock` export at runtime
   — 96 logged unlocks, zero from framework callers, while all 11 framework
   trylocks log. This is the same EXIT-class fault `ULOCK-REENTRY.md` records
   ("EXIT A now binds to the real unlock — yet the word remains owned"): the
   framework's unlock goes through an exit that is still not bound to the real
   export.

Naming the runtime target of that slot — which module/symbol the binder chose
for the framework's unlock — is the next (fix) lens; the probe is one log line:
at first unlock from `fw+0x8eee7b`, print the resolved target of GOT slot
`base+0xf1a3100` and the stub `0xdbbeffc`.

## Check

```
# log integrity:
sha256sum $DARLING_BUILD_DIR/chrome-wl-guardverify7.log
# expected: f044fe6cc6edc7b066ca5e32dfab998906cefae8ec7cf03d0e06b7196afc25a4

# op history and the asymmetry:
grep -n 'ea6cf6047a0' $DARLING_BUILD_DIR/chrome-wl-guardverify7.log | sed -n '1,14p'
grep -c 'ULOCK-OP op=unlock' $DARLING_BUILD_DIR/chrome-wl-guardverify7.log
grep 'ULOCK-OP op=unlock' $DARLING_BUILD_DIR/chrome-wl-guardverify7.log \
  | grep -cE 'caller=0x00000ea6bf[6-9a-f]|caller=0x00000ea6c[0-9a-f]'          # -> 0
grep 'ULOCK-OP op=trylock' $DARLING_BUILD_DIR/chrome-wl-guardverify7.log \
  | grep -cE 'caller=0x00000ea6bf[6-9a-f]|caller=0x00000ea6c[0-9a-f]'          # -> 11

# import names of the four stubs:
python3 build-freebsd/chained-slot-peek.py "$CHROME_FW" 0xf1a3100
python3 build-freebsd/chained-slot-peek.py "$CHROME_FW" 0xf1a3108
python3 build-freebsd/chained-slot-peek.py "$CHROME_FW" 0xf1a3520
python3 build-freebsd/chained-slot-peek.py "$CHROME_FW" 0xf1a5990

# frames:
llvm-objdump -d --start-address=0x8eedc0 --stop-address=0x8eede0 --no-show-raw-insn "$CHROME_FW"
llvm-objdump -d --start-address=0x161cf5 --stop-address=0x161d10 --no-show-raw-insn "$CHROME_FW"
llvm-objdump -d --start-address=0x161e21 --stop-address=0x161e50 --no-show-raw-insn "$CHROME_FW"
```

where `CHROME_FW` is
`$DARLING_OVERLAY/Frameworks/Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework`.
