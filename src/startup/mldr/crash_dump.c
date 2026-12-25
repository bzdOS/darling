/*
 * crash_dump.c — a guest stack dump that cannot take the process with it.
 *
 * purpose:    Print the interrupted context's stack for a crash handler,
 *             without ever faulting while collecting it. The handler this
 *             exists for re-raises the original signal afterwards; a
 *             diagnostic that dies first replaces a real crash with a
 *             crash inside the diagnostic and loses the whole dump.
 * input:      see crash_dump.h.
 * output:     Lines on stderr, one per word, in the
 *             `[gstack+NNNN] 0xVVVVVVVVVVVVVVVV` shape that every crash-log
 *             reader (build-freebsd/decode-crash.py) already parses. Slots
 *             that are not safely readable are printed as `(unreadable)`
 *             rather than skipped, so the dump is always as long as it was
 *             asked to be and the gaps are visible instead of inferred.
 * sideEffects:
 *   - Installs SIGSEGV/SIGBUS handlers for the duration of each guarded read
 *     and restores the previous ones afterwards.
 *
 * Why the unguarded walk this replaces was fatal
 * ----------------------------------------------
 * It was a plain `for (i = 0; i < 80; i++) print(sp[i])` from the raw
 * interrupted `rsp`, guarded by a clamp against `__mldr_stack_map_base` — a
 * symbol declared `weak` and defined nowhere in the tree, so it linked to 0
 * and the clamp never fired. When the guest faults inside a host mapping,
 * `rsp` often points somewhere the walk cannot read: the fault that motivated
 * this file was `si_code=SEGV_ACCERR`, meaning the address WAS mapped and the
 * access was NOT permitted — a guard page, not a hole. The walk took SIGSEGV
 * inside the handler, never reached its own `fflush`, and the process died of
 * the diagnostic's own fault with zero words written. The header had no
 * `fflush` of its own either, so not even the header survived.
 *
 * Two independent reasons a read is refused here:
 *   1. mincore(2) says the page is not resident in any mapping. It does not
 *      touch the address, so it cannot fault, and it rules out holes and
 *      swapped pages without entering the kernel's fault path at all.
 *   2. mincore's answer is not a permission answer. A `PROT_NONE` page is
 *      resident and mincore reports it present; only touching it separates
 *      "readable" from "mapped and forbidden". So the read itself runs inside
 *      sigsetjmp(3) with a temporary handler that siglongjmp(3)s out.
 *
 * Both are needed: mincore alone still walks into the guard page this file
 * was written for, and the fault guard alone pays a synchronous fault per bad
 * word. Refusal is not limited to faults either — `rsp` is data taken from a
 * context that is already known to be wrecked, so the address is range-checked
 * before any of this; see MLDR_STACK_MAX_ADDR.
 *
 * The jmp_buf is one per process, not per thread, so two threads dumping at
 * the same instant could jump into each other's probe. The failure mode is a
 * slot reported `(unreadable)` that was not — a wrong line in a dump printed
 * while the process is already dying — and it costs one sigaction pair per word
 * to paper over with a lock, which is a bad trade in a crash path.
 */

#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include "crash_dump.h"
#include "trap_log.h"

/* Top of the x86_64 user address space on both hosts this runs on (Linux and
 * FreeBSD both use 0x0000800000000000). A stack pointer above it is not a
 * stack pointer, it is garbage read out of a wrecked context — refuse the
 * whole walk rather than probe the kernel once per word. */
#define MLDR_STACK_MAX_ADDR 0x0000800000000000ULL

/* Where the temporary fault handler jumps back to, and whether a probe read is
 * running. The probe handler is installed only while `dump_probe_active` is
 * 1, and a fault that arrives while it is 0 is not ours — it must not be
 * swallowed, because swallowing a real fault turns it into a loop inside a
 * crash handler. The window is a handful of instructions per word; both
 * signals are still blocked across it, because that is what a signal handler
 * installed from inside one gets. */
static sigjmp_buf           dump_probe_jmp;
static volatile sig_atomic_t dump_probe_active;

