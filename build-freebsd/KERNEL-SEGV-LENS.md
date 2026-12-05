# kernel-segv-lens — lens-8: death of the canon run after lens-7

Lens, no fix. Source log: `$DARLING_BUILD_DIR/chrome-wl-canon-1205.log`
(478895 lines). PROVENANCE at `:2` — `git_head=d4a920205802bb4332e9dd5f169d80c657606dd3`,
matches the local trunk this branch is cut from. Wrapper `:1`
`WRAPPER_START=1796465014 timeout=120`.

Symbols below are `llvm-nm -n` over the installed overlay dylibs in
`$DARLING_OVERLAY/usr/lib/system/`; the log's own `vmmap:` lines name the same
files under `/tmp/darling-local-overlay/...`, so image bases are the log's, the
offsets are the overlay's.

## 0. Lens-7 front is gone

The lens-7 CHECK site no longer fires: `grep -c 'CHECK-SITE\|ud2-genuine\|0x18C85B8'`
over the log is `0`. Death moved to the timeout boundary (below).

## 1. SEGV_ACCERR addr=0x3224cb9dbe4c — decode

`:477439` `FATAL signal 11 (code=2) at addr=0x3224cb9dbe4c`; code=2 is
`SEGV_ACCERR` (access-permission, not a wild pointer). The faulting `rip`
`:477441` `rip=0x00003224b99b0f09`, and `:477448`
`at libsystem_kernel.dylib+0x40f09`.

