# Probe: noreturn abort stub trap did not fire (no fix)

Context: noreturn-stub generator fix (commit 6490f9bd0, in trunk) makes selected
noreturn symbols emit `ud2; 1: jmp 1b` instead of `xorl %eax,%eax; retq`.
This probe checks why the trap was not observed in a provocation run.

## (1) Trap present in the built/loaded artifact?

Source (present in trunk), `build-freebsd/stub_data_rules.py`:

```py
# START_NORETURN_STUBS
NORETURN_STUBS = frozenset({
    "_abort",
    "__abort",
    "___abort",
    "__exit",
    "__Exit",
    "_exit",
    "____Exit",
    "___pthread_exit",
    "__pthread_exit",
    "_pthread_exit",
    "___assert_rtn",
    "___stack_chk_fail",
    "___chk_fail",
    "__assert_rtn",
    "__os_unfair_lock_corruption_abort",
    "__os_unfair_lock_recursive_abort",
    "__os_unfair_lock_unowned_abort",
    "__ZSt9terminatev",
    "__cxa_bad_cast",
    "__libc_fatal",
    "_err",
    "__err",
    "_errc",
    "__errc",
    "_errx",
    "__errx",
    "_verr",
    "__verr",
    "_verrc",
    "__verrc",
    "_verrx",
    "__verrx",
})
# END_NORETURN_STUBS
```

(`is_noreturn_stub()` is true for exactly these 32 names; `_abort` is in the
list.)

`noreturn_stub_asm('_abort')` (run in-tree) emits:

```asm
.text
.globl _abort
.p2align 4
_abort:
    ud2
1:  jmp 1b
```

Slot s2 built artifact: `$OVERLAY/usr/lib/system/libsystem_kernel.dylib`
(md5 `80f46e1e767a416d6a19d18096cf180f`, size 1777776, mtime 2026-12-06 21:18:49Z) —
predates fix commit 6490f9bd0 (2026-12-07 04:48:25Z). The prov737 run loaded
`/usr/lib/system/libsystem_kernel.dylib` (mapped from
`/tmp/darling-local-overlay/usr/lib/system/libsystem_kernel.dylib`, same md5).

`nm` on the slot s2 dylib lists 8 `_abort` symbol address blocks:
0x81a40, 0x81aa0, 0x81a70, 0x81ad0, 0x8f6d0, 0x8f750, 0x8f710, 0x8f790.
`objdump -d --disassemble=_abort` of block 0x81a40:

```asm
0000000000081a40 <_abort>:
   81a40: push %rbp
   81a41: mov %rsp,%rbp
   81a44: call 3bea0 <___getpid>
   81a49: mov %eax,%edi
   81a4b: mov $0x6,%esi
   81a50: xor %edx,%edx
   81a52: call 3c370 <___kill>
   81a57: mov $0x1,%edi
   81a5c: call 3b63c <___exit>
```

All 8 `_abort` blocks carry this kill/exit body; a full `.text` disassembly of
the dylib contains no `ud2` (0f 0b) or `int3` (cc) inside any `_abort` address.

Answer (1): trap is in source, NOT in the loaded/built guest artifact (old
kill/_exit body remains).

## (2) Trap reached?

Provocation log: `$BUILD/chrome-wl-prov737.log`
(line 2 `PROVENANCE git_head=d73d11d84...`; line 204
`dyld: Mapping /usr/lib/system/libsystem_kernel.dylib (slice offset=4096)`).
Three FATAL deaths:

- (A) L129034 `[darling-mldr] CRASH-HANDLER-ENTER signal=011`;
  L129035 `[darling-mldr] FATAL signal 11 (code=1) at addr=0x834cf4100`;
  `rip=0x0002888613c52ba`; fatal stack: `at libsystem_platform.dylib+0x32ba`,
  `at libsystem_platform.dylib+0x2ee1`, `at 0x825bbc521 <unknown>`, ...
  vmmap: `0x2888613c52ba` → `/tmp/darling-local-overlay/usr/lib/system/libsystem_platform.dylib` off=0x1000;
  `0x825bbc521` → `.../Helpers/chrome_crashpad_handler` off=0x0.
  Process/role: crashpad handler (the `<unknown>` frames map into its image).

- (B) L129971 CRASH-HANDLER-ENTER; L129972 `FATAL signal 11 (code=65537) at addr=0x0`;
  `rip=0x0002888613c52ba` (same as A), `si_pid=32975`; same fatal stack.

- (C) L130457 CRASH-HANDLER-ENTER; L130458 `FATAL signal 11 (code=65537) at addr=0x0`;
  `rip=0x00000008337a65e0`; fatal stack: `at 0x8337a65e0 <unknown>`, ...;
  vmmap: `0x8337a65e0` → `/usr/local/lib/libexpat.so.1.12.1` off=0xc000.
  Different node/process.

No `_abort`-stub call before any death: the log has no abort-trace lines; the
post-run probe notes:

```
abort-trace (kill-based deaths only; needs MLDR_ABORT_TRACE=1 in the run):
  none (run without MLDR_ABORT_TRACE, or the death was a ud2 FATAL that never called kill)
```

All three deaths are signal 11 (SEGV), not signal 6 (abort) and not SIGILL
(ud2).

Guard-verify markers in the log (only two GUARD lines):
line 10 `GUARD AppKit compat checked (patched if was 0.0.0)`;
line 63 `GUARD staged framework missing staged copy /tmp/darling-local-overlay/Frameworks/Google Chrome for Testing Framework.framework/Versions/Current/Google Chrome for Testing Framework`.

Answer (2): trap not reached (no _abort stub entry; deaths are SEGV in unrelated code).

Note: the dispatch's "idx 19" label does not appear in any inspected log/artifact;
`_abort` was identified by symbol name and address blocks.

## (3) Carrier (no fix)

Carrier: trap NOT IN ARTIFACT / NOT DELIVERED to the loaded overlay.
The dylib predates the fix commit and still contains the old `_abort` body
(kill + _exit); no fresh `libsystem_kernel` build was present in the slot.
This is not "not reached" and not "reached but did not kill" — the trap path
cannot be verified until the guest loads a dylib that carries the trap.

## Bonus: bitmap-probe flakiness (signal 6)

Two first-run probe failures (signal 6 / guest died). From
`$BUILD/bitmap-check-1207-125223.log` (s1) and
`$BUILD/bitmap-draw-check-1207-125401.log` (s2),
the guest died by SIGABRT (sig=6) before the probe could run:

s1 (lines 91-98):
```
dyld: Library not loaded: /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
  Referenced from: /bitmap-probe-macho
  Reason: image not found
abort_with_payload: reason: dyld: No shared cache present
Library not loaded: /System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
  Referenced from: /bitmap-probe-macho
  Reason: image not found; code: 1
[darling-mldr] KILL-AUDIT: pid=0 sig=6 from dyld+0xea749
[launch] GUEST-EXIT pid=52176 status=0x6 t=7s
```

s2 (lines 129-136):
```
dyld: Library not loaded: /System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore
  Referenced from: /System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
  Reason: image not found
abort_with_payload: reason: dyld: No shared cache present
Library not loaded: /System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore
  Referenced from: /System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
  Reason: image not found; code: 1
[darling-mldr] KILL-AUDIT: pid=0 sig=6 from dyld+0xea749
[launch] GUEST-EXIT pid=96198 status=0x6 t=9s
```

These are dyld image-not-found aborts (kill(0,6) at dyld+0xea749), not the
_abort stub path.