/* One probe at a time, process-wide.
 *
 * The probe swaps the process-wide SIGSEGV/SIGBUS disposition and uses the
 * one dump_probe_jmp above, and mldr runs guarded reads on any guest thread
 * (the trap handlers call them on every emulated xchg/call site). Two things
 * went wrong when two threads overlapped, and both end in a SIGSEGV with no
 * handler output at all:
 *   1. A genuine guest fault on another thread, taken while a probe window
 *      was open, was delivered to dump_probe_handler. With the probe flag set
 *      it longjmp'd into the OTHER thread's jmp_buf; with it clear it reset
 *      the disposition to SIG_DFL and re-raised. Either way the mldr crash
 *      handler never ran and the process died of the guest's own fault.
 *   2. Two overlapping probes each "restore the previous handler": the second
 *      one saved dump_probe_handler as its "previous" and put it back last,
 *      leaving the probe handler installed for good.
 * Fix: a spin lock serialises the windows (so exactly one saved disposition
 * exists and is restored), the probe records which thread owns it, and a
 * fault on any other thread is passed to the disposition that was installed
 * before the window opened. That disposition is written down before the probe
 * handler is installed: sigaction(2) hands the old one back only after the new
 * one is in place, and a fault in between found none and died silently. */
static volatile long         dump_probe_owner;   /* the lock: 0 = free, else the owning thread id */
static struct sigaction      dump_probe_prev_segv, dump_probe_prev_bus;

static long
dump_self_tid(void)
{
    long tid = 0;
    /* raw syscall: no TLS, no libthr, safe on a thread whose fsbase is the guest's */
    syscall(SYS_thr_self, &tid);
    return tid;
}

/*
 * purpose:  Catch a fault raised by a probe read, and jump out of it; hand a
 *           fault that is not this thread's probe to the previous handler.
 * input:    signo, si, uctx — as delivered.
 * output:   siglongjmp back into mldr_dump_read_guarded for the owner thread's
 *           probe; otherwise calls the disposition that was installed before
 *           the window opened (or, if that was SIG_DFL/SIG_IGN, the process
 *           dies of the signal it was given).
 * sideEffects: does not return for the owner's probe.
 */
