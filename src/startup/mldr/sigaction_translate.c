/*
 * sigaction_translate.c — Linux ABI `rt_sigaction` -> FreeBSD `sigaction(2)`
 * bridge for mldr. Implementation of mldr_sys_rt_sigaction(); see
 * sigaction_translate.h for the full contract and
 * docs/SPEC-signal-abi-bridge.md for the derivation of every layout/flag
 * table below.
 *
 * sideEffects: defines sat_registry[], a process-wide static array (see
 *              "Threading" in the header) that records, per Linux signal
 *              number, the last wire-format request the guest made — it is
 *              the only state this file owns.
 */

#ifdef DARLING_FREEBSD

#include "sigaction_translate.h"
#include "freebsd_raw_syscall.h"
#include "mldr-const-lookup.h"
#include "freebsd_syscall_trap.h"
#include "linux_siginfo.h"
#include "linux_ucontext.h"
#include "trap_log.h"
#include "guest_copy.h"

#include <signal.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/user.h>
#include <libutil.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include "../../include/darling/env_switch.h"

/* ── Linux wire-format struct sigaction (SPEC §1) ─────────────────────────
 *
 * Not available as a guest/kernel header from mldr's build (guest-side
 * headers under src/external/xnu are not part of mldr's compilation unit),
 * so this is a local, hand-verified copy — same rationale the sigaltstack
 * case already uses one file up in freebsd_syscall_trap.c for `struct
 * linux_sigaltstack`.
 *
 * Layout (x86-64, natural C alignment, alignof=8), from
 * src/external/xnu/darling/src/libsystem_kernel/emulation/include/
 * conversion/signal/sigaction.h:96-102 and duct_signals.h:53:
 *   offset 0  (8) sa_sigaction — handler fn ptr, or SIG_DFL(0)/SIG_IGN(1)/
 *                 SIG_ERR(-1)
 *   offset 8  (4) sa_flags
 *   offset 12 (4) compiler padding — NEVER read this as part of sa_flags
 *                 (see the risk note in the SPEC doc: sa_restorer is a
 *                 stack local on the guest side and this padding is never
 *                 memset, so it can carry stack garbage)
 *   offset 16 (8) sa_restorer — always guest's sig_restorer when handler
 *                 isn't DFL/IGN/ERR; FreeBSD has no matching field, kept
 *                 here only so it can be echoed back to a later oldact
 *                 query (see sat_registry below)
 *   offset 24 (8) sa_mask — linux_sigset_t, ONE 64-bit word (not the
 *                 64-word kernel sigset_t rt_sigprocmask uses)
 */
/* NOT sa_handler: FreeBSD's <signal.h> defines that name as a macro
 * (#define sa_handler __sigaction_u.__sa_handler), so using it as a member
 * name here does not declare a field — it expands mid-struct and the
 * declaration fails to parse. The native struct's own sa_handler below still
 * relies on that macro, so #undef is not an option; the wire struct's field
 * is renamed instead. */
struct linux_sigaction_wire {
    void    *lsa_handler;
    int32_t  sa_flags;
    void   (*sa_restorer)(void);
    uint64_t sa_mask;
};
_Static_assert(sizeof(struct linux_sigaction_wire) == 32,
               "linux_sigaction_wire layout drift — see SPEC §1");

/* Linux SIG_DFL/SIG_IGN/SIG_ERR numerically coincide with FreeBSD/POSIX's
 * (0/1/-1 on both — SPEC §7 step 4), so these are passed through as raw
 * pointer values without translation; named here only so the "is this a
 * real handler" checks below are self-documenting. */
#define SAT_LINUX_SIG_DFL ((void *)0)
#define SAT_LINUX_SIG_IGN ((void *)1)
#define SAT_LINUX_SIG_ERR ((void *)-1)

/* ── Linux sa_flags bit values (SPEC §3.1) ────────────────────────────────
 * Prefixed SAT_ to avoid collision with freebsd_syscall_trap.c's own
 * LINUX_SA_* (if any) — this is a separate translation unit and must not
 * assume symbols from that file. */
#define SAT_LINUX_SA_NOCLDSTOP 0x00000001
#define SAT_LINUX_SA_NOCLDWAIT 0x00000002
#define SAT_LINUX_SA_SIGINFO   0x00000004
#define SAT_LINUX_SA_ONSTACK   0x08000000
#define SAT_LINUX_SA_RESTART   0x10000000
#define SAT_LINUX_SA_NODEFER   0x40000000
#define SAT_LINUX_SA_RESETHAND 0x80000000
#define SAT_LINUX_SA_RESTORER  0x04000000 /* no FreeBSD analog — dropped, SPEC §3.2 */

/*
 * purpose:  Map a Linux signal number to its FreeBSD equivalent.
 *
 *           The pairs come from the const-schema table mldr_xlate_signal
 *           (one schema, const-schema.toml). The real-time range stays on
 *           the registry (no-migrate) and is not part of this 1..31 answer.
 *
 * input:    linux_signo — 1..31 (this file only ever calls it in that
 *           range; SPEC §0 notes the wire sa_mask here is the 8-byte
 *           linux_sigset_t, not the 64-word kernel one rt_sigprocmask
 *           uses, so signals above 31 cannot appear in it at all).
 * output:   the FreeBSD signal number, or 0 when there is no counterpart
 *           (16 and 30, STKFLT and PWR on Linux, name SIGEMT and SIGINFO).
 * sideEffects: none.
 */
static int
sat_linux_signo_to_freebsd(int linux_signo)
{
    /* START_SIGNAL_XLATE
     * contract: the pairs come from the const-schema table mldr_xlate_signal
     * (one schema, const-schema.toml); only the classic 1..31 range is
     * answered here, a signal without a counterpart answers 0. */
    const mldr_const_xlate_entry *e;
    size_t i;

    if (linux_signo < 1 || linux_signo > 31)
        return 0;
    for (i = 0; i < sizeof(mldr_xlate_signal) / sizeof(mldr_xlate_signal[0]); i++) {
        e = &mldr_xlate_signal[i];
        if (e->direction[0] != 'l')
            continue;
        if (mldr_xlate_src_value(e) == linux_signo)
            return (int)mldr_xlate_dst_value(e);
    }
    return 0;
    /* END_SIGNAL_XLATE */
}

