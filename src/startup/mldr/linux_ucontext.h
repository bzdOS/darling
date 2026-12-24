/*
 * linux_ucontext.h — FreeBSD ucontext_t <-> Linux x86-64 ucontext ABI converter.
 *
 * purpose:  mldr executes Linux-ABI guest code (see freebsd_syscall_trap.c's
 *           "raw Linux-ABI syscalls" section — the upstream dyld/libdyld.dylib
 *           overlay makes real Linux syscalls, including rt_sigaction). When a
 *           signal reaches a guest-installed Linux signal handler, that
 *           handler is called with a `void *ucontext` third argument it
 *           expects to be a Linux `struct ucontext` (glibc/kernel ABI).
 *           FreeBSD's signal trampoline instead builds and passes a FreeBSD
 *           `ucontext_t`. The two have completely different field order and
 *           layout, so a raw pointer pass-through hands the guest handler
 *           garbage the moment it dereferences `uc_mcontext.gregs[...]` — the
 *           same class of bug documented for struct stat/sockaddr_un/
 *           sigaltstack elsewhere in this tree (see freebsd_syscall_trap.c
 *           top-of-file comment).
 *
 *           This header/source pair convert in both directions:
 *             freebsd_to_linux — before invoking the guest handler, so it
 *               reads registers in the layout it expects.
 *             linux_to_freebsd — after the guest handler returns, so any
 *               edits it made (RIP redirect for a signal-based longjmp,
 *               clearing a flag, etc.) are reflected back into the real
 *               FreeBSD ucontext_t that FreeBSD's kernel will restore from
 *               on sigreturn(2).
 *
 * Architecture: x86-64 only. mldr's Linux-ABI syscall trap (SIGSYS class 3 /
 *           raw-syscall trampoline patching, see freebsd_syscall_trap.c) is
 *           x86-64-only, so there is no aarch64 caller for this yet.
 *
 * Authoritative Linux x86-64 gregset layout: this project already has one
 * hand-verified Linux<->BSD ucontext converter, written for the XNU/Darling
 * BSD-syscall side of mldr (Linux guest -> Darling's *macOS*-flavoured BSD
 * ucontext, not FreeBSD's, but the Linux-side struct layout is identical
 * since it is dictated by the Linux kernel/glibc ABI, not by which BSD reads
 * it). See:
 *   src/external/xnu/darling/src/libsystem_kernel/emulation/include/conversion/signal/sigaction.h:118-124
 *     struct linux_gregset {
 *         long long r8, r9, r10, r11, r12, r13, r14, r15, rdi, rsi, rbp, rbx;
 *         long long rdx, rax, rcx, rsp, rip, efl;
 *         short cs, gs, fs, __pad0;
 *         long long err, trapno, oldmask, cr2;
 *     };
 *   and its consumer at .../emulation/src/conversion/signal/sigaction.c:118-124
 *     (copyreg() list confirms which named fields are actually populated:
 *     rax,rbx,rcx,rdx,rdi,rsi,rbp,rsp,r8-r15,rip,cs,fs,gs,efl — err/trapno/
 *     oldmask/cr2 are NOT touched by that converter, i.e. even the existing
 *     authoritative converter in this tree treats them as not-worth-forging
 *     on the outbound/inbound direction it implements).
 * This struct layout matches the well-known glibc/Linux x86-64
 * `mcontext_t.gregs[NGREG]` REG_* index order (R8..R15, RDI, RSI, RBP, RBX,
 * RDX, RAX, RCX, RSP, RIP, EFL, CSGSFS, ERR, TRAPNO, OLDMASK, CR2) — the
 * `short cs,gs,fs,__pad0` quartet here is the same 8 bytes as glibc's single
 * REG_CSGSFS slot, just spelled out field-by-field instead of as one opaque
 * greg_t.
 *
 * struct linux_ucontext_compat below is our OWN struct (defined in this file,
 * not included from XNU/Linux guest headers per the task constraint of not
 * pulling in guest headers), but its layout is copied field-for-field from
 * struct linux_ucontext / struct linux_mcontext at sigaction.h:184-210 so that
 * it is byte-compatible with what a Linux x86-64 signal handler expects to
 * find at the pointer it is handed.
 *
 * FreeBSD-side field names (mc_rdi, mc_rsi, mc_rax, mc_rip, mc_rsp, mc_rflags,
 * mc_r8..mc_r15, mc_trapno, mc_err) are taken from LIVE USE in this tree at
 * src/startup/mldr/freebsd_syscall_trap.c (e.g. lines 2551-2556, 2610-2620,
 * 2763-2777, 2798-2827) — that file already reads/writes exactly these
 * mcontext_t fields from real SIGSYS/SIGILL handlers on this codebase's
 * target FreeBSD 15.1, so they are confirmed to compile and match the field
 * names the FreeBSD <ucontext.h>/<machine/ucontext.h> on this project's
 * target actually uses. mc_trapno/mc_err are NOT used anywhere in
 * freebsd_syscall_trap.c itself (only named in the compiler-rt/OpenJDK BSD
 * shims under src/external/, which are third-party code for a related but
 * not identical struct) — see the honesty note in the .c file and the task
 * report for what is and is not confirmed.
 *
 * input/output/sideEffects: documented per-function below.
 */