static void
dump_probe_handler(int signo, siginfo_t *si, void *uctx)
{
    if (dump_probe_active && dump_probe_owner == dump_self_tid()) {
        dump_probe_active = 0;
        siglongjmp(dump_probe_jmp, 1);
    }

    {
        const struct sigaction *prev =
            (signo == SIGBUS) ? &dump_probe_prev_bus : &dump_probe_prev_segv;

        if ((prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction != NULL &&
            prev->sa_sigaction != dump_probe_handler) {
            prev->sa_sigaction(signo, si, uctx);
            return;
        }
        if (!(prev->sa_flags & SA_SIGINFO) && prev->sa_handler != SIG_DFL &&
            prev->sa_handler != SIG_IGN) {
            prev->sa_handler(signo);
            return;
        }
    }

    {
        struct sigaction sa_dfl;
        memset(&sa_dfl, 0, sizeof(sa_dfl));
        sa_dfl.sa_handler = SIG_DFL;
        sigemptyset(&sa_dfl.sa_mask);
        sigaction(signo, &sa_dfl, NULL);
        raise(signo);
    }
}

/* START_DUMP_PROBE_INSTALL */
/*
 * purpose:  Install the probe handler for one signal, its previous disposition
 *           being in *prev from before the first fault the handler can see.
 * input:    signo; probe — the disposition to install; prev — what the handler
 *           passes a fault of another thread to.
 * output:   1 if installed, 0 if not (the disposition is as it was).
 */
static int
dump_probe_install(int signo, const struct sigaction *probe,
                   struct sigaction *prev)
{
    struct sigaction now;

    if (sigaction(signo, NULL, &now) != 0)
        return 0;
    *prev = now;
    return sigaction(signo, probe, NULL) == 0;
}
/* END_DUMP_PROBE_INSTALL */

/*
 * purpose:  Read one 8-byte word, refusing the read if it would fault.
 * input:    addr — the address to read; out — receives the word.
 * output:   1 if the word was read, 0 if the address was refused as
 *           unreadable. Never faults, never aborts.
 * sideEffects: installs SIGSEGV/SIGBUS handlers for the duration of the read.
 *
 * `out` is volatile because the siglongjmp out of a faulting read leaves the
 * compiler free to treat this function's other locals as indeterminate; the
 * caller must not act on `*out` when 0 is returned, and marking the pointer
 * keeps that contract from being optimised into a stale value.
 */
int
mldr_dump_read_guarded(uintptr_t addr, volatile uint64_t *out)
{
    static long page_size; /* 0 until the first call */
    char resident = 0;      /* mincore's vec is a char*, and bit 0 = resident */
    struct sigaction sa_probe;
    int saved_segv_ok, saved_bus_ok;

    if (addr == 0 || addr >= MLDR_STACK_MAX_ADDR)
        return 0;

    if (page_size == 0) {
        page_size = sysconf(_SC_PAGESIZE);
        if (page_size <= 0)
            page_size = 4096;
    }

    /* (1) Page probe: mincore returns -1/ENOMEM for a hole and a cleared
     * residency bit for a page in no mapping, without touching the page. */
    if (mincore((void *)(addr & ~((uintptr_t)page_size - 1)),
                (size_t)page_size, &resident) != 0)
        return 0;
    if ((resident & 1) == 0)
        return 0;

    /* (2) Permission probe. Residency says nothing about readability, so the
     * read itself is guarded. Both handlers are saved and restored: this runs
     * inside the crash handler, and leaving a probe handler installed would
     * make every later fault in the process jump into a dead jmp_buf. */
    /* Re-entry: a signal (a patched-syscall SIGILL) can arrive on this very
     * thread while it is inside its own window - the sigaction() calls below
     * are system calls - and its handler probes again. Spinning would wait
     * for a lock that only the interrupted frame can release, forever, so
     * the nested probe is refused as "unreadable". The owner id IS the lock
     * (taken by one compare-and-swap), so there is no instant at which the
     * lock is held but its owner is not yet visible. */
    {
        long self = dump_self_tid();

        if (dump_probe_owner == self)
            return 0;
        while (!__sync_bool_compare_and_swap(&dump_probe_owner, 0, self))
            ; /* another thread's window is open; it is a handful of instructions */
    }
    memset(&sa_probe, 0, sizeof(sa_probe));
    sa_probe.sa_sigaction = dump_probe_handler;
    sigemptyset(&sa_probe.sa_mask);
    sa_probe.sa_flags = SA_SIGINFO | SA_ONSTACK;
    saved_segv_ok = dump_probe_install(SIGSEGV, &sa_probe, &dump_probe_prev_segv);
    saved_bus_ok = dump_probe_install(SIGBUS, &sa_probe, &dump_probe_prev_bus);
    if (!saved_segv_ok && !saved_bus_ok) {
        __sync_lock_release(&dump_probe_owner);
        return 0;
    }

    if (sigsetjmp(dump_probe_jmp, 1) != 0) {
        /* Faulted. dump_probe_handler already cleared the active flag. */
        if (saved_segv_ok)
            sigaction(SIGSEGV, &dump_probe_prev_segv, NULL);
        if (saved_bus_ok)
            sigaction(SIGBUS, &dump_probe_prev_bus, NULL);
        __sync_lock_release(&dump_probe_owner);
        return 0;
    }

    dump_probe_active = 1;
    *out = *(volatile uint64_t *)addr;
    dump_probe_active = 0;

    if (saved_segv_ok)
        sigaction(SIGSEGV, &dump_probe_prev_segv, NULL);
    if (saved_bus_ok)
        sigaction(SIGBUS, &dump_probe_prev_bus, NULL);
    __sync_lock_release(&dump_probe_owner);
    return 1;
}

/*
 * purpose:  Print a stack window, one line per word, never faulting.
 * input:    label — printed with the start address; start — the address of
 *           the first word; words — how many 8-byte words to print.
 * output:   The header line is flushed BEFORE the first word is probed, so a
 *           dump cut short for any reason still leaves behind the one line
 *           that says which address was being walked.
 * sideEffects: writes to stderr; briefly swaps SIGSEGV/SIGBUS handlers.
 */
void
mldr_dump_guarded_stack(const char *label, uintptr_t start, unsigned words)
{
    unsigned i;

    TRAPLOG("  %s=0x%016llx:\n", label,
            (unsigned long long)start);

    if (start == 0 || start >= MLDR_STACK_MAX_ADDR) {
        TRAPLOG(
                "    (refusing to walk: 0x%016llx is not a user-space"
                " address)\n", (unsigned long long)start);
        return;
    }

    for (i = 0; i < words; i++) {
        uintptr_t addr = start + (uintptr_t)i * sizeof(uint64_t);
        unsigned long long off = (unsigned long long)i * sizeof(uint64_t);
        volatile uint64_t word = 0;

        if (addr >= MLDR_STACK_MAX_ADDR) {
            TRAPLOG("  [gstack+%4llu] (past the end of user space)\n",
                    off);
            continue;
        }
        if (mldr_dump_read_guarded(addr, &word))
            TRAPLOG("  [gstack+%4llu] 0x%016llx\n", off,
                    (unsigned long long)word);
        else
            TRAPLOG("  [gstack+%4llu] (unreadable)\n", off);
    }
}

#if defined(__x86_64__)
/*
 * Saved-context chain on the alternate signal stack
 * -------------------------------------------------
 * A fatal signal can arrive while the thread already runs on mldr's own
 * alternate signal stack (a trap handler interrupted by another signal). The
 * kernel then writes a second sigframe BELOW the first, and every sigframe
 * carries a ucontext_t with the interrupted context: saved rip/rsp/rbp of the
 * code each delivery interrupted. That chain is the only place the dying
 * process still records where the bad transition came from, and the ordinary
 * rsp/rbp windows miss it (the r4h death had its ucontext above the 256-word
 * window, and rbp was a host-heap value so the frame-pointer chain was empty).
 *
 * A frame is recognised by two fields the kernel always writes and ordinary
 * stack data almost never has together:
 *   - uc_stack names THIS alternate stack (sendsig: uc_stack = td_sigstk),
 *     with ss_flags one of 0 / SS_ONSTACK / SS_DISABLE;
 *   - uc_mcontext.mc_len == sizeof(mcontext_t) (sendsig calls it "magic").
 * Every read goes through mldr_dump_read_guarded, so a frame straddling the
 * guard page or a hole is refused, never faulted on.
 */
#define MLDR_UCTX_MAX_FRAMES 8
#define MLDR_UCTX_SCAN_MAX   (128 * 1024)

struct mldr_saved_uctx {
    uintptr_t addr;
    uint64_t  mc_rip;
    uint64_t  mc_rsp;
    uint64_t  mc_rbp;
    uint64_t  mc_onstack;
    uint64_t  ss_sp;
    uint64_t  ss_size;
    uint64_t  ss_flags;
    uintptr_t uc_link;
};

static int
mldr_uctx_read(uintptr_t addr, uint64_t *out)
{
    volatile uint64_t word = 0;

    if (!mldr_dump_read_guarded(addr, &word))
        return 0;
    *out = word;
    return 1;
}

/*
 * purpose:  Decide whether addr starts a ucontext_t that FreeBSD's sendsig()
 *           wrote onto this alternate stack, and copy the fields the chain
 *           dump prints.
 * input:    addr — candidate; stack_base/stack_size — the thread's native
 *           alternate stack; v — filled on success.
 * output:   1 if every field was readable and consistent, 0 otherwise.
 * sideEffects: guarded reads only.
 */
static int
mldr_uctx_saved_at(uintptr_t addr, uintptr_t stack_base, uintptr_t stack_size,
                   struct mldr_saved_uctx *v)
{
    memset(v, 0, sizeof(*v));
    v->addr = addr;

    /* ss_size can be smaller than the full stack: the guest-handler path
     * shrinks the altstack for the duration of the call (mldr_sw_entry). */
    if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_stack)
                            + offsetof(stack_t, ss_sp), &v->ss_sp)
        || v->ss_sp != (uint64_t)stack_base)
        return 0;
    if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_stack)
                            + offsetof(stack_t, ss_size), &v->ss_size)
        || v->ss_size == 0 || v->ss_size > (uint64_t)stack_size)
        return 0;
    if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_stack)
                            + offsetof(stack_t, ss_flags), &v->ss_flags)
        || (v->ss_flags & ~(uint64_t)(SS_ONSTACK | SS_DISABLE)) != 0)
        return 0;

    {
        uint64_t mc_len = 0;

        if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_mcontext)
                                + offsetof(mcontext_t, mc_len), &mc_len)
            || mc_len != (uint64_t)sizeof(mcontext_t))
            return 0;
    }
    if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_mcontext)
                            + offsetof(mcontext_t, mc_onstack), &v->mc_onstack)
        || v->mc_onstack > 1)
        return 0;
    if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_mcontext)
                            + offsetof(mcontext_t, mc_rip), &v->mc_rip)
        || v->mc_rip == 0 || v->mc_rip >= MLDR_STACK_MAX_ADDR)
        return 0;
    if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_mcontext)
                            + offsetof(mcontext_t, mc_rsp), &v->mc_rsp)
        || v->mc_rsp == 0 || v->mc_rsp >= MLDR_STACK_MAX_ADDR)
        return 0;
    if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_mcontext)
                            + offsetof(mcontext_t, mc_rbp), &v->mc_rbp)
        || v->mc_rbp >= MLDR_STACK_MAX_ADDR)
        return 0;

    {
        uint64_t link = 0;

        if (!mldr_uctx_read(addr + offsetof(ucontext_t, uc_link), &link))
            return 0;
        v->uc_link = (uintptr_t)link;
    }
    return 1;
}