/*
 * purpose:  Answer whether a FreeBSD signal number is one mldr's own
 *           setup_macos_syscall_trap() has already claimed
 *           (freebsd_syscall_trap.c:2901-2962), and therefore one a guest
 *           rt_sigaction() call must NEVER be allowed to actually install
 *           a handler for. See SPEC §5.
 * input:    native_signo — a FreeBSD signal number (post-translation).
 * output:   true for SIGILL/SIGBUS/SIGSEGV/SIGSYS, false otherwise.
 * sideEffects: none.
 */
static bool
sat_is_reserved_freebsd_signo(int native_signo)
{
    /* SIGABRT: mldr keeps its own fatal-dump handler installed; the guest's
     * disposition lives in the registry and is chained from there. */
    return native_signo == SIGILL || native_signo == SIGBUS ||
           native_signo == SIGSEGV || native_signo == SIGSYS ||
           native_signo == SIGABRT;
}

/*
 * purpose:  Linux sa_flags -> FreeBSD sa_flags, per SPEC §3.1/§3.3.
 * input:    linux_flags — raw wire sa_flags (already read as int32_t only —
 *           see the padding warning on struct linux_sigaction_wire).
 *           handler — the (untranslated, passed-through) sa_handler value,
 *           needed only to decide whether SA_SIGINFO must be forced on
 *           (SPEC §3.3: FreeBSD SA_SIGINFO is set unconditionally whenever
 *           the handler isn't DFL/IGN/ERR, independent of what the guest's
 *           own SA_SIGINFO bit said — the guest always sets it anyway, see
 *           SPEC §3.1's note that sys_sigaction() hardcodes it).
 * output:   FreeBSD sa_flags bitmask. LINUX_SA_RESTORER is silently
 *           dropped (no FreeBSD analog — SPEC §3.2, and the most likely
 *           cause of today's EINVAL per SPEC's open-questions #1).
 * sideEffects: none.
 */
static int
sat_flags_linux_to_native(int32_t linux_flags, void *handler)
{
    int native_flags = 0;

    /* START_SA_FLAG_XLATE
     * contract: the flag pairs come from the const-schema table
     * mldr_xlate_sa_flag (one schema, const-schema.toml). Each pair is a bit:
     * when the guest set the Linux bit, the FreeBSD bit is added. */
    {
        const mldr_const_xlate_entry *e;
        size_t i;
        for (i = 0; i < sizeof(mldr_xlate_sa_flag) / sizeof(mldr_xlate_sa_flag[0]); i++) {
            e = &mldr_xlate_sa_flag[i];
            if (e->direction[0] == 'l' && strstr(e->src_const, "SIGINFO") == NULL &&
                (linux_flags & mldr_xlate_src_value(e)) != 0)
                native_flags |= (int)mldr_xlate_dst_value(e);
        }
    }
    /* END_SA_FLAG_XLATE */
    /* SAT_LINUX_SA_RESTORER: intentionally never translated — see above. */

    if (handler != SAT_LINUX_SIG_DFL && handler != SAT_LINUX_SIG_IGN &&
        handler != SAT_LINUX_SIG_ERR) {
        native_flags |= SA_SIGINFO;
    }

    return native_flags;
}

/*
 * purpose:  FreeBSD sa_flags -> Linux sa_flags, the reverse of
 *           sat_flags_linux_to_native(), for filling in `oldact`.
 * input:    native_flags — sa_flags as FreeBSD's sigaction(2) reported it.
 * output:   Linux sa_flags bitmask. Never sets LINUX_SA_RESTORER — FreeBSD
 *           SA_SIGINFO does not imply a guest ever asked for a restorer,
 *           and fabricating that bit on a read-back is not something any
 *           caller needs (see sat_registry for the one place sa_restorer
 *           itself, not this flag, is actually echoed).
 * sideEffects: none.
 */
static int32_t
sat_flags_native_to_linux(int native_flags)
{
    int32_t linux_flags = 0;

    /* START_SA_FLAG_XLATE_REVERSE */
    {
        const mldr_const_xlate_entry *e;
        size_t i;
        for (i = 0; i < sizeof(mldr_xlate_sa_flag) / sizeof(mldr_xlate_sa_flag[0]); i++) {
            e = &mldr_xlate_sa_flag[i];
            if (e->direction[0] == 'f' && (native_flags & mldr_xlate_src_value(e)) != 0)
                linux_flags |= (int32_t)mldr_xlate_dst_value(e);
        }
    }

    /* END_SA_FLAG_XLATE_REVERSE */
    return linux_flags;
}

/* ── per-signal "what did the guest last ask for" registry (SPEC §7 step 5)
 *
 * FreeBSD's sigaction(2) has no sa_restorer field at all, so there is
 * nothing in a kernel oldact query to read one back from. mldr keeps its
 * own copy of the guest's last wire-format request per Linux signal
 * number, purely so a later rt_sigaction(signo, NULL, &oldact, ...) query
 * can hand back the sa_restorer (and, as a cross-check, sa_handler/flags)
 * the guest itself last installed — mirroring the guest-side
 * sig_handlers[]/sig_flags[]/sig_masks[] bookkeeping in sigaction.c:25-30
 * that already exists for the same reason on the OTHER side of this
 * boundary.
 *
 * Indexed 1..31 (index 0 unused, the classic signal range). NOT
 * lock-protected — see the "Threading" note in sigaction_translate.h for
 * why that is an accepted, documented gap rather than an oversight.
 */
struct sat_registry_entry {
    struct linux_sigaction_wire wire;
    bool valid;
};
/* Slots 1..31 are the classic signals; slots 32.. hold the real-time signals
 * the guest names 65..126 (FreeBSD SIGRTMIN..SIGRTMAX). The guest's sigexc
 * machinery uses LINUX_SIGRTMIN (65, from the generated rtsig.h) for
 * thread-suspend and +1 for server-to-client calls, and darlingserver sends
 * exactly those numbers natively with thr_kill2. */
#define SAT_RT_FIRST 65
#define SAT_RT_LAST  126
#define SAT_RT_SLOT0 32
static struct sat_registry_entry sat_registry[SAT_RT_SLOT0 + (SAT_RT_LAST - SAT_RT_FIRST) + 1];

