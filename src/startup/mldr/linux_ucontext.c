/*
 * linux_ucontext.c — implementation of the FreeBSD <-> Linux x86-64 ucontext
 * converter declared in linux_ucontext.h. See that file's header comment for
 * the full citation of where the Linux-side and FreeBSD-side field names
 * came from, and for what is deliberately NOT converted (signal mask) and
 * why.
 *
 * Both functions are plain, allocation-free field copies: no globals, no
 * dynamic memory, safe to call from inside a signal handler (this is
 * exactly the context mldr calls them from — see the raw-Linux-ABI
 * rt_sigaction emulation path in freebsd_syscall_trap.c).
 */

#ifdef DARLING_FREEBSD

#include "linux_ucontext.h"

#include <machine/trap.h>
#include <string.h>

/* START_TRAP_VECTOR */
/* Linux and macOS number the processor's traps by x86 vector, FreeBSD by codes of
 * its own.
 * output: the vector; 0 for a code with none, which includes the integer divide
 * fault, vector 0. */
static long long
mldr_trap_vector(long code)
{
    switch (code) {
    case T_TRCTRAP:   return 1;
    case T_BPTFLT:    return 3;
    case T_OFLOW:     return 4;
    case T_BOUND:     return 5;
    case T_PRIVINFLT: return 6;
    case T_DNA:       return 7;
    case T_TSSFLT:    return 10;
    case T_SEGNPFLT:  return 11;
    case T_STKFLT:    return 12;
    case T_PROTFLT:   return 13;
    case T_PAGEFLT:   return 14;
    case T_ARITHTRAP: return 16;
    case T_ALIGNFLT:  return 17;
    case T_XMMFLT:    return 19;
    default:          return 0;
    }
}
/* END_TRAP_VECTOR */

/*
 * purpose:    Convert a FreeBSD-native ucontext_t into the Linux x86-64
 *             ucontext layout a Linux-ABI guest signal handler expects.
 * input/output/sideEffects: see linux_ucontext.h.
 *
 * FreeBSD-side field names used below (mc_rdi, mc_rsi, mc_rdx, mc_rcx,
 * mc_r8..mc_r15, mc_rbp, mc_rbx, mc_rax, mc_rsp, mc_rip, mc_rflags) are
 * CONFIRMED against live use elsewhere in this tree — see
 * src/startup/mldr/freebsd_syscall_trap.c:2551-2556, 2610-2620, 2763-2777,
 * 2798-2827, which already reads/writes exactly these mcontext_t fields from
 * real FreeBSD 15.1 SIGSYS/SIGILL handlers in this codebase.
 *
 * mc_cs, mc_fs, mc_gs (16-bit segment selectors) are NOT used anywhere else
 * in this tree — freebsd_syscall_trap.c only ever touches mc_fsbase/
 * mc_gsbase (the 64-bit MSR-backed segment BASE addresses used for TLS, a
 * completely different pair of fields from the 16-bit selectors). The names
 * and 16-bit width used here are from the author's recollection of FreeBSD's
 * amd64 <machine/ucontext.h> struct mcontext layout, NOT verified against an
 * actual FreeBSD header in this session (no FreeBSD headers are available on
 * this Linux host — see the task's honesty requirement and the report's
 * "uncertainties" list). If mc_cs/mc_fs/mc_gs turn out to be named or sized
 * differently on the real target, this is the block to fix; everything else
 * in this function does not depend on them.
 */
void
mldr_ucontext_freebsd_to_linux(const ucontext_t *native,
                                struct linux_ucontext_compat *out)
{
    memset(out, 0, sizeof(*out));

    if (native == NULL || out == NULL)
        return;

    const mcontext_t *mc = &native->uc_mcontext;
    struct linux_gregset_compat *g = &out->uc_mcontext.gregs;

