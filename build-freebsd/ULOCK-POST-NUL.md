PROVENANCE git_head=3f78c9c1a300cb350f5f8381b86b3a0fd492a668 overlay_libsystem_kernel_md5=74608959968d0347cf24c28d6dad4a39

# ULOCK-POST-NUL — lens-16: the front after the CFT+0x18C85B8 death is gone

Lens-16. **Measurement only, no fix in this branch.** Lens-15
(COPYOUT-STRING-NUL.md) fixed `copyout_string` to report `strlen+1`; the
`kern.osproductversion` CHECK at CFT+0x18C85B8 no longer fires. The same
build (canon run `chrome-sr-osprobe2`, PROVENANCE above: `git_head=3f78c9c1a3`,
`libsystem_kernel.dylib` md5 `74608959968d0347cf24c28d6dad4a39`) now runs past
the old CHECK site (GUEST-EXEC, ~49 s) and dies at a **new, different** front.
This note names that front and nothing else; the fix is the next lens.

## 1. The new front (verbatim from the canon log)

`build/chrome-sr-osprobe2-crash.txt`, line 2 (`ABORT`), verbatim frames:

```
ABORT osprobe2 rc=132 frames=libsystem_platform.dylib+0x2cc5=__os_unfair_lock_lock_slow+0x285
  > libsystem_platform.dylib+0x2ec7=_os_unfair_lock_lock_with_options+0x107
  > ChromeFW+0x161e42 > ChromeFW+0x9ee2 > ChromeFW+0x95c2900 > ChromeFW+0x95975b4
  > ChromeFW+0x959969b > ChromeFW+0x401b62f > ChromeFW+0x400cd13 > ChromeFW+0x12636de
  > ChromeFW+0x12630e7 > ChromeFW+0x230ff48[../../base/threading/thread.cc]
  > ChromeFW+0x230fd2d > ChromeFW+0xc81088
  > libsystem_pthread.dylib+0x23c5=__pthread_start+0x175
  > libsystem_pthread.dylib+0x18e73=_thread_start+0xf str=none
```

- `rc=132` (128+4, `SIGILL`), `str=none` (no `strerror` text on the abort).
- Top frame `__os_unfair_lock_lock_slow+0x285` is the slow path of an
  `os_unfair_lock`; it is reached from `_os_unfair_lock_lock_with_options+0x107`
  and then `ChromeFW+0x161e42`. The crashing thread is a `pthread` start
  (`_thread_start` -> `__pthread_start`), i.e. a Chrome worker thread, not the
  main thread.

## 2. The lock word and the ULock traffic (verbatim from the same line)

The `stderr=` field on the same `ABORT` line records the recent ULock ops on a
single word, `addr=0x000031f121c05940`:

```
ULOCK-OP op=unlock   addr=0x000031f121c05940 tid=0x0000000000000307 caller=0x000031f10ff65293
ULOCK-OP op=trylock  addr=0x000031f121c05940 tid=0x0000000000000d03 caller=0x000031f111d00d05
ULOCK-OP op=trylock  addr=0x000031f121c05940 tid=0x0000000000000307 caller=0x000031f111bb7717
ULOCK-OP op=unlock   addr=0x000031f121c05940 tid=0x0000000000000d03 caller=0x000031f111baa634
ULOCK-OP op=trylock  addr=0x000031f121c05940 tid=0x0000000000000307 caller=0x000031f111d00d05
...
ULOCK-OP op=trylock  addr=0x000031f121c05940 tid=0x0000000000000d03 caller=0x000031f111ba8d97
```

Two tids contend on the same word: `0x307` and `0xd03`, alternating
`trylock`/`unlock`. The word is **not** the old recursive-abort lock
(`_runtimeLock 0x2fb8720960d8` in ULOCK-BISECT.md) and the top frame is
`lock_slow+0x285`, not the old `lock_slow+0xfa` -> `__os_unfair_lock_recursive_abort+0x7`
chain. So this is a **different** lock site, not a recurrence of the old ulock
death: the word is a plain (non-recursive) unfair lock, and the crash is the
slow path spinning/aborted on it, with no lock-word corruption visible in the
recorded ops (both tids issue balanced trylock/unlock on the same address).

## 3. What is NOT claimed here

- No fix is attempted in this branch. The `ULF_NO_ERRNO` / `__ulock_wait`
  return-value handling is the next lens's measurement and fix.
- Whether the word is "broken" (owner/recursion state) is not decided from the
  ULock-op trace alone; the trace shows balanced ops, so corruption is not
  evidenced. Naming the exact owner requires the next lens's probe.

## 4. Reproduction

```
CHROME_APP=$DARLING_CHROME_APP \
  sh build-freebsd/chrome-sr-batch.sh osprobe 2 150
# canon log: $DARLING_BUILD_DIR/chrome-sr-osprobe2.log (PROVENANCE line 1)
# crash:    $DARLING_BUILD_DIR/chrome-sr-osprobe2-crash.txt line 2 (ABORT)
```

Goal gate after the run (not met by this build): the window frame
`/var/tmp/p1522-frame.png` is 6004 bytes (< 20000), so the Chromium window is
not yet drawn -- the front above is what holds it.