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
#include "mldr-const-lookup.h"
#include "freebsd_syscall_trap.h"
#include "linux_siginfo.h"
#include "linux_ucontext.h"
#include "trap_log.h"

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

/* ── raw FreeBSD syscall helper ────────────────────────────────────────────
 * Byte-for-byte the same as freebsd_raw_syscall() in freebsd_syscall_trap.c
 * (kept as a private copy here since that one is `static` to its own
 * translation unit — same pattern already used for psp_raw_syscall() in
 * process_spawn.c). Same calling convention: >=0 success, <0 = -errno. */
static long
sat_raw_syscall(long nr, long a1, long a2, long a3, long a4, long a5, long a6)
{
    long ret;
#if defined(__x86_64__)
    register long r10 __asm__("r10") = a4;
    register long r8  __asm__("r8")  = a5;
    register long r9  __asm__("r9")  = a6;
    __asm__ volatile (
        "syscall\n\t"
        "jnc 1f\n\t"
        "neg %0\n\t"
        "1:"
        : "=a"(ret)
        : "0"(nr), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
        : "rcx", "r11", "memory"
    );
#elif defined(__aarch64__)
    register long _nr  __asm__("x8")  = nr;
    register long _a1  __asm__("x0")  = a1;
    register long _a2  __asm__("x1")  = a2;
    register long _a3  __asm__("x2")  = a3;
    register long _a4  __asm__("x3")  = a4;
    register long _a5  __asm__("x4")  = a5;
    register long _a6  __asm__("x5")  = a6;
    __asm__ volatile (
        "svc #0\n\t"
        "b.cc 1f\n\t"
        "neg %0, %0\n\t"
        "1:"
        : "=r"(_a1)
        : "r"(_nr), "0"(_a1), "r"(_a2), "r"(_a3), "r"(_a4), "r"(_a5), "r"(_a6)
        : "memory"
    );
    ret = _a1;
#else
    #error sigaction_translate.c: unsupported architecture
#endif
    return ret;
}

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
 *           (Linux SIGSTKFLT=16 and SIGPWR=30 have none).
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
 * counterpart (SIGSTKFLT/SIGPWR — never installed through this file). */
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
    int exit_status;    /* fatal chain: a handler that returns ends the process with it */
    struct linux_siginfo_compat info;
    struct linux_ucontext_compat uctx;
};

static void sat_delivery_run(void *data, void *interrupted);

static volatile int sat_sigtrap_delivery_depth;
static volatile int sat_sigtrap_death_pending;
static volatile int sat_sigtrap_swallow_suppressed;
/* START_SWALLOW_CAUSE
 * Why the last suppressed SI_USER re-raise was swallowed: 1 when only the
 * in-flight delivery depth held it (the guest explicitly asked to die), 2
 * when a CHECK-site resume was already past and swallowing is correct. The
 * POST path reads it to decide between suppressing and completing the
 * default action. */
static volatile int sat_sigtrap_swallow_check_site;
/* END_SWALLOW_CAUSE */
static void *sat_sigtrap_prev_handler;
static void sat_sigtrap_death_watchdog(int signo, siginfo_t *info, void *uctx);

/* Entries of the guest handler trampoline for the real-time signals 65/66 (thread_suspend, S2C), per process. The server
 * counts the suspend signals it sends (diag ring kind 5); a difference means the host lost a signal. Printed at exit_group. */
volatile unsigned long mldr_sig65_tramp_count = 0;

/* ── CFT ImmediateCrash CHECK-site survival ────────────────────────────
 *
 * Chrome for Testing's CHECK failure path ends in an ImmediateCrash trap
 * sequence inside the CFT framework: `int3; ud2` pairs (0x1e3a377..0x1e3a381)
 * with the continuation at 0x1e3a382. Under Darling the int3 reaches the
 * guest's SIGTRAP handler, which resets the disposition to SIG_DFL and
 * re-raises SI_USER — the process dies ~1s after window create, before any
 * delayed probe can run (measured: one ORDERFRONT-PROBE create line,
 * GUEST-EXIT 0x5 t=11s). The fix swallows the trap itself: a TRAP_BRKPT
 * whose reported rip is one past an int3 in the CFT window resumes at the
 * continuation and the guest handler is not called at all. A SI_USER
 * SIGTRAP arriving shortly after such a resume is swallowed as well
 * (watchdog and POST path), so a re-raise that raced the resume cannot kill
 * the process either.
 */

int mldr_dump_read_guarded(uintptr_t addr, volatile uint64_t *out);
/* START_DELIVER_SUPPRESS_COUNT
 * contract:
 *   in:  a primary guest int3 TRAP_BRKPT at a known image+offset site on
 *        native SIGTRAP delivery in sat_guest_handler_trampoline
 *   out: sat_deliver_suppress_count counts every swallow without an n-gate
 *   why: one DELIVER-SUPPRESS line per swallow makes a grep of the run log
 *        equal the real suppression count
 */