/* signals this image was born ignoring and has not asked about yet, bit n-1
 * for Linux signal n; see mldr_sigaction_inherit_ignored() */
static uint32_t sat_held_ignored;

/* registry slot for a guest signal number; -1 when unsupported */
static int
sat_slot(int linux_signo)
{
    if (linux_signo >= 1 && linux_signo <= 31)
        return linux_signo;
    if (linux_signo >= SAT_RT_FIRST && linux_signo <= SAT_RT_LAST)
        return SAT_RT_SLOT0 + (linux_signo - SAT_RT_FIRST);
    return -1;
}

/* Control #148 step 26: current guest disposition for Linux SIGTRAP (5). */
void *
mldr_sat_sigtrap_disposition(void)
{
    struct sat_registry_entry *ent = &sat_registry[5];
    return ent->valid ? ent->wire.lsa_handler : NULL;
}

/* ── delivery trampoline: FreeBSD ABI -> Linux ABI around the guest handler ─
 *
 * Installed (see mldr_sys_rt_sigaction below) as the FreeBSD sa_sigaction for
 * every guest handler that is not DFL/IGN/ERR. FreeBSD calls it with the
 * native signal number, a native `siginfo_t*` and a native `ucontext_t*`;
 * the guest handler expects the Linux-ABI equivalents. This is exactly the
 * gap SPEC-signal-abi-bridge.md leaves open as "Открытые вопросы #5" and that
 * docs/SIGEXC-STATE-DEREF.md traced the step-20 SIGSEGV to: without it the
 * guest reads FreeBSD `mcontext.mc_fpformat` (= 0x10002) as the Linux
 * `uc_mcontext.fpregs` pointer and dereferences it.
 *
 * Convert both, call the guest handler with the Linux-ABI pointers, then
 * write the guest's (possibly edited) general registers back into the native
 * ucontext that sigreturn(2) will restore.
 *
 * Async-signal-safe: no malloc/free; both converted structs are stack locals,
 * and both converters are pure field copies.
 */

/* inverse of sat_linux_signo_to_freebsd() over 1..31; 0 when there is no
 * counterpart. */
static int
sat_freebsd_signo_to_linux(int native_signo)
{
    if (native_signo >= SAT_RT_FIRST && native_signo <= SAT_RT_LAST)
        return native_signo; /* real-time signals are identical on both sides */
    for (int ls = 1; ls <= 31; ls++) {
        if (sat_linux_signo_to_freebsd(ls) == native_signo)
            return ls;
    }
    return 0;
}

/* START_SIGSET_TO_LINUX
 * purpose:  A native signal set as the guest's 8-byte linux_sigset_t (bit
 *           ls-1 is Linux signal ls). Only 1..31 have a counterpart.
 * sideEffects: none; async-signal-safe. */
static uint64_t
sat_sigset_to_linux(const sigset_t *native)
{
    uint64_t mask = 0;

    for (int ls = 1; ls <= 31; ls++) {
        int ns = sat_linux_signo_to_freebsd(ls);
        if (ns > 0 && sigismember(native, ns) == 1)
            mask |= (1ULL << (ls - 1));
    }
    return mask;
}
/* END_SIGSET_TO_LINUX */

/* START_INTERRUPTED_MASK_TO_LINUX
 * purpose:  The mask the guest had where the signal interrupted it, written
 *           to the uc_sigmask it reads.
 * contract: SIGILL and SIGSYS are left out. They are blocked in the native
 *           context whenever the signal landed inside mldr's own trap handler;
 *           the guest never asked for that, and a guest handler that blocked
 *           them could not make a syscall. */
static void
sat_interrupted_mask_to_linux(const ucontext_t *native, struct linux_ucontext_compat *out)
{
    sigset_t set = native->uc_sigmask;
    uint64_t mask;

    sigdelset(&set, SIGILL);
    sigdelset(&set, SIGSYS);
    mask = sat_sigset_to_linux(&set);
    _Static_assert(sizeof(mask) == sizeof(out->uc_sigmask), "linux_sigset_t is 8 bytes");
    memcpy(out->uc_sigmask, &mask, sizeof(mask));
}
/* END_INTERRUPTED_MASK_TO_LINUX */

/* START_INTERRUPTED_MASK_FROM_LINUX
 * The handler may have edited uc_sigmask, and a kernel's sigreturn takes the mask from
 * there. Only the signals the guest's 8-byte set can name are taken from it. */
static void
sat_interrupted_mask_from_linux(const struct linux_ucontext_compat *in, ucontext_t *native)
{
    uint64_t mask;
    memcpy(&mask, in->uc_sigmask, sizeof(mask));
    /* clear first: two guest numbers may share a native one */
    for (int pass = 0; pass < 2; pass++) {
        for (int ls = 1; ls <= 31; ls++) {
            int ns = sat_linux_signo_to_freebsd(ls);
            if (ns <= 0 || ns == SIGILL || ns == SIGSYS)
                continue;
            if (pass == 0)
                sigdelset(&native->uc_sigmask, ns);
            else if (mask & (1ULL << (ls - 1)))
                sigaddset(&native->uc_sigmask, ns);
        }
    }
}
/* END_INTERRUPTED_MASK_FROM_LINUX */

typedef void (*sat_guest_handler_t)(int, struct linux_siginfo_compat *, void *);

/* What mldr_deliver_guest_signal carries to the handler's stack. */
struct sat_delivery {
    void *handler;
    int linux_signo;
    int native_signo;
    int slot;
    int own_fault;      /* the interrupted instruction itself raised the signal */
    struct linux_siginfo_compat info;
    struct linux_ucontext_compat uctx;
};

static void sat_delivery_run(void *data, void *interrupted, void *trapped);

/* Entries of the guest handler trampoline for the real-time signals 65/66 (thread_suspend, S2C), per process. The server
 * counts the suspend signals it sends (diag ring kind 5); a difference means the host lost a signal. Printed at exit_group. */
volatile unsigned long mldr_sig65_tramp_count = 0;

