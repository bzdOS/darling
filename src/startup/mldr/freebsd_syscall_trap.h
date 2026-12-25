/*
 * freebsd_syscall_trap.h — FreeBSD-only macOS syscall interception via SIGSYS.
 *
 * purpose:    Expose setup_macos_syscall_trap() for mldr.c to call before
 *             start_thread() hands control to the Mach-O entry point.
 * sideEffects: None on Linux (entire file is guarded by #ifdef DARLING_FREEBSD).
 */

#pragma once

/*
 * Entry points the guest calls directly (elfcalls) - the fork child among them (sys_fork closes and
 * recreates its RPC socket and lifetime pipe). The guest may reach them with rsp not 16-byte aligned;
 * host libc then faults on an aligned SSE store (movaps in vfprintf: #GP, delivered as SIGBUS at the
 * instruction). force_align_arg_pointer realigns the stack on entry.
 */
#if defined(__x86_64__)
#define MLDR_GUEST_ENTRY __attribute__((force_align_arg_pointer))
#else
#define MLDR_GUEST_ENTRY
#endif

#ifdef DARLING_FREEBSD

#include <stddef.h> /* size_t */
#include <stdint.h> /* uintptr_t */

/*
 * purpose:   Install a SA_SIGINFO SIGSYS handler that translates macOS BSD
 *            syscall numbers (class 0x2000000) to FreeBSD native syscalls and
 *            emulates them in-handler, then resumes the faulting instruction.
 * input:     none
 * output:    none
 * sideEffects: Registers a process-wide SIGSYS handler; sets SA_ONSTACK so
 *              the handler runs on an alternate signal stack (avoids clobbering
 *              the Mach-O stack).
 */
void setup_macos_syscall_trap(void);

/*
 * purpose:   Register an alternate signal stack for the CALLING thread, so the
 *            SA_ONSTACK handlers installed by setup_macos_syscall_trap() can
 *            run on threads created after it. sigaltstack(2) is per-thread, so
 *            the initial thread's registration covers only that thread; guest
 *            threads (libdispatch workers, pthreads) must call this from their
 *            entry point — see darling_thread_entry in elfcalls/threads.c.
 * input:     none
 * output:    0 on success, -1 on failure (reported to stderr; the thread stays
 *            runnable, but a raw-syscall trap on it will crash).
 * sideEffects: Maps a per-thread stack and registers it via sigaltstack().
 */
int mldr_setup_thread_signal_stack(void);
/* Unmaps that stack for a thread that is ending; it must run on another stack with every signal blocked */
void mldr_release_thread_signal_stack(void);

/* The guest's _exit, from its trap or through elfcalls: mldr's own duties, then _exit(2) with the low 8 bits. */
_Noreturn void mldr_guest_exit(int status);

/*
 * purpose:   Count a signal about to reach a guest handler on the calling thread, the server's
 *            stop and call requests (from_server) apart from the guest's own signals.
 */
void mldr_count_signal(int from_server);

/* elfcalls signal_counts: (server requests << 32) | guest signals of the calling thread. */
MLDR_GUEST_ENTRY uint64_t mldr_signal_counts(void);

/* elfcalls host_getpid, host_gettid, host_hold_signals and host_release_signals: what a server
 * call of the guest needs from the host, with no trap. Safe in a signal handler. */
MLDR_GUEST_ENTRY int mldr_host_getpid(void);
MLDR_GUEST_ENTRY int mldr_host_gettid(void);
MLDR_GUEST_ENTRY uint32_t mldr_host_hold_signals(void);
MLDR_GUEST_ENTRY void mldr_host_release_signals(uint32_t held);

/* elfcalls host_clock_gettime: the host clock read in the calling thread. Linux clock id;
 * 0 or -(Linux errno). Safe in a signal handler; timespec must be writable. */
MLDR_GUEST_ENTRY int mldr_host_clock_gettime(int linux_clockid, void *timespec);

/* The commpage word holding the host's boot time, NULL until commpage_setup() has filled it.
 * Rewritten when a reading of the wall clock shows the clock was stepped. */
extern uint64_t *mldr_boottime_usec_slot;

/*
 * purpose:   Make the first use of the host clock before any guest code runs: the vDSO
 *            maps its data then (it opens a device for that) and the symbols get bound,
 *            neither of which may happen later inside a guest signal handler.
 */
void mldr_host_clock_prepare(void);