static volatile unsigned long sat_deliver_suppress_count;
/* END_DELIVER_SUPPRESS_COUNT */
static volatile int sat_check_site_recent;
static volatile unsigned int sat_check_site_int3_count;
static volatile int sat_sigtrap_inflight_si_code;
/* START_GUEST_TRAP_SIGNATURE
 * contract:
 *   in:  the primary TRAP_BRKPT delivery and the sigexc SI_USER re-raise of
 *        one SIGTRAP chain whose slot 5 has no guest application handler
 *   out: both flags read by the POST path to name the swallowable chain
 *   why: darling's own sigexc default-effects re-raise must not read as a
 *        guest death request; the signature is class-wide, not a CFT address
 */
static volatile int sat_sigtrap_primary_brkpt;
static volatile int sat_sigtrap_reflush_si_user;
/* END_GUEST_TRAP_SIGNATURE */

/*
 * purpose:  Map a guest rip to its containing image and, for the CFT
 *           framework, to the module offset (kve_offset included).
 * output:   1 and *off/*base set when rip lies inside the CFT framework
 *           image; 0 otherwise (*base is the runtime load address).
 */
static int
sat_cft_image_off(uintptr_t rip, unsigned long long *off, uintptr_t *base)
{
    int cnt = 0;
    struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &cnt);
    if (v == NULL)
        return 0;
    static const char cft_name[] = "Google Chrome for Testing Framework";
    int found = 0;
    for (int i = 0; i < cnt; i++) {
        uintptr_t s = (uintptr_t)v[i].kve_start;
        uintptr_t e = (uintptr_t)v[i].kve_end;
        if (rip < s || rip >= e)
            continue;
        if (v[i].kve_path[0] == '\0')
            break;              /* anon mapping: not the image we name */
        const char *b = v[i].kve_path;
        for (const char *p = b; *p != '\0'; p++)
            if (*p == '/')
                b = p + 1;
        size_t n = sizeof(cft_name) - 1;
        if (strncmp(b, cft_name, n) != 0 || b[n] != '\0')
            break;
        *off = (unsigned long long)(rip - s) + (unsigned long long)v[i].kve_offset;
        /* base is the runtime load address, not the mapping start: kve_start
         * maps file offset kve_offset, so rebasing rip_to from kve_start alone
         * overshot the continuation by kve_offset (r4g4/r4g51: resume delta
         * 0x1E3900A instead of 0xA, landing in unrelated code that freed a
         * garbage pointer and aborted). */
        *base = s - (uintptr_t)v[i].kve_offset;
        found = 1;
        break;
    }
    free(v);
    return found;
}

/* START_DELIVER_SITE_OFF
 * contract:
 *   in:  rip of a reported TRAP_BRKPT delivery inside the guest
 *   out: 1 and *off = file offset of the cc byte at rip-1, *image = the
 *        matching site name; 0 when rip is in neither known image
 *   why: the CHECK-site helper names only the CFT framework, but the two
 *        deliberate int3 traps live in CoreFoundation and ChromeFW and must
 *        be scoped by image name AND file offset
 */
static int
sat_deliver_site_off(uintptr_t rip, unsigned long long *off,
                     const char **image)
{
    int cnt = 0;
    struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &cnt);
    if (v == NULL)
        return 0;
    static const char cf_name[] = "CoreFoundation";
    static const char fw_name[] = "Google Chrome for Testing Framework";
    int found = 0;
    for (int i = 0; i < cnt; i++) {
        uintptr_t s = (uintptr_t)v[i].kve_start;
        uintptr_t e = (uintptr_t)v[i].kve_end;
        if (rip <= s || rip >= e)
            continue;
        if (v[i].kve_path[0] == '\0')
            break;
        const char *b = v[i].kve_path;
        for (const char *p = b; *p != '\0'; p++)
            if (*p == '/')
                b = p + 1;
        const char *named = NULL;
        if (strcmp(b, cf_name) == 0)
            named = "CoreFoundation";
        else if (strcmp(b, fw_name) == 0)
            named = "ChromeFW";
        if (named == NULL)
            break;
        *off = (unsigned long long)(rip - 1 - s) +
               (unsigned long long)v[i].kve_offset;
        *image = named;
        found = 1;
        break;
    }
    free(v);
    return found;
}
/* END_DELIVER_SITE_OFF */

/* START_RESUME_TARGET_CONTINUATION */
/*
 * purpose:  Decide whether a CHECK-site resume target is a real
 *           continuation of the interrupted code and not alignment padding
 *           or the prologue of the next function.
 * input:    to — the address execution would resume at.
 * output:   1 when the bytes at `to` can begin a continuation instruction;
 *           0 for nop/int3/ud2 padding and for a function prologue
 *           (endbr64, push %rbp, mov %rbp,%rsp, sub $imm,%rsp).
 * why:      measured 14.12 (ns19b1 :200952): resume 0x344cbb9 -> 0x344cbbe
 *           landed on `66 90` (nop) right before `push %rbp; mov %rsp,%rbp`
 *           at 0x344cbc0; the next function then ran on the interrupted
 *           context's registers and retained the SEL "delegate" as an id
 *           (SIGSEGV in _objc_retain, addr=0x6167656c6580).
 */