static void
sat_deliver_to_guest(int native_signo, siginfo_t *native_info,
                     void *native_uctx)
{
    if (native_signo >= 65) {
        unsigned long c = __atomic_add_fetch(&mldr_sig65_tramp_count, 1, __ATOMIC_RELAXED);
        static int sig65_print = -1;   /* DARLING_SIG65_COUNT=1 prints every entry (the process may leave without an exit hook we see) */
        if (sig65_print < 0)
            sig65_print = darling_env_switch("DARLING_SIG65_COUNT");
        if (sig65_print)
            dprintf(2, "[sig65-count] tramp=%lu\n", c);
    }
    /* fallback instrumentation: the SIGTRAP audit below names only SIGTRAP;
     * deliveries of fatal signals 4/5/6 would otherwise pass unmarked */
    if (native_signo == 4 || native_signo == 5 || native_signo == 6) {
        const ucontext_t *ucd = (const ucontext_t *)native_uctx;
        char dds[96];
        mldr_describe_addr((uintptr_t)ucd->uc_mcontext.mc_rip, dds, sizeof(dds));
        dprintf(2,
            "[darling-mldr] SIGAUDIT-DELIVER: sig=%d rip=%s si_code=%d si_addr=%p si_pid=%lld\n",
            native_signo, dds, native_info->si_code, native_info->si_addr,
            (long long)native_info->si_pid);
    }
    int linux_signo = sat_freebsd_signo_to_linux(native_signo);
    int slot = sat_slot(linux_signo);
    if (slot < 0)
        return;

    struct sat_registry_entry *ent = &sat_registry[slot];
    if (!ent->valid)
        return;

    void *handler = ent->wire.lsa_handler;
    if (handler == SAT_LINUX_SIG_DFL || handler == SAT_LINUX_SIG_IGN ||
        handler == SAT_LINUX_SIG_ERR) {
        if (native_signo == 4 || native_signo == 5 || native_signo == 6) {
            const ucontext_t *ucf = (const ucontext_t *)native_uctx;
            dprintf(2,
                "[darling-mldr] SIGAUDIT-DFL: sig=%d rip=0x%llx (guest disposition DFL/IGN, no guest handler runs)\n",
                native_signo, (unsigned long long)ucf->uc_mcontext.mc_rip);
        }
        return;
    }

    /* Control #148 step 26: this IS the delivery of a signal to a guest
     * handler. If native SIGTRAP lands here, the disposition was mldr's own
     * trampoline at delivery time. */
    if (native_signo == SIGTRAP) {
        const ucontext_t *uc = (const ucontext_t *)native_uctx;
        long long rip = (long long)uc->uc_mcontext.mc_rip;
        int si_code = native_info->si_code;
        void *si_addr = native_info->si_addr;
        long long si_pid = (long long)native_info->si_pid;
        long long si_uid = (long long)native_info->si_uid;
        void *reg_handler = ent->wire.lsa_handler;
        unsigned long long reg_flags = (unsigned long long)ent->wire.sa_flags;
        unsigned long long reg_mask = (unsigned long long)ent->wire.sa_mask;
        /* Control #148 step 27: the handler pointers were raw, so the DELIVER
         * line could not say which image the handler lives in (diag4181:
         * handler=0x3c763cf9caf0 — unnamed). Resolve all three. */
        char hd[96], rd[96], ripd[96];
        mldr_describe_addr((uintptr_t)handler, hd, sizeof(hd));
        mldr_describe_addr((uintptr_t)reg_handler, rd, sizeof(rd));
        mldr_describe_addr((uintptr_t)rip, ripd, sizeof(ripd));
        TRAPLOG(
            "[darling-mldr] SIGTRAP-AUDIT-DELIVER: native SIGTRAP -> guest"
            " handler=%p (%s) reg_handler=%p (%s) reg_flags=0x%llx reg_mask=0x%llx"
            " (linux_signo=%d slot=%d) rip=%s si_code=%d si_addr=%p"
            " si_pid=%lld si_uid=%lld\n",
            handler, hd, reg_handler, rd, reg_flags, reg_mask,
            linux_signo, slot, ripd, si_code, si_addr, si_pid, si_uid);
        TRAPLOG(
            "[darling-mldr] SIGTRAP-AUDIT-REGS:"
            " rax=0x%llx rbx=0x%llx rcx=0x%llx rdx=0x%llx"
            " rsi=0x%llx rdi=0x%llx rbp=0x%llx rsp=0x%llx"
            " r8=0x%llx r9=0x%llx r10=0x%llx r11=0x%llx"
            " r12=0x%llx r13=0x%llx r14=0x%llx r15=0x%llx\n",
            (unsigned long long)uc->uc_mcontext.mc_rax,
            (unsigned long long)uc->uc_mcontext.mc_rbx,
            (unsigned long long)uc->uc_mcontext.mc_rcx,
            (unsigned long long)uc->uc_mcontext.mc_rdx,
            (unsigned long long)uc->uc_mcontext.mc_rsi,
            (unsigned long long)uc->uc_mcontext.mc_rdi,
            (unsigned long long)uc->uc_mcontext.mc_rbp,
            (unsigned long long)uc->uc_mcontext.mc_rsp,
            (unsigned long long)uc->uc_mcontext.mc_r8,
            (unsigned long long)uc->uc_mcontext.mc_r9,
            (unsigned long long)uc->uc_mcontext.mc_r10,
            (unsigned long long)uc->uc_mcontext.mc_r11,
            (unsigned long long)uc->uc_mcontext.mc_r12,
            (unsigned long long)uc->uc_mcontext.mc_r13,
            (unsigned long long)uc->uc_mcontext.mc_r14,
            (unsigned long long)uc->uc_mcontext.mc_r15);
        /* Frame-pointer walk of the guest stack at the trap, so the call chain
         * of a deliberate crash (CHECK, NOTREACHED) is in the log. Bounded:
         * 16 frames, rbp must stay 8-aligned, ascending and within 1 MiB. */
        unsigned long long rets[16];
        int nrets = 0;
        {
            unsigned long long bp = (unsigned long long)uc->uc_mcontext.mc_rbp;
            unsigned long long sp0 = (unsigned long long)uc->uc_mcontext.mc_rsp;
            TRAPLOG("[darling-mldr] SIGTRAP-AUDIT-CHAIN: rsp=0x%llx rbp=0x%llx\n", sp0, bp);
            for (int depth = 0; depth < 16; depth++) {
                if (bp == 0 || (bp & 7) || bp < sp0 || bp - sp0 > (1ull << 20))
                    break;
                unsigned long long *fp = (unsigned long long *)bp;
                if (nrets < 16)
                    rets[nrets++] = fp[1];
                TRAPLOG("[darling-mldr] SIGTRAP-AUDIT-CHAIN: #%d ret=0x%llx\n", depth, fp[1]);
                if (fp[0] <= bp)
                    break;
                bp = fp[0];
            }
        }
        {
            int cnt = 0;
            struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &cnt);
            if (!v) {
                TRAPLOG("[darling-mldr] vmmap: kinfo_getvmmap failed\n");
            } else {
                uintptr_t addrs[4 + 16];
                size_t naddrs = 0;
                addrs[naddrs++] = (uintptr_t)rip;
                addrs[naddrs++] = 0x226605;
                addrs[naddrs++] = 0x225bd1;
                addrs[naddrs++] = 0x22dbec;
                for (int ri = 0; ri < nrets; ri++)
                    addrs[naddrs++] = (uintptr_t)rets[ri];
                for (size_t ai = 0; ai < naddrs; ai++) {
                    uintptr_t a = addrs[ai];
                    int found = 0;
                    for (int i = 0; i < cnt; i++) {
                        uintptr_t s = (uintptr_t)v[i].kve_start;
                        uintptr_t e = (uintptr_t)v[i].kve_end;
                        if (a < s || a >= e)
                            continue;
                        char perms[5] = {0};
                        perms[0] = (v[i].kve_protection & KVME_PROT_READ) ? 'r' : '-';
                        perms[1] = (v[i].kve_protection & KVME_PROT_WRITE) ? 'w' : '-';
                        perms[2] = (v[i].kve_protection & KVME_PROT_EXEC) ? 'x' : '-';
                        perms[3] = (v[i].kve_flags & KVME_FLAG_COW) ? 'p' : '-';
                        const char *tp = v[i].kve_path[0] ? v[i].kve_path : "anon";
                        if (v[i].kve_path[0])
                            TRAPLOG("[darling-mldr] vmmap: 0x%llx covers 0x%llx: %llx-%llx %s %s off=0x%llx\n",
                                (unsigned long long)a, (unsigned long long)s,
                                (unsigned long long)s, (unsigned long long)e,
                                perms, tp, (unsigned long long)v[i].kve_offset);
                        else
                            TRAPLOG("[darling-mldr] vmmap: 0x%llx covers 0x%llx: %llx-%llx %s anon off=0x%llx\n",
                                (unsigned long long)a, (unsigned long long)s,
                                (unsigned long long)s, (unsigned long long)e,
                                perms, (unsigned long long)v[i].kve_offset);
                        found = 1;
                        break;
                    }
                    if (!found)
                        TRAPLOG("[darling-mldr] vmmap: 0x%llx not found in %d entries\n",
                            (unsigned long long)a, cnt);
                }
                free(v);
            }
        }
        /* INT3-RESUME probe: DARLING_INT3_RESUME=1. The app's own int3
         * (FreeBSD reports it as TRAP_BRKPT with si_addr equal to the
         * interrupted rip) is swallowed instead of forwarded to the guest
         * handler. FreeBSD delivers rip PAST the 1-byte int3, so resuming
         * means skipping the ImmediateCrash ud2 padding (0F 0B repeated)
         * that follows rip; execution then falls into whatever the compiler
         * placed after the trap sequence. Default off: without the env flag
         * nothing changes. */
        static int int3_resume_armed = -1;
        if (int3_resume_armed < 0)
            int3_resume_armed = darling_env_switch("DARLING_INT3_RESUME");
        if (int3_resume_armed && si_code == TRAP_BRKPT &&
            (uintptr_t)si_addr == (uintptr_t)rip) {
            uint8_t *at = (uint8_t *)(uintptr_t)rip;
            unsigned skipped = 0;
            TRAPLOG(
                "[darling-mldr] INT3-RESUME: swallowing int3 rip=0x%llx"
                " (guest handler=%p not called)\n",
                rip, handler);
            while (skipped < 6 && at[0] == 0x0f && at[1] == 0x0b) {
                at += 2;
                skipped++;
            }
            if (skipped)
                TRAPLOG(
                    "[darling-mldr] INT3-RESUME: %u ud2 skipped,"
                    " resuming at 0x%llx\n",
                    skipped, (long long)(uintptr_t)at);
            ((ucontext_t *)native_uctx)->uc_mcontext.mc_rip =
                (register_t)(uintptr_t)at;
            return;
        }
    }

    /* Every guest syscall reaches mldr as SIGILL (raw-syscall ud2) or SIGSYS.
     * A signal can interrupt mldr's own SIGILL/SIGSYS handler mid-syscall,
     * where those two are blocked; the guest handler's first syscall would
     * then be a blocked synchronous SIGILL, which the kernel answers by
     * killing the process (seen as exit status 132 for a real-time signal
     * delivered during an open()). Unblock both for the handler's duration;
     * sigreturn restores the interrupted mask afterwards. */
    {
        sigset_t unb;
        sigemptyset(&unb);
        sigaddset(&unb, SIGILL);
        sigaddset(&unb, SIGSYS);
        sigprocmask(SIG_UNBLOCK, &unb, NULL);
    }

    struct sat_delivery d = { .handler = handler, .linux_signo = linux_signo,
                              .native_signo = native_signo, .slot = slot };
    d.own_fault = native_info->si_code > 0 && native_info->si_code < SI_USER &&
                  (native_signo == SIGSEGV || native_signo == SIGBUS ||
                   native_signo == SIGILL || native_signo == SIGFPE ||
                   native_signo == SIGTRAP);

    mldr_siginfo_freebsd_to_linux(native_info, linux_signo, &d.info);
    mldr_ucontext_freebsd_to_linux((const ucontext_t *)native_uctx, &d.uctx);
    sat_interrupted_mask_to_linux((const ucontext_t *)native_uctx, &d.uctx);

    /* START_SIGDELIVERY_TRACE
     * Handler address and sa_flags used for this delivery: tells a registry bug
     * from a real handler that aborted. One write per delivered signal, so it is
     * printed only when tracing is on. */
    if (mldr_trap_log_enabled && mldr_trap_log_handlers)
        TRAPLOG(
            "[darling-mldr] SIGDELIVERY-PRE: signo=%d handler=%p"
            " ent_sa_flags=0x%llx ent_valid=%d\n",
            native_signo, handler,
            (unsigned long long)ent->wire.sa_flags,
            ent->valid ? 1 : 0);
    /* END_SIGDELIVERY_TRACE */
    /* darlingserver alone sends these three: a sleeping call they end is entered again. The third, the wake of a
     * cancel, ends a call for good only where the guest armed the self-wake */
    mldr_count_signal(native_signo == SAT_RT_FIRST || native_signo == SAT_RT_FIRST + 1 ||
                      native_signo == MLDR_CANCEL_SIGNAL);
    /* Never run the guest handler on mldr's signal stack, nor on top of its frames. */
    mldr_deliver_guest_signal(native_uctx,
                              (ent->wire.sa_flags & SAT_LINUX_SA_ONSTACK) != 0,
                              sat_delivery_run, &d, sizeof(d), &d.uctx.uc_stack);
}