/*
 * purpose:  Print one recognised frame in the greppable chain format.
 * input:    n — frame number (1-based); v — the frame; via_link — 1 when it
 *           was reached through uc_link rather than the stack scan; resolve
 *           — address describer, may be NULL.
 * output:   one `saved ucontext #N: ...` line on stderr.
 * sideEffects: none beyond the write.
 */
static void
mldr_uctx_print(int n, const struct mldr_saved_uctx *v, int via_link,
                mldr_dump_resolve_fn resolve)
{
    char rbuf[256];

    rbuf[0] = '\0';
    if (resolve != NULL)
        resolve((uintptr_t)v->mc_rip, rbuf, sizeof(rbuf));
    else
        snprintf(rbuf, sizeof(rbuf), "0x%llx", (unsigned long long)v->mc_rip);

    TRAPLOG("  saved ucontext #%d%s: at=0x%llx rip=0x%llx %s rsp=0x%llx"
            " rbp=0x%llx onstack=%llu stack=0x%llx+0x%llx flags=0x%llx"
            " uc_link=0x%llx\n",
            n, via_link ? " (via uc_link)" : "",
            (unsigned long long)v->addr,
            (unsigned long long)v->mc_rip, rbuf,
            (unsigned long long)v->mc_rsp, (unsigned long long)v->mc_rbp,
            (unsigned long long)v->mc_onstack,
            (unsigned long long)v->ss_sp, (unsigned long long)v->ss_size,
            (unsigned long long)v->ss_flags,
            (unsigned long long)v->uc_link);
}