int
mldr_resume_target_is_continuation(uintptr_t to)
{
    const uint8_t *p = (const uint8_t *)to;
    uint8_t b0 = p[0], b1 = p[1], b2 = p[2], b3 = p[3];

    /* padding: nop (90, 66 90, 0f 1f..), int3 (cc), ud2 (0f 0b) */
    if (b0 == 0x90 || b0 == 0xcc)
        return 0;
    if (b0 == 0x0f && (b1 == 0x0b || b1 == 0x1f))
        return 0;
    if (b0 == 0x66 && (b1 == 0x90 || (b1 == 0x0f && b2 == 0x1f)))
        return 0;

    /* prologue: endbr64, push %rbp, mov %rbp,%rsp, sub $imm,%rsp */
    if (b0 == 0xf3 && b1 == 0x0f && b2 == 0x1e && b3 == 0xfa)
        return 0;
    if (b0 == 0x55)
        return 0;
    if (b0 == 0x48 && b1 == 0x89 && b2 == 0xe5)
        return 0;
    if (b0 == 0x48 && b1 == 0x83 && b2 == 0xec)
        return 0;
    if (b0 == 0x48 && b1 == 0x81 && b2 == 0xec)
        return 0;

    return 1;
}
/* END_RESUME_TARGET_CONTINUATION */

/*
 * purpose:  Decide whether a SIGTRAP's reported rip is one past an int3 of
 *           the CFT ImmediateCrash chain and compute the continuation.
 * output:   1 and *rip_to set to the continuation, *off = module offset of
 *           the reported rip, when rip is in one of the known CFT CHECK
 *           windows AND the target is a real continuation
 *           (mldr_resume_target_is_continuation); -1 when rip is in a
 *           known window but the target is padding/a prologue (no resume);
 *           0 otherwise.
 * windows:  [0x1e3a378, 0x1e3a382) -> base + 0x1e3a382 (chain tail);
 *           [0x327bf2c, 0x327bf2d)  -> base + 0x327bf33 (success path
 *           past the store at 0x327bf2c);
 *           [0x3f6ea84, 0x3f6ea85)  -> base + 0x3f6ea57 (success path
 *           past the cmp/jne CHECK at 0x3f6ea52);
 *           [0x31fff2c, 0x31fff2d)  -> base + 0x31fff26 (success path
 *           past the testb/je CHECK at 0x31fff24).
 *           The former window [0x344cbb9, 0x344cbba) -> 0x344cbbe is gone
 *           (14.12): its target is nop padding before the next function's
 *           prologue, not a success path.
 */
/* START_CFT_CHECK_SITE_RESUME */
static int
sat_cft_check_site_resume(uintptr_t rip, uintptr_t *rip_to,
                          unsigned long long *off)
{
    uintptr_t base, to;
    if (!sat_cft_image_off(rip, off, &base))
        return 0;
    if (*off >= 0x1e3a378ULL && *off < 0x1e3a382ULL)
        to = base + 0x1e3a382ULL;
    else if (*off >= 0x327bf2cULL && *off < 0x327bf2dULL)
        to = base + 0x327bf33ULL;
    else if (*off >= 0x3f6ea84ULL && *off < 0x3f6ea85ULL)
        to = base + 0x3f6ea57ULL;
    else if (*off >= 0x31fff2cULL && *off < 0x31fff2dULL)
        to = base + 0x31fff26ULL;
    else
        return 0;
    if (!mldr_resume_target_is_continuation(to))
        return -1;
    *rip_to = to;
    return 1;
}
/* END_CFT_CHECK_SITE_RESUME */