/* START_SAT_HANDLER_REGISTERS */
/* Run the guest handler and write its registers back where they were read from.
 * trapped is the guest's frame of the system call mldr was executing when the signal
 * arrived: a thread inside a call has the guest's registers, not those of mldr. The
 * same holds for the FPU: fpregs points at an image of it for the handler to read
 * and write. */
static void
sat_run_handler(void *handler, int linux_signo, struct linux_siginfo_compat *info,
                struct linux_ucontext_compat *uctx, ucontext_t *interrupted,
                ucontext_t *trapped)
{
    ucontext_t *guest = trapped != NULL ? trapped : interrupted;
    void *fpstate = NULL;
    const size_t size = mldr_fpstate_image_size(guest);

    if (trapped != NULL) {
        struct linux_ucontext_compat call;
        mldr_ucontext_freebsd_to_linux(trapped, &call);
        uctx->uc_mcontext.gregs = call.uc_mcontext.gregs;
    }
    if (size != 0) {
        /* aligned as the kernel of Linux aligns it for XSAVE */
        fpstate = (void *)(((uintptr_t)__builtin_alloca(size + 63) + 63) & ~(uintptr_t)63);
        mldr_fpstate_freebsd_to_linux(guest, fpstate);
        uctx->uc_mcontext.fpregs = fpstate;
        if (size > LINUX_FXSAVE_SIZE)
            uctx->uc_flags |= LINUX_UC_FP_XSTATE;
    }
    ((sat_guest_handler_t)handler)(linux_signo, info, uctx);
    mldr_ucontext_linux_to_freebsd(uctx, guest);
    /* by our own pointer: the handler may have repointed fpregs at a copy */
    if (fpstate != NULL)
        mldr_fpstate_linux_to_freebsd(fpstate, guest);
}
/* END_SAT_HANDLER_REGISTERS */

