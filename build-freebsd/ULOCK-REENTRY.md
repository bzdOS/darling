# ULOCK-REENTRY — lens-9 trace of the os_unfair_lock recursive re-entry

Analysis only, no fix. Source log:
`$DARLING_BUILD_DIR/chrome-wl-guardverify7.log` (15278 lines,
sha256 `f044fe6cc6edc7b066ca5e32dfab998906cefae8ec7cf03d0e06b7196afc25a4`),
provenance `git_head=d7407dc79` (line 2). The front has moved to this
os_unfair_lock re-entry abort (launch: `STAGING end / GUEST-EXEC pid=68403 t=48s`).

## Log citation (lines 14808-14809)

```
14808: ULOCK-RECURSIVE lock=0xea6cf6047a0 self=0x307 first_caller=0xea6bfe8ce22 current_caller=0xea6be8e5547
14809: [darling-mldr] genuine SIGILL (ud2, not a patched trampoline) at libsystem_platform.dylib+0x8197 rip=0xea6be8eb197 rax=0x0
```

Supporting lines (14810-14815):

```
[darling-mldr] lock word @0xea6cf6047a0: 0000000100000307 47fdb74bd72e0223 38a47a0e11481b77 0000000000000000 (ok=1111 rdi=0x307)
[darling-mldr] reentry: host_tid=288161 guest_pid=70934 rsp=0x7fffffdfd6e0
[darling-mldr]   stack[1] 0xea6be8e5230 libsystem_platform.dylib+0x2230
[darling-mldr]   stack[3] 0xea6be8eb5b8 libsystem_platform.dylib+0x85b8
[darling-mldr]   stack[6] 0xea6be4fe4c0 libsystem_c.dylib (data)+0x34c0
[darling-mldr]   stack[27] 0xea6be8e5547 libsystem_platform.dylib+0x2547
```

## Load bases in this run

- Chrome framework image: base `0xea6bf59e000`
  (dyld trace: `mh=0xea6bf59e000 Google Chrome for Testing Framework`).
- libsystem_platform.dylib: base `0xea6be8e3000`
  (derived from the death RIP `0xea6be8eb197` minus module offset `0x8197`,
  where `__os_unfair_lock_recursive_abort` sits at `0x8190`).

## Frame resolution

### first_caller = 0xea6bfe8ce22  (first acquisition, never released)

- `0xea6bfe8ce22 − 0xea6bf59e000 = 0x8eee22`
- Chrome framework, run-once init function at `0x8eee10`:
  `0x8eee16 leaq 0x100667a0, %rdi` (lock word at ChromeFW+0x100667a0),
  `0x8eee1d callq os_unfair_lock_trylock`,
  `0x8eee22 testb %al, %al`  ← return site of the trylock.
- So `first_caller` is the trylock return site inside ChromeFW `0x8eee10`:
  the first successful acquisition of the run-once guard lock
  (ChromeFW+0x100667a0) by thread 0x307. No `ULOCK-OP op=unlock` for this
  address appears in the 204-op history of this run, and
  the lock word at abort time is `0000000100000307` (owner 0x307, count 1),
  so the first acquisition was never released before re-entry.

### current_caller = 0xea6be8e5547  (recursive re-entry)

- `0xea6be8e5547 − 0xea6be8e3000 = 0x2547`
- libsystem_platform.dylib, `_os_unfair_lock_lock_with_options` (starts `0x2440`):
  `0x2542 callq __os_unfair_lock_lock_slow`,
  `0x2547 addq $0x70, %rsp` (return address of the call at `0x2542`).
- So `current_caller` is the return site inside
  `_os_unfair_lock_lock_with_options+0x107`, i.e. the caller of the slow path
  `__os_unfair_lock_lock_slow` (0x20a0) on the recursive re-entry. The slow
  path observes `OS_ULOCK_IS_OWNER` for tid 0x307 and aborts with ud2 at
  `__os_unfair_lock_recursive_abort+0x7` (platform+0x8197).

## Verdict

The recursion is **Chromium FW's**, not a guest libSystem defect:

- The lock (`ChromeFW+0x100667a0`) is the run-once guard of ChromeFW `0x8eee10`,
  acquired first by `ChromeFW+0x8eee22` (thread 0x307) and re-entered by the
  same thread through `ChromeFW+0x161e42` (the spin-then-blocking helper) →
  `_os_unfair_lock_lock_with_options` → `__os_unfair_lock_lock_slow`.
- Under Darwin os_unfair_lock semantics, a second lock of an already-owned lock
  by the same thread is a programmer error and the implementation aborts with
  `__os_unfair_lock_recursive_abort` (ud2) — exactly the `genuine SIGILL
  (ud2, not a patched trampoline)` at `libsystem_platform.dylib+0x8197`
  (log line 14809). This is the standard abort,
  not a Darling-introduced fault; the Darling side correctly delivers it.
- The Darling-side kernel-unlock-export fix (EXIT A now binds to the real
  `_os_unfair_lock_unlock` in libsystem_platform) is already in this build, yet
  the word remains owned by 0x307 at abort, so the missing release is on the
  Chrome init path (the first `0x8eee10` acquisition did not reach its unlock
  at `0x8eee7b`, or took a non-unlocking exit). Naming that trigger is the
  separate fix-lens; this lens only resolves the frames.

## Check

```
# md5 of the log (unchanged):
sha256sum $DARLING_BUILD_DIR/chrome-wl-guardverify7.log
# expected: f044fe6cc6edc7b066ca5e32dfab998906cefae8ec7cf03d0e06b7196afc25a4

# frame resolution:
# ChromeFW base 0xea6bf59e000:  first_caller 0xea6bfe8ce22 -> 0x8eee22
# platform base 0xea6be8e3000: current_caller 0xea6be8e5547 -> 0x2547
llvm-objdump -d --start-address=0x8eee10 --stop-address=0x8eee30 "$CHROME_FW"
llvm-objdump -d --start-address=0x2538 --stop-address=0x254a "$PLAT"
```
where `CHROME_FW` is the Chrome framework binary and `PLAT` is
`$DARLING_OVERLAY/usr/lib/system/libsystem_platform.dylib`.