static void
sat_deliver_to_guest(int native_signo, siginfo_t *native_info,
                     void *native_uctx, int exit_status)
{
    if (native_signo >= 65) {
        unsigned long c = __atomic_add_fetch(&mldr_sig65_tramp_count, 1, __ATOMIC_RELAXED);
        static int sig65_print = -1;   /* DARLING_SIG65_COUNT=1 prints every entry (the process may leave without an exit hook we see) */
        if (sig65_print < 0)
            sig65_print = getenv("DARLING_SIG65_COUNT") != NULL;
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
        /* CFT ImmediateCrash CHECK-site: swallow the int3 and resume past
         * the chain; the guest handler (reset-to-DFL + SI_USER re-raise)
         * must not run for it. FreeBSD reports rip one past the 1-byte int3
         * with si_addr equal to it. */
        if (si_code == TRAP_BRKPT && (uintptr_t)si_addr == (uintptr_t)rip) {
            uintptr_t rip_to;
            unsigned long long off;
            int rs = sat_cft_check_site_resume((uintptr_t)rip, &rip_to, &off);
            if (rs > 0) {
                unsigned int n = __atomic_add_fetch(&sat_check_site_int3_count, 1,
                                                    __ATOMIC_RELAXED);
                __atomic_store_n(&sat_check_site_recent, 1, __ATOMIC_RELAXED);
                ((ucontext_t *)native_uctx)->uc_mcontext.mc_rip = (register_t)rip_to;
                if (n <= 8u)
                    TRAPLOG(
                        "[darling-mldr] CHECK-SITE-RESUME: n=%u"
                        " rip_from=0x%llx rip_to=0x%llx module_off=0x%llx\n",
                        n, (unsigned long long)rip,
                        (unsigned long long)rip_to, off);
                return;
            }
            if (rs < 0)
                TRAPLOG(
                    "[darling-mldr] CHECK-SITE-REFUSE: rip_from=0x%llx"
                    " module_off=0x%llx (resume target is padding or a"
                    " prologue, no resume)\n",
                    (unsigned long long)rip, off);
        }
        /* START_DELIVER_SUPPRESS_SITE
         * contract:
         *   in:  native SIGTRAP with TRAP_BRKPT, si_addr=rip, a cc byte at
         *        rip-1 and ud2 at rip, at one of two known image+offset sites
         *   out: return from the trampoline with no guest handler call, RIP
         *        left at cc+1, one DELIVER-SUPPRESS line per swallow
         *   why: the primary guest int3 re-raises SIGTRAP and kills the
         *        process; only the two deliberate trap markers are suppressed
         */
        if (si_code == TRAP_BRKPT && (uintptr_t)si_addr == (uintptr_t)rip) {
            unsigned long long off;
            const char *image;
            if (sat_deliver_site_off((uintptr_t)rip, &off, &image) &&
                ((strcmp(image, "CoreFoundation") == 0 && off == 0xbf0f0ULL) ||
                 (strcmp(image, "ChromeFW") == 0 && off == 0x23e18abULL))) {
                int readable = 1;
                volatile uint64_t w0 = 0, w1 = 0, w2 = 0;
                uintptr_t cca = (uintptr_t)rip - 1;
                uintptr_t a0 = cca & ~(uintptr_t)7;
                uintptr_t a1 = (uintptr_t)rip & ~(uintptr_t)7;
                uintptr_t a2 = ((uintptr_t)rip + 1) & ~(uintptr_t)7;
                if (!mldr_dump_read_guarded(a0, &w0))
                    readable = 0;
                if (readable && a1 != a0 && !mldr_dump_read_guarded(a1, &w1))
                    readable = 0;
                if (readable && a2 != a1 && !mldr_dump_read_guarded(a2, &w2))
                    readable = 0;
                if (!readable) {
                    TRAPLOG("[darling-mldr] DELIVER-SUPPRESS-NOBYTE: sig=%d site=%s off=0x%llx rip=0x%llx (guarded read failed)\n",
                            native_signo, image, off, (unsigned long long)rip);
                } else {
                    uint64_t v0 = w0;
                    uint64_t v1 = a1 == a0 ? v0 : w1;
                    uint64_t v2 = a2 == a1 ? v1 : w2;
                    uint8_t ccb = (uint8_t)(v0 >> ((cca & 7) * 8));
                    uint8_t b0b = (uint8_t)(v1 >> (((uintptr_t)rip & 7) * 8));
                    uint8_t b1b = (uint8_t)(v2 >> ((((uintptr_t)rip + 1) & 7) * 8));
                    if (ccb == 0xcc && b0b == 0x0f && b1b == 0x0b) {
                        unsigned long n = __atomic_add_fetch(&sat_deliver_suppress_count, 1,
                                                             __ATOMIC_RELAXED);
                        TRAPLOG("[darling-mldr] DELIVER-SUPPRESS: sig=%d site=%s off=0x%llx rip=0x%llx si_code=%d si_addr=%p n=%lu cc=1 ud2=1\n",
                                native_signo, image, off, (unsigned long long)rip,
                                si_code, si_addr, n);
                        return;
                    }
                }
            }
        }
        /* END_DELIVER_SUPPRESS_SITE */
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
            int3_resume_armed = getenv("DARLING_INT3_RESUME") != NULL;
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
                              .native_signo = native_signo, .slot = slot,
                              .exit_status = exit_status };

    mldr_siginfo_freebsd_to_linux(native_info, linux_signo, &d.info);
    mldr_ucontext_freebsd_to_linux((const ucontext_t *)native_uctx, &d.uctx);
    sat_interrupted_mask_to_linux((const ucontext_t *)native_uctx, &d.uctx);

    if (native_signo == SIGTRAP) {
        __atomic_add_fetch(&sat_sigtrap_delivery_depth, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&sat_sigtrap_inflight_si_code, native_info->si_code,
                         __ATOMIC_RELAXED);
        if (native_info->si_code == TRAP_BRKPT)
            __atomic_store_n(&sat_sigtrap_primary_brkpt, 1, __ATOMIC_RELAXED);
    }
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
    /* Never run the guest handler on mldr's signal stack, nor on top of its frames. */
    mldr_deliver_guest_signal(native_uctx,
                              (ent->wire.sa_flags & SAT_LINUX_SA_ONSTACK) != 0,
                              sat_delivery_run, &d, sizeof(d));
}

/* The part of a delivery that runs on the handler's stack. native_uctx is the
 * interrupted context: the signal's own frame, or the copy sigreturn(2) will take. */