/* The part of a delivery that runs on the handler's stack. native_uctx is the
 * interrupted context: the signal's own frame, or the copy sigreturn(2) will take. */
static void
sat_delivery_run(void *data, void *native_uctx, void *trapped)
{
    struct sat_delivery *d = data;
    const int native_signo = d->native_signo;
    const int slot = d->slot;
    void *const handler = d->handler;

    /* a fault of mldr's own keeps its registers, or the crash report loses the place */
    sat_run_handler(handler, d->linux_signo, &d->info, &d->uctx,
                    (ucontext_t *)native_uctx, d->own_fault ? NULL : (ucontext_t *)trapped);

    sat_interrupted_mask_from_linux(&d->uctx, (ucontext_t *)native_uctx);

    if (native_signo == SIGTRAP) {
        struct sat_registry_entry *post = &sat_registry[slot];
        void *cur_h = post->valid ? post->wire.lsa_handler : SAT_LINUX_SIG_DFL;
        unsigned long long cur_flags = post->valid ? (unsigned long long)post->wire.sa_flags : 0;
        unsigned long long cur_mask = post->valid ? (unsigned long long)post->wire.sa_mask : 0;
        const char *disp = "sigreturn";
        if (cur_h == SAT_LINUX_SIG_DFL)
            disp = "sigreturn-default";
        else if (cur_h == SAT_LINUX_SIG_IGN)
            disp = "sigreturn-ignored";
        else if (cur_h == SAT_LINUX_SIG_ERR)
            disp = "sigreturn-error";
        else if (cur_h != handler)
            disp = "sigreturn-handler-changed";
        TRAPLOG(
            "[darling-mldr] SIGTRAP-AUDIT-POST: disposition=%s delivered_handler=%p"
            " cur_handler=%p cur_flags=0x%llx cur_mask=0x%llx cur_valid=%d"
            " rip_out=0x%llx rsp_out=0x%llx\n",
            disp, handler, cur_h, cur_flags, cur_mask, post->valid ? 1 : 0,
            (unsigned long long)((ucontext_t *)native_uctx)->uc_mcontext.mc_rip,
            (unsigned long long)((ucontext_t *)native_uctx)->uc_mcontext.mc_rsp);
    }
}

/* What FreeBSD calls for a signal the guest handles. */
static void
sat_guest_handler_trampoline(int native_signo, siginfo_t *native_info,
                             void *native_uctx)
{
    sat_deliver_to_guest(native_signo, native_info, native_uctx);
}

/* START_GUEST_DISPOSITION */
/* The handler value the guest has recorded for a native signal; SIG_DFL when it has
 * recorded none. */
void *
mldr_sat_guest_disposition(int native_signo)
{
    int slot = sat_slot(sat_freebsd_signo_to_linux(native_signo));
    if (slot < 0 || !sat_registry[slot].valid)
        return SAT_LINUX_SIG_DFL;
    return sat_registry[slot].wire.lsa_handler;
}

int
mldr_sat_guest_handles(int native_signo)
{
    void *h = mldr_sat_guest_disposition(native_signo);
    return h != SAT_LINUX_SIG_DFL && h != SAT_LINUX_SIG_IGN && h != SAT_LINUX_SIG_ERR;
}
/* END_GUEST_DISPOSITION */