void
mldr_dump_uctx_chain(const char *label, uintptr_t from,
                     uintptr_t stack_base, uintptr_t stack_size,
                     mldr_dump_resolve_fn resolve)
{
    uintptr_t seen[MLDR_UCTX_MAX_FRAMES];
    int nseen = 0;
    int printed = 0;
    uintptr_t top, lo, a;

    if (stack_size == 0 || stack_base == 0
        || stack_base + stack_size < stack_base)
        return;
    top = stack_base + stack_size;
    lo = (from + 7) & ~(uintptr_t)7;
    if (lo < stack_base)
        lo = stack_base;
    if (lo > top)
        lo = top;
    if (top - lo > MLDR_UCTX_SCAN_MAX)
        lo = top - MLDR_UCTX_SCAN_MAX;

    /* Header first, so a dump cut short still says what was being scanned. */
    TRAPLOG("  saved-ucontext-chain %s: scan 0x%llx-0x%llx of altstack"
            " 0x%llx+0x%llx\n", label,
            (unsigned long long)lo, (unsigned long long)top,
            (unsigned long long)stack_base, (unsigned long long)stack_size);

    for (a = lo; a + sizeof(uint64_t) <= top && printed < MLDR_UCTX_MAX_FRAMES;
         a += sizeof(uint64_t)) {
        struct mldr_saved_uctx v;
        uintptr_t link;
        int depth = 0;

        if (!mldr_uctx_saved_at(a, stack_base, stack_size, &v))
            continue;
        {
            int dup = 0;

            for (int s = 0; s < nseen; s++)
                if (seen[s] == a)
                    dup = 1;
            if (dup)
                continue;
        }

        seen[nseen++] = a;
        mldr_uctx_print(++printed, &v, 0, resolve);

        /* Follow uc_link when the frame has one (kernel frames leave it
         * zero; a user-created context can chain). Bounded and de-duplicated
         * against the frames already printed. */
        link = v.uc_link;
        while (link != 0 && printed < MLDR_UCTX_MAX_FRAMES
               && depth < MLDR_UCTX_MAX_FRAMES) {
            struct mldr_saved_uctx lv;
            int dup = 0;

            for (int s = 0; s < nseen; s++)
                if (seen[s] == link)
                    dup = 1;
            if (dup)
                break;
            if (!mldr_uctx_saved_at(link, stack_base, stack_size, &lv)) {
                TRAPLOG("  saved ucontext: uc_link=0x%llx is not a"
                        " readable ucontext on this altstack\n",
                        (unsigned long long)link);
                break;
            }
            seen[nseen++] = link;
            mldr_uctx_print(++printed, &lv, 1, resolve);
            link = lv.uc_link;
            depth++;
        }
    }

    if (printed == 0)
        TRAPLOG("  saved ucontext: no FreeBSD ucontext_t found in"
                " 0x%llx-0x%llx\n",
                (unsigned long long)lo, (unsigned long long)top);
}