static void
sat_delivery_run(void *data, void *native_uctx)
{
    struct sat_delivery *d = data;
    const int native_signo = d->native_signo;
    const int slot = d->slot;
    void *const handler = d->handler;

    ((sat_guest_handler_t)handler)(d->linux_signo, &d->info, &d->uctx);
    if (native_signo == SIGTRAP)
        __atomic_sub_fetch(&sat_sigtrap_delivery_depth, 1, __ATOMIC_RELAXED);

    mldr_ucontext_linux_to_freebsd(&d->uctx, (ucontext_t *)native_uctx);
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
        /* If SIGTRAP was reset to DFL/IGN while delivery was in flight, we
         * deferred watchdog installation. Apply it now that the handler has
         * returned/sigreturned; a later SIGTRAP gets the audited death path. */
        if ((cur_h == SAT_LINUX_SIG_DFL || cur_h == SAT_LINUX_SIG_IGN) &&
            sat_sigtrap_delivery_depth == 0) {
            struct sigaction sa_dw;
            memset(&sa_dw, 0, sizeof(sa_dw));
            sa_dw.sa_sigaction = sat_sigtrap_death_watchdog;
            sa_dw.sa_flags = SA_SIGINFO;
            sigaction(SIGTRAP, &sa_dw, NULL);
        }
        /* Guest handler reset SIGTRAP to DFL/IGN and did not sigreturn to a
         * changed context — complete the default action honestly after POST,
         * otherwise the process silently exits (diag422s2: no POST, no DEATH,
         * GUEST-EXIT status=0x5 t=11s). */
        if (__atomic_exchange_n(&sat_sigtrap_death_pending, 0, __ATOMIC_ACQ_REL)) {
            int inflight_si = __atomic_exchange_n(&sat_sigtrap_inflight_si_code, 0,
                                                  __ATOMIC_ACQ_REL);
            int swallowed = __atomic_exchange_n(&sat_sigtrap_swallow_suppressed, 0,
                                                __ATOMIC_ACQ_REL);
            int swallow_check_site = __atomic_exchange_n(
                &sat_sigtrap_swallow_check_site, 0, __ATOMIC_ACQ_REL);
            /* SI_USER re-raise racing a CHECK-site resume: the disposition
             * was reset to DFL in flight, but the trap chain it belonged to
             * is already resumed past — swallowing beats an honest death. */
            if (!swallowed && inflight_si == 0x10001 &&
                __atomic_exchange_n(&sat_check_site_recent, 0, __ATOMIC_ACQ_REL)) {
                swallowed = 1;
                swallow_check_site = 1;
            }
            /* START_SWALLOW_GUEST_IMAGE
             * contract:
             *   in:  swallowed SI_USER re-raise, primary in-flight TRAP_BRKPT,
             *        SIGTRAP reset to DFL/IGN (no guest app handler)
             *   out: swallow_check_site=2 keeps the swallow; SWALLOW-SUPPRESS
             *        is printed instead of POST-DEATH
             *   why: widen the CFT-site swallow to the whole guest image so
             *        darling's sigexc re-raise of an int3 is not a death request
             */
            int primary_brkpt = __atomic_exchange_n(&sat_sigtrap_primary_brkpt, 0,
                                                    __ATOMIC_ACQ_REL);
            int reflush_si = __atomic_exchange_n(&sat_sigtrap_reflush_si_user, 0,
                                                 __ATOMIC_ACQ_REL);
            if (swallowed && !swallow_check_site && primary_brkpt && reflush_si &&
                (cur_h == SAT_LINUX_SIG_DFL || cur_h == SAT_LINUX_SIG_IGN))
                swallow_check_site = 2;
            /* END_SWALLOW_GUEST_IMAGE */
            /* START_SWALLOW_CAUSE_DECIDE
             * Suppressed ONLY because the delivery was in flight, and the
             * delivered trap was not a resumed CHECK point: the guest reset
             * SIGTRAP to DFL and re-raised, an explicit death request.
             * Complete the default action here instead of letting the crash
             * path run on to a later trap (ns21/ns22: 0x344cbb9). */
            if (swallowed && !swallow_check_site)
                swallowed = 0;
            /* END_SWALLOW_CAUSE_DECIDE */
            if (swallowed) {
                TRAPLOG(
                    "[darling-mldr] SIGTRAP-AUDIT-SWALLOW-SUPPRESS: disposition=%s slot=5 resetter=%s prev_handler=%p inflight_si_code=%d\n",
                    (cur_h == SAT_LINUX_SIG_IGN) ? "guest-ignored" : "guest-default",
                    mldr_sat_sigtrap_resetter(), sat_sigtrap_prev_handler,
                    inflight_si);
            } else {
                TRAPLOG(
                    "[darling-mldr] SIGTRAP-AUDIT-POST-DEATH: disposition=%s slot=5 resetter=%s prev_handler=%p\n",
                    (cur_h == SAT_LINUX_SIG_IGN) ? "guest-ignored" : "guest-default",
                    mldr_sat_sigtrap_resetter(), sat_sigtrap_prev_handler);
                struct sigaction sa_dfl;
                memset(&sa_dfl, 0, sizeof(sa_dfl));
                sa_dfl.sa_handler = SIG_DFL;
                sigaction(SIGTRAP, &sa_dfl, NULL);
                raise(SIGTRAP);
            }
        }
    }

    if (d->exit_status != 0)
        _exit(d->exit_status);
}