`0x40f09` = `___simple_vfprintf+0x19` (`llvm-nm -n`). The instruction at that
offset is `movl %edi, -0x214(%rbp)` (bytes `89 bd ec fd ff ff`, confirmed by the
log's own `SEGV-SITE-PROBE: ... ins=8948fffffdecbd89` at `:477491`). With
`:477443` `rbp=0x00003224cb9dc060`, the store target is
`rbp-0x214 = 0x3224cb9dbe4c` — exactly the fault address.

That address lies in a `PROT_NONE` guard page, per the log's `vmmap` `:477474`:

> vmmap: 0x3224cb9dbe4c covers 0x3224cb9db000: 3224cb9db000-3224cb9dc000 ---p anon off=0x0

The page is the 0x1000 `---p` region directly below the faulting thread's stack
(`rsp=0x3224cb9dbe20`, same page). So the SEGV is a **stack overflow into the
thread's guard page**, not a bad data pointer: `___simple_vfprintf` was entered
with a `rbp` already inside the guard page and its first stack-slot store
faulted.

The faulting thread is a `WaylandDisplay`-loop thread: the last progress before
death is `:402473 WLPROBE: currentDisplay class=WaylandDisplay`, and the chain
runs through `libdyld` `dladdr` → `LockHelper` → `libsystem_pthread`
`pthread_mutex_lock` (frames below).

## 2. Chain to abort

Kill-stack (`:477715`+), symbolized nearest-symbol:

```
___simple_vfprintf+0x19                       (libsystem_kernel+0x40f09)  <- SEGV, guard page
  <- ___dserver_rpc_hooks_printf+0xbb         (libsystem_kernel+0x456cb)
  <- dserver_rpc_explicit_psynch_mutexwait+0x217 (libsystem_kernel+0x7d897)
  <- dserver_rpc_psynch_mutexwait+0x57        (libsystem_kernel+0x7dc57)
  <- sys_psynch_mutexwait+0x35                (libsystem_kernel+0x58535)
  <- __darling_bsd_syscall+0x32               (libsystem_kernel+0x48bdf)
  <- __pthread_mutex_firstfit_lock_slow+0x48f (libsystem_pthread+0xf30f)
  <- __pthread_mutex_lock_init_slow+0x122     (libsystem_pthread+0x10362)
  <- pthread_mutex_lock+0x6c                  (libsystem_pthread+0x10a9c)
  <- dyldGlobalLockAcquirev+0x10              (libdyld+0x74d0)
  <- LockHelperC2Ev+0x11                      (libdyld+0x74b1)
  <- LockHelperC1Ev+0x15                      (libdyld+0x7505)
  <- dladdr+0xbf                              (libdyld+0x3edf)
  <- ... (repeat, second nested lock) ...
  <- sys_psynch_mutexdrop+0x4e                (libsystem_kernel+0x584de)
```

So the SEGV is incidental to the *death path*: the thread was inside
`dladdr`→dyld global lock→`psynch_mutexwait` (a `dserver_rpc` intercepted
mutexwait) when it overflowed its stack. `___simple_vfprintf` is the
`dserver_rpc` **printf hook** (`___dserver_rpc_hooks_printf+0xbb` calls it) —
i.e. the logging path itself, reached while servicing the mutexwait, is what
touched the guard page. It is not an asl/os_log message formatted at death; it
is the dserver-RPC printf hook logging the psynch operation.

The abort that follows is the guest's own `___simple_abort`, not a wrapper kill.
`:477696` `ABORT-MARKER: abortor module=/usr/lib/system/libsystem_kernel.dylib offset=0x415FE`
and `:477697` `KILL-AUDIT: pid=92243 sig=6 from libsystem_kernel.dylib+0x46cf9`.
`0x415fe` = `___simple_abort_note+0x6e`; `0x41727` (frame 1) = `___simple_abort+0x127`,
whose disassembly ends `callq _sys_kill; ud2` — the guest raises SIGABRT on itself.
`0x46cf9` = `_linux_syscall+0x7` (the kill syscall). The second
`:478010 FATAL signal 6 (code=65537) at addr=0x0` is that self-kill re-entering
the handler; `ABORT-CALLER #0` `:478886`
`addr=0x3224B99BFA60 base=0x3224B9970000 module=...libsystem_kernel.dylib`
= `libsystem_kernel+0x4fa60` = `sys_pthread_kill+0x20`. Frames #4/#5
(`0x42e32`/`0x45ef9`) = `handler_linux_to_bsd+0x262` / `sigexc_handler+0x1a9`,
the signal-exception path. `:478894 GUEST-EXIT pid=92243 status=0x100 t=121s`
(status 0x100 = 256 = exit code 1).

## 3. SIGABRT: guest watchdog or wrapper timeout?

Guest self-abort. The `abortor` is `libsystem_kernel+0x415FE`
(`___simple_abort_note`) reached from the guest's own psynch/printf path, and the
kill is `sys_kill(getpid(), 6)` inside `___simple_abort` — the guest aborts
itself. The wrapper `timeout=120` (`:1`) had not expired at the abort: the
`ABORT-MARKER`/`FATAL signal 6` sequence is at `:477235`–`:478010`, and
`GUEST-EXIT t=121s` is the guest's own exit status `0x100` recorded by the
launcher, not a wrapper `rc=124`. The `t=121s` sitting on the 120s boundary is
coincidence: the guest ran ~121s of wall time and aborted itself; the wrapper
reaper never fired (no `rc=124`, no `WRAPPER_DURATION` kill line). The
`psynch_mutexwait/drop failed code=-111` storm (`-111` = `ESRCH`) before the
abort is the guest's dserver-RPC mutex layer losing its lane as the thread
overflows — a symptom of the same wedged mutex/stack state, not the cause.

## 4. Path reached further than the prior front (citations only)

No `ORDERFRONT-PROBE`/`ORDERFRONT-SNAP` in the log (`grep -c` = `0`): no window
front yet. But the run got past the lens-7 CHECK site and through the Wayland
setup the earlier front never reached:

- `:307584` `[wayland_ifaces] wl_registry_interface dlsym=0x83effe8e0 name=0x83eff38f8(wl_registry) mc=1 methods=0x83effe890 ec=2 events=0x83effe8b0` — registry bind.
- `:308571` `WLPROBE: WaylandWindow init+surface hooked`.
- `:307969` `WLPROBE: currentDisplay class=WaylandDisplay` — first of 15 `currentDisplay` cycles; last at `:402473`, all `class=WaylandDisplay`.

The new dated front line goes to PLAN under a separate sync dispatch; this lens
records only the citations.

## Not measured / not done

- No re-run: the existing log closes the chain end to end, so the one permitted
  re-run was not spent.
- The exact Chrome-side caller of `dladdr` (which Chrome frame asked for the
  symbol) is not in the log — the kill stack bottoms out in `libdyld`/`pthread`,
  the Chrome frames are not walked. Not measured.