#pragma once

#ifdef DARLING_FREEBSD

#include <stddef.h>
#include <stdint.h>
#include <ucontext.h>

/* ── Linux x86-64 struct linux_stack — sigaltstack(2) stack_t layout ───────
 * Field ORDER differs from FreeBSD's stack_t (ss_sp, ss_size, ss_flags):
 * Linux orders it (ss_sp, ss_flags, ss_size). Confirmed against this tree's
 * existing Linux-ABI converter at
 * src/external/xnu/darling/src/libsystem_kernel/emulation/include/xnu_syscall/bsd/impl/signal/sigaltstack.h:11-16
 * and the divergence is called out explicitly in this tree at
 * freebsd_syscall_trap.c:257-260 (LINUX_SYS_sigaltstack comment). */
struct linux_stack_compat {
    void          *ss_sp;
    int            ss_flags;
    unsigned long  ss_size;
};

/* In uc_stack.ss_flags of a handler's context: the handler was moved to the guest's
 * signal stack, uc_stack.ss_sp is the address below which the stack it interrupted
 * is free and uc_stack.ss_size is the guest rsp there. The context's rsp does not
 * say either when mldr's own frames were interrupted. Not an SS_* bit; the guest's
 * sigexc.c knows the value. */
#define MLDR_UC_STACK_FREE_TOP 0x40000000

/* ── Linux x86-64 general-purpose register set ──────────────────────────────
 * Field order and sizes copied verbatim from struct linux_gregset at
 * sigaction.h:118-124 (see file header comment above for the full citation
 * and why that struct is authoritative for the Linux side of this
 * conversion). This is the layout a Linux x86-64 signal handler's
 * `ucontext->uc_mcontext.gregs[...]` / named-field access expects. */
struct linux_gregset_compat {
    long long r8, r9, r10, r11, r12, r13, r14, r15;
    long long rdi, rsi, rbp, rbx;
    long long rdx, rax, rcx, rsp, rip, efl;
    /* Packed the same as glibc's single 8-byte REG_CSGSFS slot. */
    short cs, gs, fs, __pad0;
    /* err, trapno (x86 vector) and cr2 describe a processor fault and are filled
     * by mldr_ucontext_freebsd_to_linux; nothing reads them back. oldmask stays
     * zero: signal-mask translation is out of scope here. */
    long long err, trapno, oldmask, cr2;
};

/* ── Linux x86-64 FPU state (_fpstate) ──────────────────────────────────────
 * struct _fpstate of the guest (conversion/signal/sigaction.h): the 512-byte
 * FXSAVE area. Where the processor saves with XSAVE, the XSAVE header and the
 * extended components follow it, the last 48 bytes of the FXSAVE area say so
 * (struct linux_fpx_sw_bytes_compat) and a second magic ends the image.
 * FreeBSD keeps the same data in mc_fpstate and, with _MC_HASFPXSTATE, in
 * mc_xfpustate. */
#define LINUX_FXSAVE_SIZE          512
#define LINUX_FP_SW_OFFSET         464
#define LINUX_FP_XSTATE_MAGIC1     0x46505853u
#define LINUX_FP_XSTATE_MAGIC2     0x46505845u
#define LINUX_XSTATE_HEADER_SIZE   64
#define LINUX_UC_FP_XSTATE         0x1ul

struct linux_fpx_sw_bytes_compat {
    uint32_t magic1;
    uint32_t extended_size;     /* xstate_size and the second magic */
    uint64_t xfeatures;
    uint32_t xstate_size;
    uint32_t reserved[7];
};

struct linux_fpstate_compat {
    unsigned short cwd, swd, ftw, fop;
    unsigned long long rip, rdp;
    unsigned mxcsr, mxcr_mask;
    struct {
        unsigned short significand[4], exponent, padding[3];
    } _st[8];
    struct {
        unsigned element[4];
    } _xmm[16];
    unsigned padding[24];
};

/* ── Linux x86-64 mcontext ───────────────────────────────────────────────── */
struct linux_mcontext_compat {
    struct linux_gregset_compat gregs;
    /* The FPU image of the interrupted code, or NULL where the frame has none.
     * mldr_ucontext_freebsd_to_linux() leaves it NULL: the image needs memory,
     * which the delivery path gives it (mldr_fpstate_*). */
    struct linux_fpstate_compat *fpregs;
    unsigned long long __reserved[8];
};

