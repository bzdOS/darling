# Probe: noreturn abort stub trap did not fire (no fix)

Context: noreturn-stub generator fix (commit 6490f9bd0, in trunk) makes selected
noreturn symbols emit `ud2; 1: jmp 1b` instead of `xorl %eax,%eax; retq`.
This probe checks why the trap was not observed in a provocation run.

## (1) Trap present in the built/loaded artifact?

Source (present in trunk): `build-freebsd/stub_data_rules.py` defines
`NORETURN_STUBS` (27 names) including `_abort`, `__abort`, `___abort`,
`__exit`, `__Exit`, `_exit`, `____Exit`, `___pthread_exit`, `__pthread_exit`,
`_pthread_exit`, `___assert_rtn`, `___stack_chk_fail`, `___chk_fail`,
`__assert_rtn`, `__os_unfair_lock_corruption_abort`,
`__os_unfair_lock_recursive_abort`, `__os_unfair_lock_unowned_abort`,
`__ZSt9terminatev`, `__cxa_bad_cast`, `__libc_fatal`, `_err`, `__err`,
`_errc`, `__errc`, `_errx`, `__errx`, `_verr`, `__verr`, `_verrc`, `__verrc`,
`_verrx`, `__verrx`; and `noreturn_stub_asm()` emits:

```asm
    ud2
1:  jmp 1b
```

Loaded guest overlay artifact inspected:
`usr/lib/system/libsystem_kernel.dylib` (md5 `80f46e1e767a416d6a19d18096cf180f`,
size 1777776, mtime 2026-12-06 21:18:49Z) — predates fix commit 6490f9bd0
(2026-12-07 04:48:25Z). No freshly built `libsystem_kernel` artifact was found
in the slot build tree.

Disassembly of `_abort` from that loaded dylib (`objdump -d --disassemble=_abort`):

```asm
0000000000081a40 <_abort>:
   81a40: push   %rbp
   81a41: mov    %rsp,%rbp
   81a44: call   ___getpid
   81a49: mov    %eax,%edi
   81a4b: mov    $0x6,%esi
   81a50: xor    %edx,%edx
   81a52: call   ___kill
   81a57: mov    $0x1,%edi
   81a5c: call   ___exit
```

Answer (1): trap is in source, NOT in the loaded/built guest artifact (old
kill/_exit body remains).

## (2) Trap reached?

Not testable because the trap is not in the loaded artifact; no _abort-stub/ud2
marker observed before deaths.

Provocation log (same run, three FATAL deaths):

- (A) L129035 `FATAL signal 11 (code=1) at addr=0x834cf4100`
  `rip=0x2888613c52ba` (libsystem_platform.dylib+0x32ba), same image
  frame at +0x2ee1. Stack: `... -> 0x825bbc521 <unknown> -> 0x825bbca01 -> 0x825bc0832 -> 0x825bc0d94 -> dyld+0x50f43 ...`
  vmmap: `0x825bbc521` maps to `.../Helpers/chrome_crashpad_handler` off=0x0
  (`chrome_crashpad_handler+0x6b521`). Preceding line L129034:
  `ULOCK-OP op=trylock addr=0x0000000825cbf7c0 ... caller=0x0000000825bbc521`.
  Process/role: crashpad handler.

- (B) L129972 `FATAL signal 11 (code=65537) at addr=0x0`
  same rip/stack (libsystem_platform +0x32ba, `chrome_crashpad_handler+0x6b521`),
  `si_pid=32975` — same node/process class, repeat.

- (C) L130458 `FATAL signal 11 (code=65537) at addr=0x0`
  `rip=0x8337a65e0` (libexpat.so image), different stack
  (`mldr/libsystem_kernel` mach msg path ... `libdyld`) — different process/node.

Abort-trace note from log: `none (run without MLDR_ABORT_TRACE, or the death was a ud2 FATAL that never called kill)`.
No guard-verify markers found.

Answer (2): no evidence of _abort stub entry; deaths are two repeats in crashpad
handler plus one unrelated libexpat process.

## (3) Carrier (no fix)

Carrier: trap NOT IN ARTIFACT / NOT DELIVERED to the loaded overlay.
The dylib predates the fix commit and still contains the old `_abort` body
(kill + _exit); no fresh `libsystem_kernel` build was present in the slot.
This is not "not reached" and not "reached but did not kill" — the trap path
cannot be verified until the guest loads a dylib that carries the trap.

## Bonus: bitmap-probe flakiness (signal 6)

Two first-run probe failures (signal 6 / guest died) were dyld image-not-found
before probe execution, not a guest abort/ud2 path:

```
dyld: No shared cache present
... Library not loaded ... Reason: image not found; code: 1
[darling-mldr] KILL-AUDIT: pid=0 sig=6 from dyld+0xea749
```

No second abort-path witness from these failures.
