# dyld-init SEGV probe analysis

## Problem Summary
Two FATAL signal 11 (SEGV) crashes on dyld-init guest:
- Log line ~125286: code=1 addr=0x8361d9100
- Log line ~125738: code=65537 addr=0x0 (NULL dereference)

The guest recovers ("dyld-init crash recovered by guest") and continues until abort-front.

## Function at offset +0x32ba

**Library:** overlay image `libsystem_platform.dylib` (x86_64 universal binary)
**Section:** `__text` starts at file offset 0xa60, VMA 0xa60
**Function:** `___ulock_probe_unlock_slot` (addresses 0x2f90–0x3b85)

### Code at exact offset 0x32ba:
```
32ba:    48 8b 00    movq   (%rax), %rax
32bd:    48 89 85 08 fd ff ff   movq  %rax, -0x2f8(%rbp)
```

This instruction **dereferences a pointer from memory** loaded into rax. The address being read comes from `-0x2f0(%rbp)` which is computed as an offset-adjusted base (see lines 32a6–32b3):
```
32a6:    48 05 00 31 1a 0f   addq   $0xf1a3100, %rax      # add chrome framework base offset
32ac:    48 89 85 10 fd ff ff  movq   %rax, -0x2f0(%rbp)  # store adjusted pointer
32b3:    48 8b 85 10 fd ff ff  movq   -0x2f0(%rbp), %rax  # reload for dereference
32ba:    48 8b 00              movq   (%rax), %rax        # SEGFAULT HERE if rax=0 or invalid
```

The function checks ulock slot targets by:
1. Computing an adjusted pointer using Chrome FW base (`0xea6bf59e000`)
2. Calling `dladdr()` on the pointer to resolve symbol information
3. Checking if the resolved module name matches expected frameworks ("libsystem_platform-export", "foreign-export(...)")
4. If valid, stores the resolved info; if invalid, marks rebind status

### SEGV cause
At line 125286: `code=1` means KERN_INVALID_ADDRESS (not page fault but invalid access). addr=0x8361d9100 — this is a non-zero but unmapped address.
At line 125738: `code=65537` (0x10001 = MACH_KERN_INVALID_ADDRESS with different subcode class), addr=0x0 — classic NULL dereference on the same `movq (%rax), %rax` instruction where rax was 0.

## Guest recovery mechanism

libsystem_platform.dylib provides context-based crash recovery via these functions:

### `__ctx_start` (0xbe6) — Context setup trap
```asm
__ctx_start:
    be6: popq  %rax       ; restore saved return address from stack
    be7: popq  %rdi
    be8: popq  %rsi
    be9: popq  %rdx
    bea: popq  %rcx
    beb: popq  %r8
    bed: popq  %r9
    bef: callq *%rax      ; call target function
    bf1: leaq -0x10(%rsp), %rsp  ; adjust stack
    bf4: movq  (%rsp), %rdi      ; load mcontext ptr
    bf8: callq __ctx_done        ; cleanup/handle result
    bfd: int   $0x5               ; debug trap (crashes if not intercepted)
```

### `__sigtramp` (0xbb0) — Signal trampoline
```asm
__sigtramp:
    bb0: pushq %rbp
    bb1: movq  %rsp, %rbp
    bb4: movq  %rdi, %rax
    bb7: incl  ___in_sigtramp(%rip)
    bbd: movq  %r8, %rbx
    bc0: movq  %r9, %r12
    bc3: movl  %edx, %edi
    bc5: movq  %rcx, %rsi
    bc8: movq  %r8, %rdx
    bcb: callq *%rax       ; dispatch through function pointer
    bcd: decl  ___in_sigtramp(%rip)
    bd3: movq  %rbx, %rdi
    bd6: movl  $0x1e, %esi          ; SIG_DARLING exception type
    bdb: movq  %r12, %rdx
    bde: callq ___sigreturn         ; restore user context
    be3: ud2                         ; abort if sigreturn returns
    be5: retq
```

### `__ctx_done` (0x8b70) — Post-call handler / Recovery path
```asm
__ctx_done:
    8b70: pushq  %rbp
    8b71: movq   %rsp, %rbp
    ...
    8b78: movq   %rdi, -0x8(%rbp)     ; save mcontext ptr
    8b80: cmpq   $0x0, 0x20(%rax)      ; check error flag in context struct
    8b85: jne    0x8b8e
    8b87: xorl   %edi, %edi
    8b89: callq  __exit                 ; no recovery → exit
    8b8e: movq   %rax, -0x8(%rbp)
    8b92: movl   $0x0, 0x28(%rax)      ; clear state
    8b9a: movq   0x20(%rax), %rdi      ; load saved context struct
    8ba2: callq  _setcontext            ; RESTORE CONTEXT AND CONTINUE
    8ba7: ud2                          ; only reached if setcontext fails
```

**Recovery flow:**
1. dyld-init crashes in `___ulock_probe_unlock_slot+0x32ba` (SEGV at null/unmapped addr)
2. Kernel delivers signal to the process
3. `__sigtramp` catches the signal and calls `___sigreturn`
4. `___sigreturn` restores the user context saved before the crash
5. Execution resumes at the saved program counter (before the crashing instruction or at a retry point)
6. `__ctx_done` detects the error condition and calls `_setcontext` to jump back to the safe retry context
7. Process continues past the crash point

The two crashes are likely during **two separate passes** of frame walking/symbol resolution — each time libsystem_platform's ulock slot probing encounters invalid addresses from partially-initialized Chrome framework bindings.
