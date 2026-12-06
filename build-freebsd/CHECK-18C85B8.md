# CHECK site CFT+0x18C85B8 — the front of both runs of Dec 6 (lens-13)

Lens-13. Names the CHECK that kills both Dec 6 runs (lens12b1, canon-12061):
a genuine `ud2` `ImmediateCrash` at CFT+0x18C85B8. **No fix attempted.** The
question the lens answers: is this the site lens-11 died on (Dec 5, no rebind),
or a new site that only appears after the lens-12 rebind. Answer: **new site,
after rebind** — see §3.

Sources (all under `$DARLING_BUILD_DIR`):
- `chrome-sr-canon-12061.log` — primary, quoted below.
- `chrome-sr-lens12b1.log`, `chrome-sr-lens111.log`, `chrome-sr-lens11e1.log` — cross-log (§3).
- CFT binary: `/tmp/darling-local-overlay/Frameworks/Google Chrome for Testing Framework.framework/Versions/154.0.8029.0/Google Chrome for Testing Framework` (Mach-O x86_64, `__TEXT` vmaddr=0, fileoff=0, so module_off = vaddr = file offset).

---

## 1. Death context (canon-12061.log)

CFT base from the same log (`dyld-trace mh=…`, :2574):

```
:2574  [dyld-trace]   [44] mh=0x5e86b99f000 Google Chrome for Testing Framework <-NEW
```

Check: `0x5e86d2675b8 - 0x5e86b99f000 = 0x18C85B8` — matches `module_off` below.

The int3 fires first and is **swallowed** (guest-default SIGTRAP, slot 5); the
following `ud2` is then delivered as a genuine SIGILL the guest handler cannot
resume, and the kernel raises FATAL signal 4. Chain, verbatim:

```
:29018  SIGTRAP-AUDIT-DELIVER: native SIGTRAP -> guest handler=0x5e86a9b55e0 (libsystem_kernel.dylib+0x455e0) … (linux_signo=5 slot=5) rip=0x5e86d2675b8 si_code=1 si_addr=0x5e86d2675b8
:29019  SIGTRAP-AUDIT-REGS: rax=0x100000000 rbx=0x7fffffdff900 rcx=0x0 rdx=0x7fffffdff950 rsi=0x0 rdi=0x7fffffdff935 rbp=0x7fffffdff980 rsp=0x7fffffdff8f0 r8=0x7fffffdff935 r9=0x0 r10=0x7fffffdff934 r11=0x0 r12=0x453 r13=0x0 r14=0x11800025740 r15=0x30
:29020  SIGTRAP-AUDIT-CHAIN: rsp=0x7fffffdff8f0 rbp=0x7fffffdff980
:29021  SIGTRAP-AUDIT-CHAIN: #0 ret=0x5e86de82616
:29022  SIGTRAP-AUDIT-CHAIN: #1 ret=0x5e86de821bd
:29023  SIGTRAP-AUDIT-CHAIN: #2 ret=0x5e86b9a3217
:29024  SIGTRAP-AUDIT-CHAIN: #3 ret=0x826ac47bd
:29025  SIGTRAP-AUDIT-CHAIN: #4 ret=0x5e86abe09c1
:29026  SIGTRAP-AUDIT-CHAIN: #5 ret=0xb
…
:29037  SIGDELIVERY-PRE: signo=5 handler=0x5e86a9b55e0 ent_sa_flags=0x1c000004 ent_valid=1
:29038  SIGTRAP-AUDIT: rt_sigaction(5) tid=101230 from mldr+0x1b060 old=0x5e86a9b55e0 new=0x0
:29039  SIGTRAP-AUDIT-DEFER-INSTALL: slot=5 resetter=tid=101230 from mldr+0x2042e prev_handler=0x5e86a9b55e0 depth=1
:29040  KILL-AUDIT: pid=0 sig=5 from libsystem_kernel.dylib+0x46599
:29041  SIGTRAP-AUDIT-DEFERRED: disposition=guest-default slot=5 resetter=tid=101230 from mldr+0x2042e prev_handler=0x5e86a9b55e0 rip=0x22c2e1 si_code=65537 si_pid=58685 depth=1
:29042  SIGTRAP-AUDIT-POST: disposition=sigreturn-default delivered_handler=0x5e86a9b55e0 cur_handler=0x0 cur_flags=0x1c000004 cur_mask=0x7fffffff cur_valid=1 rip_out=0x5e86d2675b8 rsp_out=0x7fffffdff8f0
:29043  SIGTRAP-AUDIT-SWALLOW-SUPPRESS: disposition=guest-default slot=5 resetter=tid=101230 from mldr+0x2042e prev_handler=0x5e86a9b55e0 inflight_si_code=1
:29044  CHECK-SITE-OUTSIDE: rip=0x5e86d2675b8 module_off=0x18c85b8 (CFT ud2 outside resume window, no resume)
:29045  genuine SIGILL (ud2, not a patched trampoline) at 0x5e86d2675b8 <unknown> rip=0x5e86d2675b8 rax=0x100000000
:29046  lock word @0x7fffffdff900: 00000118000041c0 0000000000000001 0000000000000001 0000011800025740 (ok=1111 rdi=0x7fffffdff935)
:29047  reentry: host_tid=101230 guest_pid=58685 rsp=0x7fffffdff8f0
…
:29056  FATAL signal 4 (code=5) at addr=0x5e86d2675b8
:29057    si_pid=0 si_uid=0 si_value=0x0 sival_ptr=0x0
:29058    rip=0x000005e86d2675b8  rax=0x0000000100000000  rbx=0x00007fffffdff900
:29059    rcx=0x0  rdx=0x00007fffffdff950  rsi=0x0
:29060    rdi=0x00007fffffdff935  rbp=0x00007fffffdff980  rsp=0x00007fffffdff8f0
…
:29476  SNAP windows=0 png=$DARLING_BUILD_DIR/chrome-sr-canon-12061.png
:29477  WRAPPER_RC=132
```