    g->r8  = (long long)mc->mc_r8;
    g->r9  = (long long)mc->mc_r9;
    g->r10 = (long long)mc->mc_r10;
    g->r11 = (long long)mc->mc_r11;
    g->r12 = (long long)mc->mc_r12;
    g->r13 = (long long)mc->mc_r13;
    g->r14 = (long long)mc->mc_r14;
    g->r15 = (long long)mc->mc_r15;

    g->rdi = (long long)mc->mc_rdi;
    g->rsi = (long long)mc->mc_rsi;
    g->rbp = (long long)mc->mc_rbp;
    g->rbx = (long long)mc->mc_rbx;

    g->rdx = (long long)mc->mc_rdx;
    g->rax = (long long)mc->mc_rax;
    g->rcx = (long long)mc->mc_rcx;
    g->rsp = (long long)mc->mc_rsp;
    g->rip = (long long)mc->mc_rip;
    g->efl = (long long)mc->mc_rflags;

    /* Segment selectors — see the function-header caveat above: field names
     * and width are UNVERIFIED against a real FreeBSD amd64 header in this
     * session. */
    g->cs = (short)mc->mc_cs;
    g->gs = (short)mc->mc_gs;
    g->fs = (short)mc->mc_fs;
    g->__pad0 = 0;

    /* START_FAULT_WORDS */
    /* A handler that mends a fault reads the address it was at and whether it was a
     * write. oldmask stays zero: the delivery path translates the signal mask. */
    g->trapno = mldr_trap_vector(mc->mc_trapno);
    g->err = g->trapno != 0 ? (long long)mc->mc_err : 0;
    g->cr2 = mc->mc_trapno == T_PAGEFLT ? (long long)mc->mc_addr : 0;
    /* END_FAULT_WORDS */

    /* uc_flags / uc_link: no equivalent concept is tracked by mldr today;
     * left zero/NULL (already zeroed by the memset above). */

    /* uc_stack: intentionally left zeroed — see linux_ucontext.h's
     * mldr_ucontext_freebsd_to_linux() sideEffects comment. */

    /* uc_mcontext.fpregs: set by the delivery path, which has the memory. */
    out->uc_mcontext.fpregs = (struct linux_fpstate_compat *)0;

    /* uc_sigmask: filled by the delivery path — see the struct
     * linux_ucontext_compat.uc_sigmask comment in linux_ucontext.h. */
}

/*
 * purpose:    Write a (possibly guest-handler-modified) Linux x86-64
 *             ucontext's general-purpose registers back into the
 *             FreeBSD-native ucontext_t that will actually be restored by
 *             sigreturn(2).
 * input/output/sideEffects: see linux_ucontext.h.
 */