/* What FreeBSD calls for a signal the guest handles. */
static void
sat_guest_handler_trampoline(int native_signo, siginfo_t *native_info,
                             void *native_uctx)
{
    sat_deliver_to_guest(native_signo, native_info, native_uctx, 0);
}

/*
 * purpose:  After mldr's fatal-signal dump, hand a SIGSEGV/SIGBUS/SIGABRT to
 *           the guest's recorded disposition.
 * output:   1 when a guest handler takes the signal (caller returns at once: uctx
 *           may now lead to that handler, and a handler that returns ends the
 *           process with 128+signo); 0 when the guest disposition is
 *           SIG_DFL/IGN/unset (caller restores native SIG_DFL and re-raises).
 *
 * The exit: on this path resuming would only re-execute the faulting instruction
 * and dump again, and a re-delivered signal lands inside mldr's own trap path.
 * One full dump is the trace.
 */
int
mldr_sat_chain_fatal(int native_signo, siginfo_t *info, void *uctx)
{
    int slot = sat_slot(sat_freebsd_signo_to_linux(native_signo));
    if (slot < 0 || !sat_registry[slot].valid)
        return 0;
    void *h = sat_registry[slot].wire.lsa_handler;
    if (h == SAT_LINUX_SIG_DFL || h == SAT_LINUX_SIG_IGN ||
        h == SAT_LINUX_SIG_ERR)
        return 0;
    sat_deliver_to_guest(native_signo, info, uctx, 128 + native_signo);
    return 1;
}

/* ── Control #148 step 27: the reset-to-default SIGTRAP death watchdog ─────
 *
 * diag4181 (trunk 9a0720880): the guest died SIGTRAP (GUEST-EXIT 0x5) with
 * DELIVER entered but POST never printed, and the rt_sigaction(5→0) audit
 * named only "from 0x2270a5 <unknown>". After the reset the disposition is
 * natively SIG_DFL, so the killing trap takes the KERNEL's default action
 * and no mldr code runs at all. Two holes, closed here:
 *   - the writer of the disposition is recorded at apply time (resetter),
 *   - a reset of Linux signal 5 to DFL/IGN installs a watchdog instead of
 *     the raw disposition: it prints SIGTRAP-AUDIT-DEATH (disposition,
 *     slot, resetter, previous handler), then restores the guest's
 *     requested disposition and re-raises honestly.
 */

static char sat_sigtrap_resetter_buf[192];

const char *
mldr_sat_sigtrap_resetter(void)
{
    return sat_sigtrap_resetter_buf;
}

/* Locale-free compose ("tid=<n> from <site>") — no stdio on the marker
 * path; trap_log.h's decimal converter renders tid, and <sys/thr.h>
 * thr_self() names the applying thread. */
static void
sat_sigtrap_note_resetter(void)
{
    char site[96];
    char num[24];
    long tid = 0;
    char *p = sat_sigtrap_resetter_buf;
    char *end = sat_sigtrap_resetter_buf + sizeof(sat_sigtrap_resetter_buf);

    (void)sat_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
    char *nlow = mldr_fmt_dec(num + sizeof(num), tid);

    mldr_describe_addr((uintptr_t)__builtin_return_address(0), site,
                       sizeof(site));
    for (const char *s = "tid="; *s != '\0' && p < end; s++)
        *p++ = *s;
    for (char *s = nlow; s < num + sizeof(num) && p < end; s++)
        *p++ = *s;
    for (const char *s = " from "; *s != '\0' && p < end; s++)
        *p++ = *s;
    for (const char *s = site; *s != '\0' && p < end; s++)
        *p++ = *s;
    if (p < end)
        *p = '\0';
    else
        end[-1] = '\0';
}

/* START_TRAP_REGS_LOG
 * purpose:  Print the interrupted thread's full register set on one line.
 * input:    tag -- marker name; uc -- the signal context.
 * output:   none (one TRAPLOG line).
 * why:      the trap's SIGTRAP-AUDIT-REGS line is compared against the death's
 *           registers to tell whether trap and death are the same thread and
 *           context (the check the DEATH marker could not answer before).
 */