/*
 * purpose:   Deliver a signal to a guest handler the way a kernel does, with no
 *            mldr frame live under it. A signal taken on mldr's own signal stack
 *            is finished with sigreturn(2) first: the interrupted context, data and
 *            any interrupted mldr frames move to the stack the handler runs on (the
 *            interrupted guest stack, or the guest's sigaltstack when sa_onstack is
 *            set and one exists), and uctx is rewritten to run fn there. fn's return
 *            ends in a sigreturn(2) of the saved context, so a handler that leaves
 *            by siglongjmp leaves nothing behind.
 * input:     uctx — native ucontext_t of the signal; sa_onstack — guest asked SA_ONSTACK;
 *            fn — runs the guest handler with a copy of data[len] and folds its edits
 *            into the contexts it is given; data must not point into itself. trapped,
 *            when the signal cut mldr's own frames, is the guest's trap frame under
 *            them (rip already past the trapping instruction), else NULL. Registers
 *            written there are the ones the guest resumes with, except those the
 *            system call itself returns.
 *            free_top — NULL, or a uc_stack inside data: filled when the handler
 *            goes to the guest's signal stack (see MLDR_UC_STACK_FREE_TOP).
 * output:    1 — uctx now leads to fn: return from the signal handler without touching
 *            it; 0 — the signal was not on mldr's stack and fn has already run.
 */
struct linux_stack_compat;
int mldr_deliver_guest_signal(void *uctx, int sa_onstack,
                              void (*fn)(void *data, void *interrupted, void *trapped),
                              void *data, size_t len, struct linux_stack_compat *free_top);

#if defined(__x86_64__)
/*
 * purpose:   Rewrite the fixed-signature raw-Linux-syscall trampolines
 *            (the generic `mov eax,[rsp+8]; syscall; ret` thunk and the
 *            `mov eax,15; syscall` rt_sigreturn stub) inside an already-
 *            mapped, executable dyld image from `syscall` (0F 05) to `ud2`
 *            (0F 0B). See the raw-Linux-ABI section of freebsd_syscall_trap.c
 *            for why SIGSYS cannot reliably catch these: most low Linux
 *            syscall numbers collide with real, implemented FreeBSD
 *            syscalls at the same number, so the FreeBSD kernel runs its
 *            OWN syscall instead of ever raising SIGSYS.
 * input:     base — start of a mapped, page-aligned-or-not EXEC segment;
 *            size — length of that segment's file-backed content.
 * output:    none
 * sideEffects: Temporarily adds PROT_WRITE to the pages covering [base,
 *              base+size) via mprotect(), then restores the original
 *              (execute-only) protection. Logs to stderr if a signature is
 *              found a suspicious number of times (0 is not logged: not
 *              every EXEC segment contains these trampolines).
 */
void mldr_patch_linux_raw_syscalls(void *base, size_t size, const char *image_name);

/*
 * purpose:   Register a guest image mapping in mldr's image registry and arm
 *            any MLDR_TRAP_AT/MLDR_TRAP_RESUME_AT sites that name it. The mmap
 *            syscall trap calls this for dyld-mapped images; mldr calls it
 *            directly for dyld itself because dyld is mapped by loader.c, not
 *            by a guest mmap syscall.
 * input:     base/size — mapped range; fd — backing fd (for path lookup via
 *            F_KINFO, -1 if unavailable); executable — PROT_EXEC;
 *            name — image name for trap matching and address resolution
 *            (NULL to derive from fd via F_KINFO).
 * output:    none.
 * sideEffects: appends to image registry, logs when MLDR_LOG_MAPPINGS is set,
 *              may plant ud2 traps in executable images.
 */
void mldr_register_image_mapping(void *base, size_t size, int fd, bool executable, const char *name);

/*
 * purpose:   Resolve an address to "<image>+0x<offset>" — the form
 *            llvm-nm/llvm-objdump answer directly. Covers mldr's own image
 *            (trap dispatch sites, rt_sigaction callers) plus every guest
 *            image registered via mldr_register_image_mapping(). Shared
 *            with sigaction_translate.c's SIGTRAP audit (Control #148
 *            step 27: DELIVER names the handler, DEATH names resetter).
 * input:     addr — address to resolve; out/outsz — caller's buffer.
 * output:    out, always NUL-terminated ("0x... <unknown>" if unresolvable).
 * sideEffects: first call snapshots mldr's own exec mapping (one
 *              kinfo_getvmmap, cached); later calls are pure lookups.
 */
const char *mldr_describe_addr(uintptr_t addr, char *out, size_t outsz);
#endif /* __x86_64__ */

#endif /* DARLING_FREEBSD */