/*
 * purpose:  Hand a signal that arrived in one of mldr's own native handlers (the
 *           crash handler and the two system call traps) to the guest's recorded
 *           handler.
 * output:   1 when a guest handler takes the signal (caller returns at once: uctx
 *           may now lead to that handler); 0 when the guest disposition is
 *           SIG_DFL/IGN/unset.
 *
 * A handler that returns resumes the thread with the context it left, as on XNU:
 * after a signal somebody sent the program goes on; after a fault the instruction
 * runs again, and calls the handler again unless the handler mended the cause.
 */
int
mldr_sat_chain_fatal(int native_signo, siginfo_t *info, void *uctx)
{
    if (!mldr_sat_guest_handles(native_signo))
        return 0;
    sat_deliver_to_guest(native_signo, info, uctx);
    return 1;
}

long
mldr_sys_rt_sigaction(int linux_signo, const void *act, void *oldact,
                       size_t sigsetsize)
{
    /* Linux's own rt_sigaction entry point rejects any sigsetsize other
     * than sizeof(linux kernel-visible sigset_t) defensively against ABI
     * skew between caller and kernel; this bridge holds the wire struct
     * to the SAME fixed 8-byte linux_sigset_t this whole file assumes
     * (SPEC §0/§1), so a mismatch here means the caller and this file
     * disagree about the wire layout and must not proceed. */
    if (sigsetsize != sizeof(uint64_t))
        return -EINVAL;

    /* sat_linux_signo_to_freebsd() only answers the classic 1..31 range
     * (the schema's linux_to_freebsd signal pairs); anything outside that
     * (including realtime signals, which this 8-byte-sigset ABI cannot
     * represent past bit 63 anyway) is rejected up front rather than
     * silently masked into range. */
    int slot = sat_slot(linux_signo);
    if (slot < 0)
        return -EINVAL;

    struct linux_sigaction_wire in, out;
    const struct linux_sigaction_wire *wire_act =
        (act != NULL) ? &in : NULL;
    struct linux_sigaction_wire *wire_old =
        (oldact != NULL) ? &out : NULL;

    if (act != NULL && mldr_copyin(&in, act, sizeof(in)) != 0)
        return -EFAULT;

    /* START_INHERITED_HOLD */
    /* The first to put a handler over a signal the image was born ignoring is
     * dyld, whose table of dispositions starts empty. Until somebody has asked
     * what the signal was, such a handler is accepted and not installed. */
    if (linux_signo < 32 && (sat_held_ignored & (1u << (linux_signo - 1)))) {
        if (wire_old == NULL && wire_act != NULL &&
            wire_act->lsa_handler != SAT_LINUX_SIG_DFL &&
            wire_act->lsa_handler != SAT_LINUX_SIG_IGN)
            return 0;
        sat_held_ignored &= ~(1u << (linux_signo - 1));
    }
    /* END_INHERITED_HOLD */

    int native_signo = (linux_signo >= SAT_RT_FIRST)
        ? linux_signo : sat_linux_signo_to_freebsd(linux_signo);

    if (native_signo == 0 || sat_is_reserved_freebsd_signo(native_signo)) {
        /* A number with no FreeBSD counterpart: a quiet success, and the
         * registry is the only place its disposition can be read back from.
         *
         * SIGILL/SIGBUS/SIGSEGV/SIGSYS carry mldr's own syscall-trap
         * machinery (sigill_handler/sigsys_handler/crash_debug_handler).
         * A real sigaction(2) here would tear that mechanism down from
         * inside a call reached THROUGH it. Track the guest's request in
         * the registry only, and answer oldact from there — never from
         * the kernel, which always shows mldr's own handler for these
         * four. SPEC §5. This is the one deliberate "success without
         * doing the real thing" branch in this file, and it is mandatory
         * (not a placeholder) for the reason above. */
        struct sat_registry_entry *ent = &sat_registry[slot];

        if (wire_old != NULL) {
            if (ent->valid)
                *wire_old = ent->wire;
            else
                memset(wire_old, 0, sizeof(*wire_old));
        }
        if (wire_act != NULL) {
            ent->wire = *wire_act;
            ent->valid = true;
        }
        return (oldact != NULL) ? mldr_copyout(oldact, &out, sizeof(out)) == 0 ? 0 : -EFAULT : 0;
    }

    struct sigaction native_new, native_old;
    struct sigaction *pnew = NULL, *pold = (wire_old != NULL) ? &native_old : NULL;

    if (wire_act != NULL) {
        /* Record the guest's request BEFORE installing: the delivery
         * trampoline reads this table, so it must never be able to run with
         * a stale entry for a signal that arrives right after sigaction. */
        sat_registry[slot].wire = *wire_act;
        sat_registry[slot].valid = true;

        memset(&native_new, 0, sizeof(native_new));
        /* sa_handler/sa_sigaction share one union slot on FreeBSD. A real
         * handler is NOT installed raw: FreeBSD would call it with native
         * FreeBSD siginfo_t/ucontext_t while the guest expects the Linux
         * ABI (SPEC §5 open question #5). Install the ABI-bridging
         * trampoline instead. SIG_DFL/IGN/ERR are numerically identical on
         * both ABIs, so those go through raw. */
        if (wire_act->lsa_handler != SAT_LINUX_SIG_DFL &&
            wire_act->lsa_handler != SAT_LINUX_SIG_IGN &&
            wire_act->lsa_handler != SAT_LINUX_SIG_ERR) {
            native_new.sa_handler = (void (*)(int))sat_guest_handler_trampoline;
        } else {
            /* The default and ignored dispositions are the kernel's own, for SIGTRAP as
             * for any signal: the guest code that asks for a default action and sends
             * itself the signal gets it from the kernel, now or on leaving the handler. */
            native_new.sa_handler = (void (*)(int))wire_act->lsa_handler;
        }
        native_new.sa_flags = sat_flags_linux_to_native(wire_act->sa_flags,
                                                          wire_act->lsa_handler);

        sigemptyset(&native_new.sa_mask);
        /* wire_act->sa_mask is the 8-byte linux_sigset_t (SPEC §1) — bit
         * i-1 is Linux signal i, valid for i in 1..64, but only 1..31 can
         * ever be set here since that's all this 8-byte mask can encode
         * that also has any translation target below. */
        for (int ls = 1; ls <= 31; ls++) {
            if ((wire_act->sa_mask & (1ULL << (ls - 1))) == 0)
                continue;
            int ns = sat_linux_signo_to_freebsd(ls);
            if (ns > 0)
                sigaddset(&native_new.sa_mask, ns);
        }
        /* Same rationale as LINUX_SYS_rt_sigprocmask's existing handling
         * (freebsd_syscall_trap.c): SIGILL/SIGSYS are how every guest
         * syscall reaches mldr at all. A handler mask that blocks them
         * would disarm that mechanism for the duration of THIS handler's
         * execution — never honor a guest request to block either. */
        sigdelset(&native_new.sa_mask, SIGILL);
        sigdelset(&native_new.sa_mask, SIGSYS);
        /* Step 57: the guest's 8-byte sa_mask cannot name signals 65/66
         * (thread_suspend, S2C). Its RT handlers ask to block both while one
         * of them runs (sigexc.c handle_rt_signal); honor that natively. */
        if (native_signo == SAT_RT_FIRST || native_signo == SAT_RT_FIRST + 1) {
            sigaddset(&native_new.sa_mask, SAT_RT_FIRST);
            sigaddset(&native_new.sa_mask, SAT_RT_FIRST + 1);
        }

        pnew = &native_new;
    }

    long r = freebsd_raw_syscall(SYS_sigaction, native_signo, (long)pnew,
                              (long)pold, 0, 0, 0);
    if (r < 0)
        return r;

    if (wire_old != NULL) {
        wire_old->lsa_handler = (void *)native_old.sa_handler;
        wire_old->sa_flags = sat_flags_native_to_linux(native_old.sa_flags);

        wire_old->sa_mask = sat_sigset_to_linux(&native_old.sa_mask);

        /* FreeBSD's sigaction(2) has no sa_restorer field to read this
         * back from at all (SPEC §7 step 5) — the only source of truth is
         * this file's own registry of what the guest last sent for this
         * signal. If the guest never previously set a handler through
         * this path (e.g. it's asking for the still-default
         * disposition), there is nothing to echo and this is left NULL —
         * a guest that then tries to use that as a jump target would be
         * relying on undefined behavior already (default disposition has
         * no restorer to speak of on the Linux side either). */
        struct sat_registry_entry *ent = &sat_registry[slot];
        wire_old->sa_restorer = ent->valid ? ent->wire.sa_restorer : NULL;
        if (mldr_copyout(oldact, &out, sizeof(out)) != 0)
            return -EFAULT;
    }

    return 0;
}