void
mldr_ucontext_linux_to_freebsd(const struct linux_ucontext_compat *in,
                                ucontext_t *native)
{
    if (in == NULL || native == NULL)
        return;

    mcontext_t *mc = &native->uc_mcontext;
    const struct linux_gregset_compat *g = &in->uc_mcontext.gregs;

    mc->mc_r8  = (__typeof__(mc->mc_r8))g->r8;
    mc->mc_r9  = (__typeof__(mc->mc_r9))g->r9;
    mc->mc_r10 = (__typeof__(mc->mc_r10))g->r10;
    mc->mc_r11 = (__typeof__(mc->mc_r11))g->r11;
    mc->mc_r12 = (__typeof__(mc->mc_r12))g->r12;
    mc->mc_r13 = (__typeof__(mc->mc_r13))g->r13;
    mc->mc_r14 = (__typeof__(mc->mc_r14))g->r14;
    mc->mc_r15 = (__typeof__(mc->mc_r15))g->r15;

    mc->mc_rdi = (__typeof__(mc->mc_rdi))g->rdi;
    mc->mc_rsi = (__typeof__(mc->mc_rsi))g->rsi;
    mc->mc_rbp = (__typeof__(mc->mc_rbp))g->rbp;
    mc->mc_rbx = (__typeof__(mc->mc_rbx))g->rbx;

    mc->mc_rdx = (__typeof__(mc->mc_rdx))g->rdx;
    mc->mc_rax = (__typeof__(mc->mc_rax))g->rax;
    mc->mc_rcx = (__typeof__(mc->mc_rcx))g->rcx;
    mc->mc_rsp = (__typeof__(mc->mc_rsp))g->rsp;
    /* mc_rip is the field most likely to have been deliberately changed by
     * the guest handler (signal-based longjmp, or a handler that fixes up
     * the faulting instruction and wants to resume elsewhere) — this is the
     * whole reason a *return* conversion is needed at all, per the task's
     * "obработчик может изменить регистры" motivation. */
    mc->mc_rip = (__typeof__(mc->mc_rip))g->rip;
    mc->mc_rflags = (__typeof__(mc->mc_rflags))g->efl;

    /* Segment selectors — same UNVERIFIED-field-name caveat as in
     * mldr_ucontext_freebsd_to_linux() above. */
    mc->mc_cs = (__typeof__(mc->mc_cs))g->cs;
    mc->mc_gs = (__typeof__(mc->mc_gs))g->gs;
    mc->mc_fs = (__typeof__(mc->mc_fs))g->fs;

    /* Everything else in *native (mc_trapno, mc_err, mc_addr, mc_fsbase,
     * mc_gsbase, mc_fpstate/mc_ownedfp/mc_fpformat, uc_stack, uc_sigmask,
     * uc_flags, ...) is deliberately left untouched: this function only
     * owns the general-purpose integer registers it read out of the Linux
     * side. FreeBSD's kernel-filled values for everything else must survive
     * unmodified for sigreturn(2) to work correctly (e.g. mc_fsbase/
     * mc_gsbase — see the arch_prctl-related comments at
     * freebsd_syscall_trap.c:2309-2318 for why sigreturn is picky about
     * these two specifically). */
}

/* START_FPSTATE */
/* XSAVE state components and where the standard format ends each of them */
#define MLDR_XFEATURE_LEGACY       0x3ull
#define MLDR_XFEATURE_AVX          0x4ull
#define MLDR_XFEATURE_AVX512       0xe0ull
#define MLDR_XSTATE_AVX_END        832
#define MLDR_XSTATE_AVX512_END     2688

/* Where the image ends: after FXSAVE where the frame has nothing else, else after
 * the last component a handler of the guest knows. FreeBSD marks every component
 * it saves as present, in its initial state or not. */
static size_t
mldr_fpstate_image_end(const mcontext_t *mc)
{
    if (!(mc->mc_flags & _MC_HASFPXSTATE) ||
        mc->mc_xfpustate_len < LINUX_XSTATE_HEADER_SIZE)
        return LINUX_FXSAVE_SIZE;

    uint64_t bv;
    memcpy(&bv, (const void *)(uintptr_t)mc->mc_xfpustate, sizeof(bv));
    size_t end = (bv & MLDR_XFEATURE_AVX512) ? MLDR_XSTATE_AVX512_END
               : (bv & MLDR_XFEATURE_AVX) ? MLDR_XSTATE_AVX_END
               : LINUX_FXSAVE_SIZE + LINUX_XSTATE_HEADER_SIZE;
    size_t held = LINUX_FXSAVE_SIZE + (size_t)mc->mc_xfpustate_len;
    return end < held ? end : held;
}

static uint64_t
mldr_fpstate_image_features(size_t end)
{
    uint64_t features = MLDR_XFEATURE_LEGACY;
    if (end >= MLDR_XSTATE_AVX_END)
        features |= MLDR_XFEATURE_AVX;
    if (end >= MLDR_XSTATE_AVX512_END)
        features |= MLDR_XFEATURE_AVX512;
    return features;
}

/* The part of the XSAVE area the image reads and writes: what delivery has to set
 * aside. sigreturn(2) keeps the thread's own data for a component that does not fit. */