/* ── Linux x86-64 ucontext ───────────────────────────────────────────────── */
struct linux_ucontext_compat {
    unsigned long                  uc_flags;
    struct linux_ucontext_compat  *uc_link;
    struct linux_stack_compat      uc_stack;
    struct linux_mcontext_compat   uc_mcontext;
    /*
     * uc_sigmask: the kernel-frame linux_sigset_t, 8 bytes on x86-64 (not the
     * 128-byte userspace sigset_t). mldr_ucontext_freebsd_to_linux() moves
     * register state only and zeroes it; whoever delivers the signal fills it
     * from the native context with the signal-number table it owns
     * (sigaction_translate.c, sat_interrupted_mask_to_linux()). The guest
     * computes the mask of its own handler from it, so a delivery path that
     * leaves it zero lets a nested handler unblock what it interrupted.
     */
    unsigned char uc_sigmask[8];
};

/*
 * purpose:    Convert a FreeBSD-native ucontext_t (as passed to a FreeBSD
 *             signal handler / captured at SIGSYS/SIGILL trap time in this
 *             tree) into the Linux x86-64 ucontext layout a Linux-ABI guest
 *             signal handler expects as its third argument.
 * input:      native — FreeBSD ucontext_t captured for the current signal
 *             (must not be NULL; caller owns its lifetime).
 * output:     *out is fully overwritten with the Linux-layout equivalent:
 *             all 16 general-purpose registers + rip/efl + cs/fs/gs are
 *             copied; uc_stack is NOT populated (see sideEffects); uc_flags
 *             is set to 0; uc_link is set to NULL; uc_sigmask is zeroed
 *             (see the field comment on struct linux_ucontext_compat);
 *             uc_mcontext.fpregs is set to NULL (see the field comment on
 *             struct linux_mcontext_compat); err/trapno/cr2 describe a
 *             processor fault, oldmask is zeroed.
 * sideEffects: none (pure read of *native, pure write of *out). uc_stack is
 *             left zeroed rather than derived from the FreeBSD ucontext's
 *             own alt-stack fields — mldr does not currently need a guest
 *             handler to see altstack info via ucontext (it would come from
 *             sigaltstack(2) emulation instead), and FreeBSD's ucontext_t
 *             stack fields (uc_stack) are FreeBSD's OWN altstack shape, not
 *             a 1:1 match for struct linux_stack_compat's semantics anyway.
 */
void mldr_ucontext_freebsd_to_linux(const ucontext_t *native,
                                     struct linux_ucontext_compat *out);

/*
 * purpose:    Convert a (possibly guest-handler-modified) Linux x86-64
 *             ucontext back into the FreeBSD-native ucontext_t that
 *             FreeBSD's kernel will restore from on return from the signal
 *             trampoline (sigreturn(2)). Needed because a Linux guest
 *             handler may deliberately rewrite registers — most commonly
 *             uc_mcontext.gregs[REG_RIP] for a signal-based non-local jump,
 *             but in principle any integer register.
 * input:      in — Linux ucontext as (possibly) modified by the guest
 *             handler that mldr_ucontext_freebsd_to_linux() built (must not
 *             be NULL).
 * output:     *native has its general-purpose registers (rdi, rsi, rdx, rcx,
 *             r8-r15, rbp, rbx, rax, rsp, rip, rflags) overwritten from
 *             *in's gregset. Segment registers (cs/fs/gs) are copied back as
 *             well, matching what mldr_ucontext_freebsd_to_linux() exported.
 *             Everything else in *native (uc_stack, uc_sigmask, uc_flags,
 *             mc_trapno/mc_err/mc_fsbase/mc_gsbase/FPU save area, etc.) is
 *             left untouched — this function only overwrites the specific
 *             mc_* fields it owns, so the caller's existing native ucontext
 *             (which the kernel filled in and which sigreturn(2) needs
 *             intact for anything this function doesn't know about) is not
 *             clobbered.
 * sideEffects: none beyond the *native writes described above. FPU state is
 *             written back by mldr_fpstate_linux_to_freebsd().
 */
void mldr_ucontext_linux_to_freebsd(const struct linux_ucontext_compat *in,
                                     ucontext_t *native);

/*
 * purpose:    Carry the FPU state of a native context to a handler of the
 *             guest and back, as fpregs of its ucontext.
 * input:      native - a context with its FPU state (mc_xfpustate readable).
 *             image - mldr_fpstate_image_size(native) bytes, 64-byte aligned.
 * output:     image_size is 0 where the context has no FPU state. The image
 *             carries the x87 and SSE registers and, where the processor has
 *             them, the AVX and AVX-512 ones; other components stay in the
 *             native frame only. linux_to_freebsd() takes the registers from
 *             the image and the layout from native: it has to be the context
 *             the image was made from.
 * sideEffects: none beyond *image and the FPU state of *native.
 */
size_t mldr_fpstate_xsave_len(const ucontext_t *native);
size_t mldr_fpstate_image_size(const ucontext_t *native);
void mldr_fpstate_freebsd_to_linux(const ucontext_t *native, void *image);
void mldr_fpstate_linux_to_freebsd(const void *image, ucontext_t *native);

#endif /* DARLING_FREEBSD */