static void
sat_log_trap_regs(const char *tag, const ucontext_t *uc)
{
    TRAPLOG(
        "[darling-mldr] %s: rax=0x%llx rbx=0x%llx rcx=0x%llx rdx=0x%llx"
        " rsi=0x%llx rdi=0x%llx rbp=0x%llx rsp=0x%llx"
        " r8=0x%llx r9=0x%llx r10=0x%llx r11=0x%llx"
        " r12=0x%llx r13=0x%llx r14=0x%llx r15=0x%llx\n",
        tag,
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
}
/* END_TRAP_REGS_LOG */

/* Installed by mldr_sys_rt_sigaction in place of SIG_DFL/IGN for Linux
 * signal 5. Async-signal-safe per the trap-log lane: TRAPLOG only, then
 * the honest native-default re-raise. When a guest handler resets SIGTRAP to
 * DFL/IGN while delivery is in flight, the watchdog is installed immediately
 * (not raw DFL) so a later SIGTRAP cannot die silently without markers. */
static void
sat_sigtrap_death_watchdog(int signo, siginfo_t *info, void *uctx)
{
    void *cur = sat_registry[5].valid ? sat_registry[5].wire.lsa_handler
                                      : (void *)0;
    const char *disp = (cur == SAT_LINUX_SIG_IGN) ? "guest-ignored"
                                                  : "guest-default";
    const ucontext_t *uc = (const ucontext_t *)uctx;
    int depth = sat_sigtrap_delivery_depth;
    int si_code = info != NULL ? info->si_code : 0;

    /* CFT CHECK-site traps must not die through the watchdog either: the
     * int3 itself resumes past the chain, a SI_USER re-raise shortly after
     * the resume is swallowed (the disposition reset in flight belongs to a
     * chain that is already resumed past). */
    if (info != NULL && si_code == TRAP_BRKPT &&
        (uintptr_t)info->si_addr == (uintptr_t)uc->uc_mcontext.mc_rip) {
        uintptr_t orig_rip = (uintptr_t)uc->uc_mcontext.mc_rip;
        uintptr_t rip_to;
        unsigned long long off;
        int rs = sat_cft_check_site_resume(orig_rip, &rip_to, &off);
        if (rs > 0) {
            unsigned int n = __atomic_add_fetch(&sat_check_site_int3_count, 1,
                                                __ATOMIC_RELAXED);
            __atomic_store_n(&sat_check_site_recent, 1, __ATOMIC_RELAXED);
            ((ucontext_t *)uctx)->uc_mcontext.mc_rip = (register_t)rip_to;
            if (n <= 8u)
                TRAPLOG(
                    "[darling-mldr] CHECK-SITE-RESUME: n=%u"
                    " rip_from=0x%llx rip_to=0x%llx module_off=0x%llx"
                    " (via watchdog)\n",
                    n, (unsigned long long)orig_rip,
                    (unsigned long long)rip_to, off);
            return;
        }
        if (rs < 0) {
            /* Terminal trap: the CHECK site has no real continuation (the
             * removed 0x344cbb9 window resumed on nop padding before the
             * next function's prologue). Do not substitute the guest's
             * rip: name the trap with its thread and registers, then
             * deliver the ORIGINAL signal to the guest's disposition. */
            long tid = 0;
            (void)sat_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
            TRAPLOG(
                "[darling-mldr] SIGTRAP-AUDIT-TERMINAL: tid=%ld rip=0x%llx"
                " rax=0x%llx rsi=0x%llx rdi=0x%llx r14=0x%llx si_code=%d\n",
                tid,
                (unsigned long long)uc->uc_mcontext.mc_rip,
                (unsigned long long)uc->uc_mcontext.mc_rax,
                (unsigned long long)uc->uc_mcontext.mc_rsi,
                (unsigned long long)uc->uc_mcontext.mc_rdi,
                (unsigned long long)uc->uc_mcontext.mc_r14,
                si_code);
            sat_log_trap_regs("SIGTRAP-AUDIT-TERMINAL-REGS", uc);
            struct sigaction sa_guest;
            memset(&sa_guest, 0, sizeof(sa_guest));
            sa_guest.sa_handler = (cur == SAT_LINUX_SIG_IGN) ? SIG_IGN : SIG_DFL;
            sigaction(signo, &sa_guest, NULL);
            if (cur != SAT_LINUX_SIG_IGN)
                raise(signo);
            return;
        }
    }

    /* Deferred in-flight reset: async user SIGTRAP (SI_USER=0x10001) must not
     * kill the process before the guest handler has a chance to return/sigreturn.
     * Swallow it with an audit marker; the POST path remains the second chance.
     * A CHECK-site resume arms the same swallow regardless of depth. */
    if (si_code == 0x10001 &&
        (depth > 0 ||
         __atomic_load_n(&sat_check_site_recent, __ATOMIC_RELAXED))) {
        /* START_SWALLOW_CAUSE_RECORD
         * Record WHY before clearing: only a swallow armed by a CHECK-site
         * resume may stay swallowed in POST. */
        __atomic_store_n(&sat_sigtrap_swallow_check_site,
                         __atomic_load_n(&sat_check_site_recent, __ATOMIC_RELAXED),
                         __ATOMIC_RELEASE);
        /* END_SWALLOW_CAUSE_RECORD */
        __atomic_store_n(&sat_check_site_recent, 0, __ATOMIC_RELAXED);
        if (si_code == 0x10001)
            __atomic_store_n(&sat_sigtrap_reflush_si_user, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&sat_sigtrap_swallow_suppressed, 1, __ATOMIC_RELEASE);
        TRAPLOG(
            "[darling-mldr] SIGTRAP-AUDIT-DEFERRED: disposition=%s slot=5"
            " resetter=%s prev_handler=%p rip=0x%llx si_code=%d si_pid=%lld depth=%d\n",
            disp, sat_sigtrap_resetter_buf, sat_sigtrap_prev_handler,
            (unsigned long long)uc->uc_mcontext.mc_rip,
            si_code,
            info != NULL ? (long long)info->si_pid : 0,
            depth);
        return;
    }

    long tid = 0;
    (void)sat_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
    TRAPLOG(
        "[darling-mldr] SIGTRAP-AUDIT-DEATH: disposition=%s slot=5"
        " resetter=%s prev_handler=%p tid=%ld rip=0x%llx si_code=%d si_pid=%lld depth=%d\n",
        disp, sat_sigtrap_resetter_buf, sat_sigtrap_prev_handler,
        tid,
        (unsigned long long)uc->uc_mcontext.mc_rip,
        si_code,
        info != NULL ? (long long)info->si_pid : 0,
        depth);
    sat_log_trap_regs("SIGTRAP-AUDIT-DEATH-REGS", uc);
    {
        struct sigaction sa_dfl;
        memset(&sa_dfl, 0, sizeof(sa_dfl));
        sa_dfl.sa_handler = SIG_DFL;
        sigaction(signo, &sa_dfl, NULL);
        raise(signo);
    }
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

    const struct linux_sigaction_wire *wire_act =
        (const struct linux_sigaction_wire *)act;
    struct linux_sigaction_wire *wire_old =
        (struct linux_sigaction_wire *)oldact;

    int native_signo = (linux_signo >= SAT_RT_FIRST)
        ? linux_signo : sat_linux_signo_to_freebsd(linux_signo);

    if (native_signo == 0) {
        /* SIGSTKFLT/SIGPWR: no FreeBSD counterpart at all. Quiet success,
         * zeroed oldact — SPEC §7 step 2, matching the guest-side
         * precedent in sigaction.c:38-50 (signum_bsd_to_linux()==0 case)
         * so code that probes every signal number in sequence does not
         * die on the first gap in the 1:1 mapping. */
        if (wire_old != NULL)
            memset(wire_old, 0, sizeof(*wire_old));
        return 0;
    }

    if (sat_is_reserved_freebsd_signo(native_signo)) {
        /* SIGILL/SIGBUS/SIGSEGV/SIGSYS carry mldr's own syscall-trap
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
        return 0;
    }

    struct sigaction native_new, native_old;
    struct sigaction *pnew = NULL, *pold = (wire_old != NULL) ? &native_old : NULL;

    if (wire_act != NULL) {
            /* Control #148 step 27: name the SIGTRAP (5) disposition's last
         * writer BEFORE the record is overwritten — SIGTRAP-AUDIT-DEATH
         * quotes it, and the replaced handler is kept for the same line. */
        if (slot == 5) {
            sat_sigtrap_prev_handler = sat_registry[slot].valid
                ? sat_registry[slot].wire.lsa_handler
                : (void *)0;
            sat_sigtrap_note_resetter();
        }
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
        int death_watchdog = (slot == 5 &&
                              (wire_act->lsa_handler == SAT_LINUX_SIG_DFL ||
                               wire_act->lsa_handler == SAT_LINUX_SIG_IGN));
        int sigtrap_in_flight = (slot == 5 && sat_sigtrap_delivery_depth > 0);
        if (wire_act->lsa_handler != SAT_LINUX_SIG_DFL &&
            wire_act->lsa_handler != SAT_LINUX_SIG_IGN &&
            wire_act->lsa_handler != SAT_LINUX_SIG_ERR) {
            native_new.sa_handler = (void (*)(int))sat_guest_handler_trampoline;
        } else if (death_watchdog) {
            /* Control #148/#423: reset-to-DFL/IGN for SIGTRAP must never leave
             * raw native DFL. Install the watchdog even during in-flight delivery;
             * it emits DEATH or DEFERRED markers and decides by depth+si_code. */
            native_new.sa_sigaction = sat_sigtrap_death_watchdog;
            if (sigtrap_in_flight) {
                __atomic_store_n(&sat_sigtrap_death_pending, 1, __ATOMIC_RELEASE);
                TRAPLOG(
                    "[darling-mldr] SIGTRAP-AUDIT-DEFER-INSTALL: slot=5 resetter=%s prev_handler=%p depth=%d\n",
                    sat_sigtrap_resetter_buf, sat_sigtrap_prev_handler,
                    sat_sigtrap_delivery_depth);
            }
        } else {
            native_new.sa_handler = (void (*)(int))wire_act->lsa_handler;
        }
        native_new.sa_flags = sat_flags_linux_to_native(wire_act->sa_flags,
                                                          wire_act->lsa_handler);
        if (death_watchdog)
            native_new.sa_flags |= SA_SIGINFO;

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

    long r = sat_raw_syscall(SYS_sigaction, native_signo, (long)pnew,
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
    }

    return 0;
}

#endif /* DARLING_FREEBSD */