/* START_INHERITED_IGNORE */
void
mldr_sigaction_inherit_ignored(uint32_t ignored)
{
    for (int ls = 1; ls <= 31; ls++) {
        struct linux_sigaction_wire act, old;

        if (ls == 9 || ls == 19) /* Linux SIGKILL, SIGSTOP */
            continue;
        memset(&act, 0, sizeof(act));
        if (ignored & (1u << (ls - 1)))
            act.lsa_handler = SAT_LINUX_SIG_IGN;
        else if (mldr_sys_rt_sigaction(ls, NULL, &old, sizeof(uint64_t)) != 0 ||
                 old.lsa_handler != SAT_LINUX_SIG_IGN)
            continue;
        (void)mldr_sys_rt_sigaction(ls, &act, NULL, sizeof(uint64_t));
    }
    /* SIGKILL and SIGSTOP are never asked about */
    sat_held_ignored = ignored & ~((1u << (9 - 1)) | (1u << (19 - 1)));
}
/* END_INHERITED_IGNORE */

/* START_EXECVE_KEEPING_IGNORED */
long
mldr_sigaction_execve(const char *path, char *const argv[], char *const envp[],
                      uint32_t ignored)
{
    struct sigaction ignore, saved[31];
    sigset_t stop, before;
    uint32_t changed = 0;
    long ret;

    memset(&ignore, 0, sizeof(ignore));
    ignore.sa_handler = SIG_IGN;
    for (int ls = 1; ls <= 31; ls++) {
        int ns;

        if ((ignored & (1u << (ls - 1))) == 0)
            continue;
        ns = sat_linux_signo_to_freebsd(ls);
        /* the syscall trap needs these in every thread up to the exec */
        if (ns == 0 || ns == SIGILL || ns == SIGTRAP || ns == SIGBUS ||
            ns == SIGSEGV || ns == SIGSYS)
            continue;
        if (freebsd_raw_syscall(SYS_sigaction, ns, (long)&ignore,
                                (long)&saved[ls - 1], 0, 0, 0) == 0)
            changed |= 1u << (ls - 1);
    }

    /* START_TRACEE_STOP_HELD */
    /* A tracee stop that arrives before the new image has a handler for it
     * ends the process. The mask and what is pending live through execve: it
     * stays blocked until the image installs one (LINUX_SYS_rt_sigaction). */
    sigemptyset(&stop);
    sigaddset(&stop, MLDR_TRACEE_STOP_SIGNAL);
    /* and the wake of a cancel, whose default action would end the new image */
    sigaddset(&stop, MLDR_CANCEL_SIGNAL);
    (void)freebsd_raw_syscall(SYS_sigprocmask, SIG_BLOCK, (long)&stop,
                              (long)&before, 0, 0, 0);

    ret = freebsd_raw_syscall(SYS_execve, (long)path, (long)argv, (long)envp,
                              0, 0, 0);

    (void)freebsd_raw_syscall(SYS_sigprocmask, SIG_SETMASK, (long)&before,
                              0, 0, 0, 0);
    /* END_TRACEE_STOP_HELD */

    for (int ls = 1; ls <= 31; ls++) {
        if (changed & (1u << (ls - 1)))
            (void)freebsd_raw_syscall(SYS_sigaction,
                                      sat_linux_signo_to_freebsd(ls),
                                      (long)&saved[ls - 1], 0, 0, 0, 0);
    }
    return ret;
}
/* END_EXECVE_KEEPING_IGNORED */

#endif /* DARLING_FREEBSD */
