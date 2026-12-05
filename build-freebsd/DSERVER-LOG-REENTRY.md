# dserver-RPC log-path reentry — probe (no fix)

Probe only. No code changed. Base: local trunk `pr-arm64` after lens-8.
Question: does the psynch_mutexwait/drop failure path re-enter itself through the
abort/backtrace logger, and how deep does the existing canon log show it.

## 1. Server side (guest kernel-emulation, `libsystem_kernel`)

The psynch syscalls call the dserver RPC and, on a negative status, log through
`__simple_abort_note` and then `__simple_abort`:

- `.../xnu_syscall/bsd/impl/psynch/psynch_mutexwait.c:14`
  `int ret = dserver_rpc_psynch_mutexwait(mutex, mgen, ugen, tid, flags, &retval);`
- `.../psynch/psynch_mutexwait.c:20` `__simple_abort_note("psynch_mutexwait", ret);`
- `.../psynch/psynch_mutexdrop.c:12` `int ret = dserver_rpc_psynch_mutexdrop(...)`
- `.../psynch/psynch_mutexdrop.c:15` `__simple_abort_note("psynch_mutexdrop", ret);`

`__simple_abort_note` itself does NOT take a lock — it formats and writes to fd 2:

- `.../common/simple.c:580` `void __simple_abort_note(const char* what, long code) {`
- `.../common/simple.c:582` `int len = __simple_sprintf(buf, "ABORT-MARKER: %s failed code=%ld (aborting)\n", ...)`
- `.../common/simple.c:584` `LINUX_SYSCALL(__NR_write, 2, buf, len);`
- `.../common/simple.c:585` `__simple_abort();`

`__simple_abort` is where the lock is taken — it resolves its caller with `dladdr`:

- `.../common/simple.c:649` `void __simple_abort(void) {`
- `.../common/simple.c:657` `if (dladdr(ret, &info)) {`
- `.../common/simple.c:588-597` the file declares `extern int dladdr(...)` and notes
  "libdyld is loaded before libsystem_kernel".

The other log path, the RPC printf hook, does NOT call `dladdr` and takes no lock;
it is a plain vsnprintf + write:

- `.../linux_premigration/resources/dserver-rpc-defs.c:109` `void __dserver_rpc_hooks_printf(const char* format, ...)`
- `.../dserver-rpc-defs.c:116` `__simple_vfprintf(printf_file, format, args);`
- `.../common/simple.c:422` `void __simple_vfprintf(int fd, const char* format, va_list args)`
- `.../common/simple.c:424` `__simple_vsnprintf(buffer, sizeof(buffer), format, args);`
- `.../common/simple.c:425` `LINUX_SYSCALL3(__NR_write, fd, buffer, __simple_strlen(buffer));`

So the reentry is not in `__simple_vfprintf` (the SEGV site, `libsystem_kernel+0x40f09`
= `___simple_vfprintf+0x19`); it is in the abort/backtrace path that runs after the
failed psynch RPC and calls `dladdr` while the dyld lock is already held.

## 2. Guest side (`libdyld` + `libsystem_pthread`)

`dladdr` takes the dyld global lock, which is a pthread mutex, whose slow path is a
psynch RPC — the same psynch service the outer frame is failing on:

- `.../dyld/src/dyldAPIsInLibSystem.cpp:1621` `int dladdr(const void* addr, Dl_info* info)`
- `.../dyldAPIsInLibSystem.cpp:1628` `DYLD_LOCK_THIS_BLOCK;`
- `.../dyld/src/dyldLock.h:50` `#define DYLD_LOCK_THIS_BLOCK  LockHelper _dyld_lock;`
- `.../dyld/src/dyldLock.cpp:31` `static pthread_mutex_t sGlobalMutex = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;`
- `.../dyld/src/dyldLock.cpp:47` `void dyldGlobalLockAcquire()`
- `.../dyld/src/dyldLock.cpp:49` `pthread_mutex_lock(&sGlobalMutex);`
- `.../libpthread/src/pthread_mutex.c:714` `bool firstfit = _pthread_mutex_is_firstfit(mutex);`
- `.../libpthread/src/pthread_mutex.c:770` `updateval = __psynch_mutexwait(mutex, newseq.lgenval, newseq.ugenval, oldtid, mutex->mtxopts.value);`
- `.../libpthread/src/pthread_mutex.c:784` `_pthread_mutex_fairshare_lock_slow(pthread_mutex_t *mutex, bool trylock)`

Cycle: `dladdr` → `LockHelper` → `dyldGlobalLockAcquire` → `pthread_mutex_lock` →
firstfit slow → `__psynch_mutexwait` → dserver RPC → (on failure) `__simple_abort_note`
→ `__simple_abort` → `dladdr` → …

## 3. Nesting measured from the existing canon log (no rerun)

Source: `$DARLING_BUILD_DIR/chrome-wl-canon-1205.log`, SEGV at line 477439,
`fatal stack:` block lines 477446-477472 (26 frames), first `vmmap:` at 477473.

Command and result:

```
awk 'NR>=477447 && NR<=477472' chrome-wl-canon-1205.log > /tmp/fs.txt
# frames: 26
grep -c 'libsystem_kernel.dylib+0x4164d' /tmp/fs.txt   -> 2
grep -c 'libdyld.dylib+0x3edf'       /tmp/fs.txt       -> 2
grep -c 'libsystem_kernel.dylib+0x48bdf' /tmp/fs.txt   -> 2
```

The 11-frame unit `kernel+0x48bdf → pthread+0xf30f → +0x10362 → +0x10a9c →
dyld+0x74d0 → +0x74b1 → +0x7505 → +0x3edf → kernel+0x4164d → +0x415fe → +0x5855e`
recurs **2 times** between the SEGV line and the bottom of the stack (the second
copy is cut at `kernel+0x4164d`, i.e. the "second nested lock" of lens-8). No
`repeat`/`nested` string is printed by the log itself; the count is by frame marker.

After the SEGV the log shows the abort storm (`ABORT-MARKER: psynch_mutexdrop failed
code=-111 (aborting)` repeated) and then `FATAL signal 6` / `ABORT-CALLER` /
`GUEST-EXIT status=0x100`.

## 4. Narrow one-line fix proposal (NOT implemented)

Add a thread-local reentry guard in `__simple_abort` so the second entry skips the
`dladdr` resolution and prints the raw return address instead:

```c
static __thread int in_abort;   /* one line: guard */
if (!in_abort) { in_abort = 1; if (dladdr(ret, &info)) { ... } in_abort = 0; }
```

Equivalent one-liner alternative: drop `dladdr` from the abort log path entirely and
print `module=?` plus the raw address (the head already maps raw addresses by base).
Either keeps the psynch failure from re-entering the dyld lock. Not applied here.