The reentry stack frames (the return chain #0..#2) all map into CFT
(`vmmap … Google Chrome for Testing Framework off=0x0`), #3 into `chrome-macho`,
#4 into `libdyld.dylib`, #5 = `0xb` (not in 663 vmmap entries). So the crash is
inside CFT, called from `chrome-macho` through dyld.

### What the guest was doing immediately before (last ~100 lines before :29037)

Lines :28700–:29017 are **317 `ULOCK-OP` lines + 1 `SIGAUDIT-DELIVER`**. The
guest was spinning in userspace on one futex word, two threads:

```
ULOCK-OP op=trylock addr=0x000005e87ba05940 tid=0xb03 caller=…6b9aa4f7
ULOCK-OP op=unlock  addr=0x000005e87ba05940 tid=0xb03 caller=…869d65293
ULOCK-OP op=trylock addr=0x000005e87ba05940 tid=0x307 caller=…6bb00d05
… (repeating, both tids, same addr 0x5e87ba05940)
:28997  [darling-mldr] SIGAUDIT-DELIVER: sig=5 rip=0x5e86d2675b8 … si_code=1
```

So immediately before the int3 the CPU was **not** in the CHECK function: two
threads (host tids 0xb03 and 0x307) were ping-ponging `trylock`/`unlock` on the
same lock word `0x5e87ba05940`. The last non-ULOCK activity before the spin
(`grep -v ULOCK` over :1–:29017) was at :14704, the rebind probe itself:

```
:14704  ULOCK-SLOT-TARGET first_fw_caller op=trylock caller=0x…d201864 caller_mod=…Google Chrome for Testing Framework caller_off=0x1862864 slot_got=fw+0xf1a3100@0x…ab42100 slot_value=0x…a9b3660 stub=fw+0xdbbeffc target_mod=/usr/lib/system/libsystem_kernel.dylib target_sym=os_unfair_lock_unlock target_off=0x43660 class=foreign-export(libsystem_kernel) rebind=platform-os_unfair_lock0x…ce6be0
```

then (:14705, :23009) two `[migprobe] deliver id=4916` lines, and after that
only ULOCK spin until the SIGAUDIT-DELIVER at :28997. There are **no
dyld-trace / syscall lines** in the last ~14 000 lines — the guest is past dyld
and past syscalls, busy-waiting on the lock that the rebind now routes to the
platform `os_unfair_lock_unlock`. The crash thread is host_tid 101230
(0x18b6e); the two spinners (0xb03, 0x307) are *other* threads.

Note on unlock counters: the dispatch's 3800/7087 unlock counters are **not
greppable** in canon-12061.log. The only lock figures quotable with exact
sources are the ULOCK-OP lines above and the `lock word @0x7fffffdff900 …
(ok=1111 …)` line :29046.

---

## 2. Disassembly of the window CFT+0x18C8500..0x18C85C0

Containing function prologue at CFT+0x18C8290
(`pushq %rbp; movq %rsp,%rbp; pushq %r15/%r14/%r13/%r12/%rbx`). The crash
window:

```
18c8501: movq -0x70(%rbp),%rsi ; shlq $0x4,%rsi ; callq 0x4980 ; jmp 0x18c8478
18c8513: movq -0x60(%rbp),%rax ; shlq $0x4,%rax ; je 0x18c8533
18c851d: leaq -0x10(%r14),%rcx ; movq %rcx,%rdx ; addq %rax,%rdx ; je 0x18c85f5
18c8533: movq $0x0,-0x60(%rbp)
18c853b: movq -0x58(%rbp),%rsi ; shlq $0x4,%rsi ; movq %r14,%rdi ; callq 0x4980
18c8550: movl $0x3,%r13d ; jmp 0x18c841b
18c855b: leaq 0xe5a181e(%rip),%rdi  ## 0xfe69d80 ; callq 0xdbbf050 ; testl %eax,%eax ; je 0x18c82ab
18c856f: leaq 0xd66df48(%rip),%rdi  ## 0xef364be ("%s failed to broadcast")
18c8578: movq %rax,%r14 ; cmpb $0x1,-0x38(%rbp) ; jne 0x18c859e
18c8581: cmpb $0x0,-0x39(%rbp) ; jns 0x18c859e
18c8587: movq -0x50(%rbp),%rdi ; movabsq $0x7fffffffffffffff,%rsi ; andq -0x40(%rbp),%rsi ; callq 0x4980
18c859e: leaq 0xe5da5bb(%rip),%rdi  ## 0xfea2b60 ("inItemDelete")
18c85a5: callq 0xdb6b721
18c85aa: movq %r14,%rdi ; callq 0xdbbefd8
18c85b2: callq 0x53258a0            <-- reached from je 0x18c85b2 @18c82e7
18c85b7: int3
18c85b8: ud2                       <-- CRASH rip (genuine SIGILL)
18c85ba: leaq 0xd66deb3(%rip),%rdi ## 0xef36474 ("%s failed to acquire mutex")
```

The `int3;ud2` at 0x18C85B7/B8 is Chromium's `IMMEDIATE_CRASH()` low-level trap.
It is reached from a `CHECK`-style branch:

```
18c82c0: leaq 0xe5da899(%rip),%rdi ## 0xfea2b60 ("inItemDelete")
18c82c7: callq 0xdb6b540            ; predicate, returns eax
18c82cc: testl %eax,%eax ; je 0x18c82ab   (early-out, no crash)
18c82d0: leaq 0xd2d5f85(%rip),%rsi ## 0xeb9e25c ("kern.osproductversion")
18c82d7: leaq -0x50(%rbp),%r14
18c82db: movq %r14,%rdi
18c82de: callq 0x18c8650           ; sysctl-style parse of kern.osproductversion
18c82e3: cmpb $0x0,-0x38(%rbp)
18c82e7: je 0x18c85b2              ; if byte==0 -> callq 0x53258a0 -> int3;ud2
```

Three more `je 0x18c85b7` sites at 0x18C8396 / 0x18C83D9 / 0x18C8406 fire the
same trap from `testb %al,%al` after `callq 0xdca3b0` predicates. So the
function is a chain of `CHECK`s; the one that fires is selected by which
predicate returned false.

### Where rax=0x100000000 and rdi (lock word) come from

- **rax=0x100000000**: it is the leftover immediate of the predicate at
  `0xdca3b0`, which begins `movabsq $0x100000000,%rax` and is called repeatedly
  inside this function (`callq 0xdca3b0` at 0x18C8396/0x18C83D2/0x18C83FF …).
  The predicate is a char/escape classifier over a string; `0x100000000` is a
  flag bit it returns in rax. At the crash rax still holds that value — it is
  **not** the CHECK's own argument, just a stale register.
- **rdi=0x7fffffdff935** is a stack address (`rsp=0x7fffffdff8f0`,
  `rbp=0x7fffffdff980`); `rdi = rsp+0x45`. It points into the current stack
  frame, not at the lock word. The "lock word @0x7fffffdff900" line is the
  audit's own dump of `rbx` (`rbx=0x7fffffdff900` = `rbp-0x80`); the four qwords
  there (`00000118000041c0 / 1 / 1 / 0x11800025740`, ok=1111) are frame locals,
  and `0x11800025740` also appears in `r14`. So the "lock word" is a stack slot
  the audit chose to print because `rbx` pointed at it; the CHECK itself is
  about the `kern.osproductversion` byte at `-0x38(%rbp)`, not about that word.

### Same family as the 23.11 pattern 0x1E3A378?

**Same instruction family, different function.** 0x1E3A378 is also `int3;ud2`
(`0x1E3A377: int3; 0x1E3A378: ud2`), i.e. the same `IMMEDIATE_CRASH()` idiom,
and the 23.11 crash also reported `esi ∈ {0x107, 0xbe8b}`. But it sits in a
different function (a `lock; decl (%r13)` refcount-release block around
0x1E3A340, with `__cxa_guard_release`-style calls), ~0x16EA240 bytes away from
0x18C85B8. So: **same crash idiom (`int3;ud2` ImmediateCrash), not the same
CHECK site.** 0x18C85B8 is a distinct `CHECK` in the `kern.osproductversion`
/ item-delete function.

---

## 3. Cross-log: death offset relative to each log's own CFT base

For each log, base = `dyld-trace mh=…Google Chrome for Testing Framework`, and
the death RIP is taken from that log's own `genuine SIGILL` / `FATAL` line.

| log          | date   | rebind? | CFT base        | death RIP        | module_off / site                                   |
|--------------|--------|---------|-----------------|------------------|-----------------------------------------------------|
| lens12b1     | Dec 6  | yes     | 0x26c56b59f000  | 0x26c56ce675b8   | **0x18C85B8** (CFT) — :29022                         |
| canon-12061  | Dec 6  | yes     | 0x5e86b99f000   | 0x5e86d2675b8   | **0x18C85B8** (CFT) — :29044                         |
| lens111      | Dec 5  | no      | 0x3c32c39f000   | 0x3c32b6ec077   | **libsystem_platform.dylib+0x9077** — :14719        |
| lens11e1     | Dec 5  | no(1)   | 0x3f86d359f000  | 0x3f86d28ec077   | **libsystem_platform.dylib+0x9077** — :14720        |

(1) lens11e1 records `ULOCK-SLOT-TARGET … class=foreign-export(libsystem_kernel)`
but **no** `rebind=platform-os_unfair_lock` — the slot rebind did not take in
that run. lens111 has no ULOCK-SLOT-TARGET line at all. Both Dec 5 runs
therefore died at the *un-rebound* site.

`libsystem_platform.dylib+0x9077` is `__os_lock_recursive_abort` (`0x9070:
pushq %rbp; …; 0x9077: ud2`), a deliberate abort-on-bad-lock-locking primitive
with `rax=0x0`. The Dec 6 runs do **not** reach it: with the slot now rebound to
the platform `os_unfair_lock_unlock`, the lock ping-pong no longer aborts there,
execution proceeds further into CFT, and dies on the `kern.osproductversion`
CHECK at CFT+0x18C85B8 with `rax=0x100000000`.

**Conclusion: 0x18C85B8 is a NEW site that appears only after the lens-12
rebind. It is not the lens-11 site.** The rebind moved the front *forward*, from
`__os_lock_recursive_abort` (libsystem_platform) to the CFT CHECK.

---

## 4. Verdict (no fix)

**Which CHECK fails.** Without symbols, from the code and registers: the crash
is the `int3;ud2` `IMMEDIATE_CRASH()` at CFT+0x18C85B8, reached via
`je 0x18c85b2` at 0x18C82E7 when the byte at `-0x38(%rbp)` is zero, in a function
that first parses `kern.osproductversion` (sysctl) through `0x18C8650` and
branches on `inItemDelete` (`0xfea2b60`) via predicate `0xdb6b540`. The failing
predicate is one of the `CHECK`s in this function (the `kern.osproductversion`
parse result, or one of the `0xdca3b0` char-classifier checks that also `je` to
the same trap). rax=0x100000000 is a stale predicate immediate, not an argument;
rdi/rbx point into the stack frame, not at a real lock. So the CHECK is **a
`kern.osproductversion` / item-delete consistency check inside CFT**, not a lock
operation — even though the threads were spinning on a lock just before.

**Does rebind let execution go further than before?** **Yes.** Lens-11 (no
rebind) died at `__os_lock_recursive_abort` (libsystem_platform+0x9077,
rax=0x0). After the lens-12 rebind the lock no longer aborts there and the front
advances into CFT, to CFT+0x18C85B8. The lesson "front did not move" must be
corrected: **the front is measured by the death site in the log, not by rc.**
Both runs end with `WRAPPER_RC=132` (128+SIGILL) and `SNAP windows=0`, so rc is
identical and hides the advance; the death *site* is what moved
(libsystem_platform+0x9077 → CFT+0x18C85B8).

**Minimal direction for a candidate fix (next lens step).** The CHECK is a
CFT-internal `kern.osproductversion` / item-delete consistency check. The next
lens should determine *which* predicate byte is zero at `-0x38(%rbp)` by reading
the `kern.osproductversion` sysctl value the guest sees (the `0x18C8650` parse)
and comparing it with what CFT expects — i.e. reproduce the sysctl
`kern.osproductversion` in the guest and check whether the parse yields the empty
/ wrong version that trips the `je`. No code change is proposed here; this is
the measurement the next lens step should take.