size_t
mldr_fpstate_xsave_len(const ucontext_t *native)
{
    const mcontext_t *mc = &native->uc_mcontext;
    if (!(mc->mc_flags & _MC_HASFPXSTATE))
        return 0;
    size_t end = mldr_fpstate_image_end(mc);
    return end > LINUX_FXSAVE_SIZE ? end - LINUX_FXSAVE_SIZE
                                   : (size_t)mc->mc_xfpustate_len;
}

size_t
mldr_fpstate_image_size(const ucontext_t *native)
{
    const mcontext_t *mc = &native->uc_mcontext;
    if (mc->mc_fpformat != _MC_FPFMT_XMM || mc->mc_ownedfp == _MC_FPOWNED_NONE)
        return 0;
    size_t end = mldr_fpstate_image_end(mc);
    return end == LINUX_FXSAVE_SIZE ? end : end + sizeof(uint32_t);
}

void
mldr_fpstate_freebsd_to_linux(const ucontext_t *native, void *image)
{
    const mcontext_t *mc = &native->uc_mcontext;
    unsigned char *out = image;
    const size_t end = mldr_fpstate_image_end(mc);

    memcpy(out, mc->mc_fpstate, LINUX_FXSAVE_SIZE);
    memset(out + LINUX_FP_SW_OFFSET, 0, LINUX_FXSAVE_SIZE - LINUX_FP_SW_OFFSET);
    if (end == LINUX_FXSAVE_SIZE)
        return;

    memcpy(out + LINUX_FXSAVE_SIZE, (const void *)(uintptr_t)mc->mc_xfpustate,
           end - LINUX_FXSAVE_SIZE);
    uint64_t bv;
    memcpy(&bv, out + LINUX_FXSAVE_SIZE, sizeof(bv));
    bv &= mldr_fpstate_image_features(end);
    memcpy(out + LINUX_FXSAVE_SIZE, &bv, sizeof(bv));

    const struct linux_fpx_sw_bytes_compat sw = {
        .magic1 = LINUX_FP_XSTATE_MAGIC1,
        .extended_size = (uint32_t)(end + sizeof(uint32_t)),
        .xfeatures = bv | MLDR_XFEATURE_LEGACY,
        .xstate_size = (uint32_t)end,
    };
    memcpy(out + LINUX_FP_SW_OFFSET, &sw, sizeof(sw));
    const uint32_t magic2 = LINUX_FP_XSTATE_MAGIC2;
    memcpy(out + end, &magic2, sizeof(magic2));
}

void
mldr_fpstate_linux_to_freebsd(const void *image, ucontext_t *native)
{
    mcontext_t *mc = &native->uc_mcontext;
    const unsigned char *in = image;
    const size_t end = mldr_fpstate_image_end(mc);

    /* the bytes after the registers are the software's, not the processor's */
    memcpy(mc->mc_fpstate, in, LINUX_FP_SW_OFFSET);
    if (end == LINUX_FXSAVE_SIZE)
        return;

    unsigned char *xstate = (unsigned char *)(uintptr_t)mc->mc_xfpustate;
    const uint64_t carried = mldr_fpstate_image_features(end);
    uint64_t had, bv;
    memcpy(&had, xstate, sizeof(had));
    memcpy(&bv, in + LINUX_FXSAVE_SIZE, sizeof(bv));
    /* sigreturn(2) refuses a component the processor does not save */
    bv = (had & ~carried) | (bv & had & carried);
    memcpy(xstate + LINUX_XSTATE_HEADER_SIZE,
           in + LINUX_FXSAVE_SIZE + LINUX_XSTATE_HEADER_SIZE,
           end - LINUX_FXSAVE_SIZE - LINUX_XSTATE_HEADER_SIZE);
    memcpy(xstate, &bv, sizeof(bv));
}
/* END_FPSTATE */

#endif /* DARLING_FREEBSD */