/* START_HOST_BT_SAVED_UCTX */
/*
 * purpose:  HOST-BT for the null-rip altstack delivery crash. Find the first
 *           saved guest ucontext on the delivery altstack (the same frame
 *           mldr_dump_uctx_chain prints) and dump what the wrecked host rbp
 *           (mc_rbp = 0x300000000) hides: 16 words from the saved guest rsp
 *           and the saved-rbp frame chain, resolving every value through the
 *           caller's image registry (dyld image bases, vmmap fallback).
 * input:    from — lowest altstack address to scan (the fatal rsp);
 *           stack_base/stack_size — the altstack the saved frame names in
 *           uc_stack; resolve — address describer, may be NULL.
 * output:   `HOST-BT:` lines on stderr; nothing when no saved guest frame is
 *           found (the caller already gated on rip==0/si_addr==0/onstack).
 * sideEffects: guarded reads only; cannot fault; does not resume the guest or
 *           change signal disposition. Diagnostics only.
 */
void
mldr_dump_host_bt(uintptr_t from, uintptr_t stack_base, uintptr_t stack_size,
                  mldr_dump_resolve_fn resolve)
{
    uintptr_t top, lo, a;
    struct mldr_saved_uctx v;
    int found = 0;

    if (resolve == NULL || stack_size == 0 || stack_base == 0)
        return;
    top = stack_base + stack_size;
    if (top < stack_base)
        return;
    lo = (from + 7) & ~(uintptr_t)7;
    if (lo < stack_base)
        lo = stack_base;
    if (lo > top)
        lo = top;
    if (top - lo > MLDR_UCTX_SCAN_MAX)
        lo = top - MLDR_UCTX_SCAN_MAX;

    for (a = lo; a + sizeof(uint64_t) <= top; a += sizeof(uint64_t)) {
        if (mldr_uctx_saved_at(a, stack_base, stack_size, &v)) {
            found = 1;
            break;
        }
    }

    if (!found) {
        TRAPLOG("[darling-mldr] HOST-BT: null-rip on altstack but no saved"
                " guest ucontext in 0x%llx-0x%llx\n",
                (unsigned long long)lo, (unsigned long long)top);
        return;
    }

    {
        char rb[256];

        rb[0] = '\0';
        resolve((uintptr_t)v.mc_rip, rb, sizeof(rb));
        TRAPLOG("[darling-mldr] HOST-BT: null-rip delivery; saved guest ctx"
                " rip=0x%llx %s rsp=0x%llx rbp=0x%llx onstack=%llu\n",
                (unsigned long long)v.mc_rip, rb,
                (unsigned long long)v.mc_rsp, (unsigned long long)v.mc_rbp,
                (unsigned long long)v.mc_onstack);

        /* 16 words from the saved guest rsp: word 0 is the return address the
         * interrupted syscall stub retq's to — the delivery caller. */
        TRAPLOG("[darling-mldr] HOST-BT: stack16 from saved rsp=0x%llx\n",
                (unsigned long long)v.mc_rsp);
        for (int i = 0; i < 16; i++) {
            uint64_t w = 0;
            uintptr_t ca = (uintptr_t)v.mc_rsp + (uintptr_t)(8 * i);

            if (!mldr_dump_read_guarded(ca, &w)) {
                TRAPLOG("[darling-mldr] HOST-BT: #w%02d rsp+0x%02x"
                        " unreadable\n", i, 8 * i);
                continue;
            }
            rb[0] = '\0';
            resolve((uintptr_t)w, rb, sizeof(rb));
            if (rb[0] != '\0' && strstr(rb, "<unknown>") == NULL)
                TRAPLOG("[darling-mldr] HOST-BT: #w%02d rip=0x%016llx %s\n",
                        i, (unsigned long long)w, rb);
            else
                TRAPLOG("[darling-mldr] HOST-BT: #w%02d rip=0x%016llx raw\n",
                        i, (unsigned long long)w);
        }

        /* Saved-rbp frame chain: the crash rbp is invalid, but the saved guest
         * ucontext rbp walks the interrupted delivery frames. */
        {
            uintptr_t fp = (uintptr_t)v.mc_rbp;
            int nf = 0;

            for (int i = 0; i < 24 && fp != 0 && (fp & 7) == 0; i++) {
                uint64_t nfp = 0, ret = 0;

                if (!mldr_dump_read_guarded(fp, &nfp) ||
                    !mldr_dump_read_guarded(fp + 8, &ret) || ret == 0)
                    break;
                rb[0] = '\0';
                resolve((uintptr_t)ret, rb, sizeof(rb));
                if (rb[0] != '\0' && strstr(rb, "<unknown>") == NULL)
                    TRAPLOG("[darling-mldr] HOST-BT: #%d rip=0x%016llx %s\n",
                            nf, (unsigned long long)ret, rb);
                else
                    TRAPLOG("[darling-mldr] HOST-BT: #%d rip=0x%016llx raw\n",
                            nf, (unsigned long long)ret);
                nf++;
                if (nfp <= fp)
                    break;
                fp = (uintptr_t)nfp;
            }
            if (nf == 0)
                TRAPLOG("[darling-mldr] HOST-BT: saved rbp=0x%llx chain gave"
                        " no return frames\n",
                        (unsigned long long)v.mc_rbp);
        }
    }
}
/* END_HOST_BT_SAVED_UCTX */
#endif /* __x86_64__ */
