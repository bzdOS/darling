/*
 * freebsd_syscall_trap.c — macOS BSD syscall interception on FreeBSD via SIGSYS.
 *
 * purpose:    Intercept macOS-ABI `syscall` instructions (eax = 0x2000000 | nr)
 *             that the Mach-O binary emits and translate them to FreeBSD native
 *             syscalls, executed in-handler.
 *
 * input:      (none — called once from mldr before start_thread())
 * output:     (none)
 * sideEffects:
 *   - Installs a SIGSYS sigaction(SA_SIGINFO | SA_ONSTACK).
 *   - Allocates and activates an alternate signal stack (64 KiB).
 *   - All macOS BSD syscalls not in the dispatch table return ENOSYS in rax/x0.
 *
 * Architecture: x86_64 + aarch64 supported.
 *
 *   aarch64 macOS syscall ABI (XNU/iOS/macOS):
 *     x16 = 0x2000000 | syscall_number  (BSD class)
 *         = negative 32-bit value         (Mach trap — stored in low 32 bits of x16)
 *     x0..x5 = args 1-6
 *     svc #0x80  — the trap instruction (NOT svc #0 which is Linux)
 *
 *   FreeBSD aarch64 SIGSYS delivery:
 *     mc_gpregs.gp_elr points PAST the svc instruction (already advanced).
 *     mc_gpregs.gp_x[16] holds the original x16 — the macOS syscall class+number.
 *       (FreeBSD does NOT overwrite x16 with ENOSYS before signal delivery,
 *        unlike x86-64 where rax is clobbered.  x16 is intact.)
 *     mc_gpregs.gp_x[0..5] = args 1-6 (intact).
 *     Stack arg7: [sp+0] — no return-address slot on aarch64 (LR in register).
 *
 *   macOS error return (aarch64):
 *     CPSR carry flag (bit 29) set → x0 = positive errno.
 *     CPSR carry flag clear      → x0 = return value.
 *
 * Background:
 *   macOS BSD syscall ABI (x86-64):
 *     eax = 0x2000000 | syscall_number
 *     rdi = arg1, rsi = arg2, rdx = arg3, r10 = arg4, r8 = arg5, r9 = arg6
 *
 *   FreeBSD SIGSYS semantics differ from Linux seccomp SIGSYS:
 *     - On Linux (seccomp): mc_rip points AT the syscall instruction.
 *     - On FreeBSD:         mc_rip points PAST the syscall (already advanced).
 *     - On FreeBSD:         mc_rax is overwritten with ENOSYS before signal
 *                           delivery — the original syscall number is lost.
 *
 *   Recovery strategy (x86-64):
 *     The instruction sequence is always:
 *       b8 xx xx xx xx   (mov eax, imm32)   — 5 bytes
 *       0f 05            (syscall)           — 2 bytes
 *     mc_rip points past the syscall, so:
 *       rip[-2..rip-1] = 0f 05  (confirm it was a syscall)
 *       rip[-7]        = 0xb8   (mov eax, imm32 opcode)
 *       rip[-6..-3]    = imm32  (the original eax value)
 *
 *   Argument registers (rdi, rsi, rdx, r10, r8, r9) are preserved intact.
 *
 * Limitations (MVP):
 *   - Only ~25 common BSD syscalls are translated.
 *   - Mach traps (raw_eax = 0xFFFFFFxx, i.e. int32_t < 0, upper byte = 0xFF)
 *     are now dispatched to darlingserver via dserver_rpc_*() for the five
 *     bootstrap traps (mach_reply_port, thread/task/host_self, mach_msg).
 *   - No errno translation needed: FreeBSD and macOS share POSIX errno values
 *     for the syscalls handled here.
 *   - The instruction-byte scan assumes MOV EAX,imm32 immediately precedes
 *     the SYSCALL instruction.  This holds for all known static Mach-O
 *     binaries compiled with clang/LLVM; hand-crafted asm may differ.
 *   - mach_msg_trap (-31): the 7th argument (rcv_msg) is now read from the
 *     Mach-O caller's stack at mc_rsp+8 and passed correctly to the RPC.
 *   - mach_msg_overwrite (-32): the 7th argument (priority) is read from
 *     mc_rsp+8; the 8th argument (rcv_msg at mc_rsp+16) still defaults to
 *     msg (in-place receive).  Full 9-arg support is a future TODO.
 *
 * Third class (x86-64 only, #198): raw Linux-ABI syscalls from the upstream
 * dyld/libdyld.dylib overlay binary.
 *   The overlay binaries under artefacts/darling-overlay/ (confirmed via
 *   `strings` — paths under /home/runner/work/darling/darling/, symbols like
 *   _oflags_bsd_to_linux) are genuine upstream Darling CI builds compiled to
 *   run ON LINUX.  dyld itself makes raw `syscall` instructions using LINUX
 *   syscall numbers baked into its machine code before any dylib (including
 *   our libsystem_kernel shim) is loaded — this can't be fixed by porting
 *   source, since this specific already-compiled binary isn't rebuilt from
 *   this tree.  x86-64 argument registers (rdi,rsi,rdx,r10,r8,r9) are
 *   byte-identical between Linux and FreeBSD raw syscall ABI, so only the
 *   syscall *number* needs translating.  Detected as a third class: neither
 *   MACOS_BSD_CLASS (0x02xxxxxx) nor a Mach trap (0xFFxxxxxx), but a small
 *   plain integer (<1024) recovered by the same MOV EAX,imm32 byte-scan.
 *   MVP: only the syscalls dyld's early bootstrap plausibly needs are
 *   translated (see dispatch_linux_syscall); arch_prctl(ARCH_SET_FS) is
 *   bridged to FreeBSD's sysarch(AMD64_SET_FSBASE) since dyld needs a working
 *   %fs-relative TLS base before it can do much else.  clone/futex/brk are
 *   deliberately left ENOSYS — they need real semantic redesign (rfork/
 *   pthread, _umtx_op, no direct brk equivalent), not a number swap.
 *   NOT YET DYNAMICALLY VERIFIED: written from Linux x86-64 syscall ABI
 *   reference numbers + FreeBSD <sys/syscall.h>/<machine/sysarch.h>, without
 *   a live build+truss pass on 185 in this session (see hub #198 note).
 */

#ifdef DARLING_FREEBSD

#include "freebsd_syscall_trap.h"
#include "freebsd_raw_syscall.h"
#include "mldr-const-lookup.h"

#include <sys/extattr.h>
#include <sys/types.h>
#include <stdbool.h>
#include <signal.h>
#include <ucontext.h>
#if defined(__x86_64__)
#include <machine/psl.h>      /* PSL_D, PSL_T, see mldr_deliver_guest_signal */
#include <machine/sigframe.h> /* struct sigframe, see mldr_guest_ucontext */
#include <machine/sysarch.h>  /* AMD64_GET_FSBASE, see mldr_deliver_guest_signal */
#endif
#include <errno.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h> /* IPPROTO_*, IP_* and IPV6_* option numbers, see mldr_sockopt_to_host */
#include <netinet/tcp.h> /* TCP_* option numbers */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h> /* getenv — MLDR_LOG_MAPPINGS, see mldr_log_exec_mapping */
#include <sys/user.h> /* struct kinfo_file — F_KINFO in mldr_log_exec_mapping */
#include <libutil.h> /* kinfo_getvmmap — SIGTRAP map dump */
#include <string.h>
#include <fcntl.h> /* AT_FDCWD / AT_SYMLINK_NOFOLLOW — #198 stat/lstat via fstatat */
#include <sys/stat.h> /* native struct stat — #198 stat/fstat/lstat translation */
#include <time.h> /* CLOCK_MONOTONIC — #198 clock_gettime translation */
#include <sys/time.h> /* struct timeval — the published boot time, gettimeofday */
#include <sys/mman.h> /* mprotect — #198 raw-syscall trampoline patching */
#include <dirent.h> /* native struct dirent — #198 getdents64 translation */
#include <sys/resource.h> /* struct rlimit, getrlimit/setrlimit — #198 prlimit64 translation */
#include <sys/wait.h> /* WNOHANG/WUNTRACED/WCONTINUED, WCOREFLAG — wait4 translation */
#include <sys/event.h> /* kqueue — epoll_create1 stand-in, see LINUX_SYS_epoll_create1 */
#include <sys/ioctl.h> /* FIONREAD, TIOCOUTQ and friends, see linux_fd_ioctl */
#include <sys/umtx.h> /* _umtx_op — futex translation, see LINUX_SYS_futex */
#include <sys/mount.h> /* native struct statfs — statfs/fstatfs translation */
#include <sys/sysctl.h> /* CTL_HW/CTL_VM mibs, struct loadavg — sysinfo(2) */
#include <bsdos_linux_xlate.h> /* the one host<->guest constant table: errno, signals, mmap/msync flags */
#include "sigaction_translate.h" /* mldr_sys_rt_sigaction — see LINUX_SYS_rt_sigaction */
#include "linux_ucontext.h"      /* struct linux_stack_compat, see mldr_deliver_guest_signal */
#include "trap_log.h"            /* exit-caller logging slice — write(2) markers */
#include "../../include/darling/env_switch.h"
#include "elfcalls/dthreads.h"    /* dthread stack list for the FATAL anon-owner line */
#include "crash_dump.h"           /* guarded reads for the diagnostics of the trap and of the crash handler */
#include "guest_copy.h"           /* copyin/copyout with fault recovery for guest pointers */
#include "elfcalls/elfcalls.h"    /* elfcalls_cut_short_by_server */
#include <poll.h>                 /* mldr_finish_connect */
#include <darlingserver/rpc.h>

/* exit-caller logging slice: gate captured ONCE at trap setup (single
 * threaded, getenv is safe there) so the handlers can read it without
 * touching environ. DARLING_TRAP_LOG=1 enables; default off. */
int mldr_trap_log_enabled = 0;

/* survive-window slice: handler-side sub-gate (see trap_log.h). */
int mldr_trap_log_handlers = 1;

/* ── macOS syscall class constants ─────────────────────────────────────────── */

/* macOS syscall number encoding: class in upper byte, number in low 24 bits.
 * Class 2 = BSD (UNIX) syscalls: eax = 0x02000000 | nr
 * Class 0 = Mach traps: eax = negative 32-bit value (sign-extended from int32_t)
 *   Actual trap numbers: -26 (mach_reply_port) through -31 (mach_msg_trap) etc.
 *   When read from MOV EAX,imm32, these appear as large unsigned 32-bit values
 *   e.g. mach_reply_port = -26 = 0xFFFFFFE6u. */
#define MACOS_BSD_CLASS      0x02000000u
#define MACOS_BSD_CLASS_MASK 0xFF000000u

/* Extract the per-class syscall number */
#define MACOS_BSD_NR(eax)  ((unsigned int)((eax) & 0x00FFFFFFu))

/* ── macOS Mach trap numbers (from osfmk/mach/syscall_sw.h) ──────────────── */
/* These are the raw int32_t values; when stored in uint32_t from MOV EAX,imm32
 * they appear as 0xFFFFFFxx.  We cast raw_eax to int32_t to detect negative. */
#define MACH_TRAP_mach_reply_port      (-26)
#define MACH_TRAP_thread_self_trap     (-27)
#define MACH_TRAP_task_self_trap       (-28)
#define MACH_TRAP_host_self_trap       (-29)
#define MACH_TRAP_mach_msg_trap        (-31)
#define MACH_TRAP_mach_msg_overwrite   (-32)

/* ── macOS BSD syscall numbers (from macOS 13 <sys/syscall.h>) ────────────── */
#define MACOS_SYS_exit           1
#define MACOS_SYS_fork           2
#define MACOS_SYS_read           3
#define MACOS_SYS_write          4
#define MACOS_SYS_open           5
#define MACOS_SYS_close          6
#define MACOS_SYS_getpid        20
#define MACOS_SYS_getuid        24
#define MACOS_SYS_getgid        47
#define MACOS_SYS_access        33
#define MACOS_SYS_ioctl         54
#define MACOS_SYS_readv        120
#define MACOS_SYS_writev       121
#define MACOS_SYS_munmap        73
#define MACOS_SYS_mprotect      74
#define MACOS_SYS_fcntl         92
#define MACOS_SYS_dup           41
#define MACOS_SYS_dup2          90
#define MACOS_SYS_pipe          42
#define MACOS_SYS_lseek        199
#define MACOS_SYS_fstat        339
#define MACOS_SYS_mmap         197
#define MACOS_SYS_getpgrp       81
#define MACOS_SYS_setpgid       82
#define MACOS_SYS_wait4          7
#define MACOS_SYS_getppid       39
#define MACOS_SYS_sigprocmask   48
#define MACOS_SYS_sysctl       202
#define MACOS_SYS_gettimeofday 116
#define MACOS_SYS_select        93
#define MACOS_SYS_socket        97
#define MACOS_SYS_connect       98
#define MACOS_SYS_send         101
#define MACOS_SYS_recv         102
#define MACOS_SYS_sendto       133
#define MACOS_SYS_bind         104
#define MACOS_SYS_listen       106
#define MACOS_SYS_accept        30

/* ── Linux x86-64 syscall numbers (from Linux's stable syscall ABI table,
 * arch/x86/entry/syscalls/syscall_64.tbl) — used only for #198's third
 * dispatch class (raw Linux-ABI syscalls from the upstream dyld overlay).
 * Kept to the syscalls dyld's early bootstrap plausibly needs; see the file
 * header comment for what's deliberately left untranslated and why. ────── */
#define LINUX_SYS_read           0
#define LINUX_SYS_write          1
#define LINUX_SYS_open           2
#define LINUX_SYS_close          3
#define LINUX_SYS_stat           4
#define LINUX_SYS_fstat          5
#define LINUX_SYS_lstat          6
#define LINUX_SYS_newfstatat   262
#define LINUX_SYS_lseek          8
#define LINUX_SYS_pread64       17
#define LINUX_SYS_pwrite64      18
#define LINUX_SYS_readlink      89
#define LINUX_SYS_clock_gettime 228
#define LINUX_SYS_openat       257
#define LINUX_SYS_mmap           9
#define LINUX_SYS_mprotect      10
#define LINUX_SYS_munmap        11
#define LINUX_SYS_rt_sigaction  13
#define LINUX_SYS_rt_sigprocmask 14
#define LINUX_SYS_ioctl         16
#define LINUX_SYS_access        21
#define LINUX_SYS_dup           32
#define LINUX_SYS_dup2          33
#define LINUX_SYS_getpid        39
#define LINUX_SYS_getppid      110
/* 7 = poll on x86-64. The guest's poll(395) reaches the overlay's
 * sys_pselect_nocancel, which forwards here; a run showed exactly two
 * "unhandled Linux syscall 7" lines — the probe's main and spawned poll
 * legs. FreeBSD poll(2) has the same argument shape, so this is a plain
 * passthrough and the readiness half of the event path becomes measurable. */
#define LINUX_SYS_poll           7
#define LINUX_SYS_socket        41
#define LINUX_SYS_connect       42
#define LINUX_SYS_accept        43
#define LINUX_SYS_bind          49
#define LINUX_SYS_listen        50
/* 53, NOT 134: the overlay's own linux-x86_64.h says __NR_socketpair 53, and
 * a run proved it — the guest's socketpair drew "unhandled Linux syscall 53"
 * here while 134 never arrived. Mainline x86-64 numbering; the first patch of
 * this case used 134 from a table read and a measurement corrected it. */
#define LINUX_SYS_socketpair    53
#define LINUX_SYS_sendto        44
#define LINUX_SYS_shutdown      48
#define LINUX_SYS_recvfrom      45
#define LINUX_SYS_sendmsg       46
#define LINUX_SYS_recvmsg       47
#define LINUX_SYS_setsockopt    54
#define LINUX_SYS_getsockopt    55
#define LINUX_SYS_fcntl         72
#define LINUX_SYS_eventfd      284
/* 213 is epoll_create (the one taking a size hint), NOT epoll_create1 — that
 * is 291. Both are handled: the hint is meaningless to kqueue either way. */
#define LINUX_SYS_epoll_create  213
#define LINUX_SYS_epoll_create1 291
#define LINUX_SYS_epoll_wait    232
#define LINUX_SYS_epoll_ctl     233
#define LINUX_SYS_fsync          74
#define LINUX_SYS_fdatasync      75
#define LINUX_SYS_ftruncate      77
#define LINUX_SYS_mkdirat       258
#define LINUX_SYS_flock         73
#define LINUX_SYS_pipe          22
#define LINUX_SYS_pipe2         293
#define LINUX_SYS_unlinkat      263
#define LINUX_SYS_renameat      264
#define LINUX_SYS_symlinkat     266
#define LINUX_SYS_readlinkat    267
#define LINUX_SYS_fchmodat      268
#define LINUX_SYS_fchownat      260
#define LINUX_SYS_lchown        94
#define LINUX_SYS_statfs        137
#define LINUX_SYS_fstatfs       138
#define LINUX_SYS_timerfd_create 283
#define LINUX_SYS_timerfd_settime 286
#define LINUX_SYS_timerfd_gettime 287
#define LINUX_SYS_futex        202
#define LINUX_SYS_exit          60
#define LINUX_SYS_wait4         61
#define LINUX_SYS_kill          62
#define LINUX_SYS_tgkill       234
/* process creation: only the plain-fork forms are translated (see mldr_host_fork) */
#define LINUX_SYS_clone         56
#define LINUX_SYS_fork          57
#define LINUX_SYS_vfork         58
#define LINUX_SYS_setsid       112
#define LINUX_SYS_execve        59
#define LINUX_SYS_setxattr      188
#define LINUX_SYS_getxattr      191
#define LINUX_SIGCHLD_NR        17
#define LINUX_SYS_msync         26
#define LINUX_SYS_sigaltstack  131
#define LINUX_SYS_arch_prctl   158
#define LINUX_SYS_gettid       186
#define LINUX_SYS_exit_group   231
#define LINUX_SYS_getdents64   217
#define LINUX_SYS_gettimeofday 96
#define LINUX_SYS_prlimit64    302
#define LINUX_SYS_faccessat    269
#define LINUX_SYS_getcpu       309
#define LINUX_SYS_sched_yield   24
#define LINUX_SYS_uname         63
#define LINUX_SYS_sysinfo       99
#define LINUX_SYS_prctl        157
#define LINUX_SYS_getrandom    318
#define LINUX_SYS_close_range  436
#define LINUX_CLOSE_RANGE_CLOEXEC 4

/* Linux sigaltstack(2) ss_flags bit values (asm-generic/signal.h) — differ
 * from FreeBSD's SS_ONSTACK=0x1/SS_DISABLE=0x4, and Linux's struct
 * sigaltstack field ORDER (ss_sp, ss_flags, ss_size) also differs from
 * FreeBSD's stack_t (ss_sp, ss_size, ss_flags) — see LINUX_SYS_sigaltstack. */
#define LINUX_SS_ONSTACK 1
#define LINUX_SS_DISABLE 2

/* Linux open(2)/openat(2) flag bits that differ in VALUE from FreeBSD's
 * (uapi/asm-generic/fcntl.h) — access-mode bits (O_RDONLY/WRONLY/RDWR = 0/1/2)
 * are identical on both OSes and need no translation. */
#define LINUX_O_CREAT      0x040
#define LINUX_O_EXCL       0x080
#define LINUX_O_TRUNC      0x200
#define LINUX_O_APPEND     0x400
#define LINUX_O_NONBLOCK   0x800
#define LINUX_O_DIRECTORY 0x10000
#define LINUX_O_CLOEXEC   0x80000

/* Linux clockid_t values (uapi/linux/time.h) — CLOCK_REALTIME=0 coincides
 * on both OSes; the rest differ from FreeBSD's (sys/_clock_id.h). */
#define LINUX_CLOCK_REALTIME 0
#define LINUX_CLOCK_MONOTONIC 1
#define LINUX_CLOCK_PROCESS_CPUTIME_ID 2
#define LINUX_CLOCK_THREAD_CPUTIME_ID 3
#define LINUX_CLOCK_MONOTONIC_RAW 4
#define LINUX_CLOCK_REALTIME_COARSE 5
#define LINUX_CLOCK_MONOTONIC_COARSE 6
#define LINUX_CLOCK_BOOTTIME 7

/* Linux arch_prctl(2) op codes (uapi/asm/prctl.h) */
#define LINUX_ARCH_SET_GS 0x1001
#define LINUX_ARCH_SET_FS 0x1002
#define LINUX_ARCH_GET_FS 0x1003
#define LINUX_ARCH_GET_GS 0x1004

/* ── alternate signal stack ────────────────────────────────────────────────── */

/*
 * The alternate signal stack registered by setup_macos_syscall_trap() covers
 * the initial thread only: sigaltstack(2) is per-thread state, and this single
 * static buffer could not be shared even if it were registered everywhere —
 * two threads taking a trap at once would run their handlers on the same
 * memory.
 *
 * Every SIGSYS/SIGILL trap mldr relies on is raised by ordinary guest code
 * (macOS `syscall` instructions and the ud2-patched raw-syscall trampolines),
 * so it can be raised on any thread. Threads that libpthread/libdispatch
 * create inside the guest go through darling_thread_entry, which must register
 * a stack of its own — see mldr_setup_thread_signal_stack.
 */
#define SIGSYS_ALTSTACK_SIZE (128 * 1024)
#define MLDR_SIGSTK_PAGE     4096
#define MLDR_SIGSTK_MAGIC    0x6d6c64726b737431ULL

/*
 * Per-thread mldr-private signal stack. One mapping per native thread:
 *   [guard page, PROT_NONE][header page][SIGSYS_ALTSTACK_SIZE stack bytes][MLDR_SPILL_SIZE, see mldr_spill_take]
 * The native sigaltstack of a thread is ALWAYS this stack (guest sigaltstack
 * calls never reach the kernel, see mldr_linux_sigaltstack); the header, found
 * from the native altstack's ss_sp, carries the thread's guest-visible state:
 * the guest's own altstack and the guest rsp of the trap being serviced.
 */
struct mldr_sigstk_hdr {
    uint64_t  magic;
    uintptr_t base;            /* native altstack base (== this page + page size) */
    size_t    size;            /* native altstack full size */
    uintptr_t trap_guest_rsp;  /* guest rsp of the SIGSYS/SIGILL trap being serviced, 0 if none */
    uintptr_t trap_redirect;   /* rip for that trap to return to instead, 0 if none */
    uintptr_t g_sp;            /* guest altstack (Linux sigaltstack semantics) */
    size_t    g_size;
    int       g_flags;         /* Linux SS_* flags; LINUX_SS_DISABLE when unset */
    volatile uint32_t sig_guest;   /* signals of the guest delivered to this thread */
    volatile uint32_t sig_server;  /* the server's stop, call and cancel requests delivered to it */
    volatile uint32_t cancel_armed; /* a cancel reached a cancelation point, see mldr_wake_self */
    uint64_t  spill_pos;       /* where in the spill ring the next record goes, */
    uint64_t  spill_top;       /* the newest record not given back, or MLDR_SPILL_NONE, */
    uint64_t  spill_serial;    /* and how many have ever been taken */
};

#define MLDR_SPILL_NONE      UINT64_MAX
#define MLDR_SPILL_ALIGN     64
/* one record is at most what the signal stack holds, and its header */
#define MLDR_SPILL_SIZE      (SIGSYS_ALTSTACK_SIZE + MLDR_SIGSTK_PAGE)
#define MLDR_SIGSTK_TOTAL    (2 * MLDR_SIGSTK_PAGE + SIGSYS_ALTSTACK_SIZE + MLDR_SPILL_SIZE)

/* The header of the signal stack that `ss` names, or NULL if it is none of ours. */
static struct mldr_sigstk_hdr *
mldr_hdr_of(const stack_t *ss)
{
    /* after SS_DISABLE FreeBSD still reports the old ss_sp, and what was there is unmapped */
    if (ss->ss_sp == NULL || (ss->ss_flags & SS_DISABLE))
        return NULL;
    struct mldr_sigstk_hdr *h =
        (struct mldr_sigstk_hdr *)((char *)ss->ss_sp - MLDR_SIGSTK_PAGE);
    return h->magic == MLDR_SIGSTK_MAGIC ? h : NULL;
}

static struct mldr_sigstk_hdr *
mldr_cur_hdr(void)
{
    stack_t cur;
    return sigaltstack(NULL, &cur) < 0 ? NULL : mldr_hdr_of(&cur);
}

/* START_MLDR_SIGSTK_LIFETIME */
/* The signal stacks that are mapped, for a fork child: it gets a copy of every one and has a single thread.
 * A stack that finds no free entry, or that is mapped or released while another thread forks, stays in the
 * child; an entry never names memory that is not a signal stack. More entries than a process has threads. */
#define MLDR_SIGSTK_SLOTS 4096
static uintptr_t mldr_sigstk_regions[MLDR_SIGSTK_SLOTS];

static void
mldr_sigstk_note(uintptr_t was, uintptr_t now)
{
    for (size_t i = 0; i < MLDR_SIGSTK_SLOTS; i++) {
        uintptr_t expected = was;
        if (__atomic_compare_exchange_n(&mldr_sigstk_regions[i], &expected, now, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return;
    }
}

/* contract:
 *   in:  the calling thread is ending: it runs on another stack and has every signal blocked for good
 *   out: its signal stack is deregistered and unmapped
 *   why: a thread cannot unmap the stack it stands on, and no signal may arrive in between */
void
mldr_release_thread_signal_stack(void)
{
    struct mldr_sigstk_hdr *h = mldr_cur_hdr();
    if (h == NULL)
        return;

    stack_t off = { .ss_flags = SS_DISABLE };
    if (sigaltstack(&off, NULL) != 0)
        return;                 /* still on it: keep it */

    char *region = (char *)h - MLDR_SIGSTK_PAGE;
    mldr_sigstk_note((uintptr_t)region, 0);
    munmap(region, MLDR_SIGSTK_TOTAL);
}

/* In a fork child, on the thread that forked: unmaps the stacks of the threads that were not copied. */
static void
mldr_sigstk_fork_child(void)
{
    struct mldr_sigstk_hdr *h = mldr_cur_hdr();
    if (h == NULL)
        return;

    uintptr_t own = (uintptr_t)h - MLDR_SIGSTK_PAGE;
    for (size_t i = 0; i < MLDR_SIGSTK_SLOTS; i++) {
        uintptr_t region = mldr_sigstk_regions[i];
        if (region != 0 && region != own) {
            munmap((void *)region, MLDR_SIGSTK_TOTAL);
            mldr_sigstk_regions[i] = 0;
        }
    }
}
/* END_MLDR_SIGSTK_LIFETIME */

/* START_MLDR_SIGNAL_COUNTS */
void
mldr_count_signal(int from_server)
{
    struct mldr_sigstk_hdr *h = mldr_cur_hdr();

    if (h == NULL)
        return;
    if (from_server)
        h->sig_server++;
    else
        h->sig_guest++;
}

/* START_MLDR_CANCEL_WAKE */
/* The self-wake of pthread_cancel: thr_wake(2) on the calling thread ends its next interruptible sleep with EINTR,
 * a restarted one included. Whatever sleeps first takes it, so while the guest has it armed it is set again after
 * what may have slept: a signal handler, and a server call of the guest as it puts the signal mask back. */
static long
mldr_wake_self(void)
{
    long tid = 0;

    freebsd_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
    return freebsd_raw_syscall(SYS_thr_wake, tid, 0, 0, 0, 0, 0);
}

/* purpose:  the guest's private prctl: arm=1 leaves the self-wake armed, arm=0 takes it back.
 * output:   0, or -EINVAL for another value. */
static long
mldr_darling_cancel(long arm)
{
    struct mldr_sigstk_hdr *h = mldr_cur_hdr();
    struct timespec zero = { 0, 0 };

    if (arm != 0 && arm != 1)
        return -EINVAL;
    if (h != NULL)
        h->cancel_armed = (uint32_t)arm;
    if (arm)
        return mldr_wake_self();
    /* a thr_suspend which does not wait takes a pending wake; without one it times out, which is no failure */
    (void)freebsd_raw_syscall(SYS_thr_suspend, (long)&zero, 0, 0, 0, 0, 0);
    return 0;
}
/* END_MLDR_CANCEL_WAKE */

static uint64_t
mldr_counts_of(const struct mldr_sigstk_hdr *h)
{
    return ((uint64_t)h->sig_server << 32) | h->sig_guest;
}

MLDR_GUEST_ENTRY uint64_t
mldr_signal_counts(void)
{
    const struct mldr_sigstk_hdr *h = mldr_cur_hdr();

    return h == NULL ? 0 : mldr_counts_of(h);
}
/* END_MLDR_SIGNAL_COUNTS */

/* START_MLDR_SERVER_CALL_ENTRIES
 * why: the guest takes these for every server call. As system calls of its own each was a trap, a
 * signal frame and its return. Raw calls only: nothing to bind on a guest stack, no libc state. */
MLDR_GUEST_ENTRY int
mldr_host_getpid(void)
{
    return (int)freebsd_raw_syscall(SYS_getpid, 0, 0, 0, 0, 0, 0);
}

MLDR_GUEST_ENTRY int
mldr_host_gettid(void)
{
    long tid = 0;

    freebsd_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
    return (int)tid;
}

/* The standard signals but those mldr_guest_sigprocmask() never newly blocks for the guest. */
MLDR_GUEST_ENTRY uint32_t
mldr_host_hold_signals(void)
{
    static const int never[] = { SIGKILL, SIGSTOP, SIGILL, SIGSYS, SIGTRAP, SIGBUS, SIGSEGV };
    sigset_t set = {{ 0 }}, old = {{ 0 }};

    set.__bits[0] = 0x7fffffff;
    for (size_t i = 0; i < sizeof(never) / sizeof(never[0]); i++)
        set.__bits[0] &= ~(UINT32_C(1) << (never[i] - 1));
    if (freebsd_raw_syscall(SYS_sigprocmask, SIG_BLOCK, (long)&set, (long)&old, 0, 0, 0) < 0)
        return 0;
    return set.__bits[0] & ~old.__bits[0];
}

MLDR_GUEST_ENTRY void
mldr_host_release_signals(uint32_t held)
{
    sigset_t set = {{ 0 }};

    set.__bits[0] = held;
    freebsd_raw_syscall(SYS_sigprocmask, SIG_UNBLOCK, (long)&set, 0, 0, 0, 0);
    /* the call may have slept and taken the wake of a cancel, see mldr_wake_self */
    const struct mldr_sigstk_hdr *h = mldr_cur_hdr();
    if (h != NULL && h->cancel_armed)
        mldr_wake_self();
}
/* END_MLDR_SERVER_CALL_ENTRIES */

/* START_ALTSTACK_UCTX_CHAIN_FWD */
/* Contract: declared here because the SIGILL diagnostic below runs before the
 * definition next to crash_debug_handler; same contract as there. */
static void mldr_crash_altstack_uctx(const char *label, ucontext_t *uctx);
/* END_ALTSTACK_UCTX_CHAIN_FWD */

/* START_EPOLL_XLATE
 * contract: the epoll operation codes and event bits come from the
 * const-schema tables mldr_xlate_epoll_op / mldr_xlate_epoll_event (one
 * schema, const-schema.toml). An event record whose destination names a
 * kqueue filter is a filter bit, one with a numeric destination is a flag
 * bit; no epoll constant is restated here.
 */
static uint32_t
mldr_epoll_bits(void)
{
    const mldr_const_xlate_entry *e;
    uint32_t bits = 0;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_epoll_event) / sizeof(mldr_xlate_epoll_event[0]); i++) {
        e = &mldr_xlate_epoll_event[i];
        if (e->direction[0] != 'l')
            continue;
        bits |= (uint32_t)mldr_xlate_src_value(e);
    }
    return bits;
}

static uint32_t
mldr_epoll_bit(const char *src_const)
{
    const mldr_const_xlate_entry *e = mldr_xlate_entry_by_name(
        mldr_xlate_epoll_event,
        sizeof(mldr_xlate_epoll_event) / sizeof(mldr_xlate_epoll_event[0]), src_const);

    return e != NULL ? (uint32_t)mldr_xlate_src_value(e) : 0;
}

static uint32_t
mldr_epoll_dst(const char *src_const)
{
    const mldr_const_xlate_entry *e = mldr_xlate_entry_by_name(
        mldr_xlate_epoll_event,
        sizeof(mldr_xlate_epoll_event) / sizeof(mldr_xlate_epoll_event[0]), src_const);

    return e != NULL ? (uint32_t)mldr_xlate_dst_value(e) : 0;
}

static uint32_t
mldr_epoll_op_bit(const char *src_const)
{
    const mldr_const_xlate_entry *e = mldr_xlate_entry_by_name(
        mldr_xlate_epoll_op,
        sizeof(mldr_xlate_epoll_op) / sizeof(mldr_xlate_epoll_op[0]), src_const);

    return e != NULL ? (uint32_t)mldr_xlate_src_value(e) : 0;
}

static int
mldr_epoll_filter_set(uint32_t events, const char *filter)
{
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_epoll_event) / sizeof(mldr_xlate_epoll_event[0]); i++) {
        e = &mldr_xlate_epoll_event[i];
        if (e->direction[0] != 'l' || e->dst_const == NULL)
            continue;
        if (strcmp(e->dst_const, filter) == 0 &&
            (events & (uint32_t)mldr_xlate_src_value(e)) != 0)
            return 1;
    }
    return 0;
}

static uint32_t
mldr_epoll_extra(uint32_t want)
{
    const mldr_const_xlate_entry *e;
    uint32_t extra = 0;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_epoll_event) / sizeof(mldr_xlate_epoll_event[0]); i++) {
        e = &mldr_xlate_epoll_event[i];
        if (e->direction[0] != 'l')
            continue;
        if ((want & (uint32_t)mldr_xlate_src_value(e)) != 0)
            extra |= (uint32_t)mldr_xlate_dst_value(e);
    }
    return extra;
}
/* END_EPOLL_XLATE */

/* START_FUTEX_OP_XLATE
 * contract: the futex operation codes and flag bits come from the const-schema
 * table mldr_xlate_futex_op (one schema, const-schema.toml). The private and
 * clock-realtime bits stay masked from the op by hand (no-migrate,
 * masked_from_op); mldr_futex_host_op is the schema's host _umtx_op code.
 */
static long
mldr_futex_named(const char *src_const)
{
    const mldr_const_xlate_entry *e = mldr_xlate_entry_by_name(
        mldr_xlate_futex_op,
        sizeof(mldr_xlate_futex_op) / sizeof(mldr_xlate_futex_op[0]), src_const);

    return e != NULL ? mldr_xlate_src_value(e) : -1;
}

static long
mldr_futex_host_op(long futex_op)
{
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_futex_op) / sizeof(mldr_xlate_futex_op[0]); i++) {
        e = &mldr_xlate_futex_op[i];
        if (e->direction[0] == 'l' && mldr_xlate_src_value(e) == futex_op)
            return mldr_xlate_dst_value(e);
    }
    return -1;
}
/* END_FUTEX_OP_XLATE */

/* Linux struct sigaltstack: {void *ss_sp; int ss_flags; size_t ss_size;} */
struct mldr_linux_sigaltstack {
    void *ss_sp;
    int ss_flags;
    unsigned long ss_size;
};

static long
mldr_linux_sigaltstack(const void *ssp, void *ossp)
{
    struct mldr_linux_sigaltstack in, out;
    const struct mldr_linux_sigaltstack *ss = ssp != NULL ? &in : NULL;
    struct mldr_sigstk_hdr *h = mldr_cur_hdr();
    if (h == NULL)
        return -ENOMEM;
    if (ssp != NULL && mldr_copyin(&in, ssp, sizeof(in)) != 0)
        return -EFAULT;
    uintptr_t grsp = h->trap_guest_rsp;
    int on = h->g_sp != 0 && grsp >= h->g_sp && grsp < h->g_sp + h->g_size;

    if (ossp != NULL) {
        out.ss_sp = (void *)h->g_sp;
        out.ss_size = h->g_size;
        /* START_SIGALTSTACK_XLATE
         * contract: the flag pairs come from the const-schema table
         * mldr_xlate_sigaltstack (one schema, const-schema.toml);
         * LINUX_SS_ONSTACK mirrors `on`, LINUX_SS_DISABLE mirrors an unset or
         * disabled guest stack. */
        out.ss_flags = 0;
        for (size_t oi = 0; oi < sizeof(mldr_xlate_sigaltstack) / sizeof(mldr_xlate_sigaltstack[0]); oi++) {
            const mldr_const_xlate_entry *oe = &mldr_xlate_sigaltstack[oi];
            long guest_flag = mldr_xlate_src_value(oe);
            long host_flag = mldr_xlate_dst_value(oe);
            if (guest_flag == LINUX_SS_ONSTACK) {
                if (on)
                    out.ss_flags |= (int)guest_flag;
            } else if (guest_flag == LINUX_SS_DISABLE) {
                if (h->g_sp == 0 || (h->g_flags & host_flag))
                    out.ss_flags |= (int)guest_flag;
            }
        }
        /* END_SIGALTSTACK_XLATE */
        if (mldr_copyout(ossp, &out, sizeof(out)) != 0)
            return -EFAULT;
    }
    if (ss != NULL) {
        /* START_SIGALTSTACK_IN_XLATE
         * contract: the guest-side SS_DISABLE value comes from the const-schema
         * table mldr_xlate_sigaltstack (one schema, const-schema.toml). */
        long guest_disable = LINUX_SS_DISABLE;
        for (size_t ii = 0; ii < sizeof(mldr_xlate_sigaltstack) / sizeof(mldr_xlate_sigaltstack[0]); ii++) {
            const mldr_const_xlate_entry *ie = &mldr_xlate_sigaltstack[ii];
            if (strcmp(ie->src_const, "LINUX_SS_DISABLE") == 0)
                guest_disable = mldr_xlate_src_value(ie);
        }
        if (on)
            return -EPERM;
        int fl = ss->ss_flags & ~0x80000000 /* SS_AUTODISARM */;
        if (fl & ~guest_disable)
            return -EINVAL;
        if (fl & guest_disable) {
            h->g_sp = 0; h->g_size = 0; h->g_flags = guest_disable;
        } else {
            if (ss->ss_size < 2048)
                return -ENOMEM;
            h->g_sp = (uintptr_t)ss->ss_sp; h->g_size = ss->ss_size; h->g_flags = 0;
        }
        /* END_SIGALTSTACK_IN_XLATE */
    }
    return 0;
}

/* START_MLDR_GUEST_DELIVERY */
#if defined(__x86_64__)
static long freebsd_raw_syscall(long nr, long a1, long a2, long a3,
                                long a4, long a5, long a6);
static int mldr_trap_rip_pending(const ucontext_t *frame);

/* What a thread keeps while a guest handler runs, on the stack the handler runs on.
 * Nothing of it stays on mldr's signal stack, so a handler that leaves by siglongjmp
 * just abandons it, as it would a kernel's signal frame. */
struct mldr_guest_frame {
    ucontext_t uc;          /* the interrupted context, for sigreturn(2) */
    void (*fn)(void *data, void *interrupted, void *trapped);
    void *data;
    ucontext_t *trapped;    /* the trap frame among them, where it waits, or NULL */
    uintptr_t trapped_xstate;   /* and its extended FPU state, or 0 */
    struct mldr_sigstk_hdr *hdr;
    void *held_from;        /* interrupted mldr frames: where they belong, */
    const void *held;       /* where they wait meanwhile */
    size_t held_len;        /* and how much; 0 when guest code was interrupted */
    sigset_t *below;        /* uc_sigmask of the trap frame among them, or NULL */
    int spilled;            /* held is in the spill ring, */
    uint64_t spill_pos;     /* as the record at this position */
    uint64_t spill_serial;  /* with this number */
};

/* Set before the abort() below. The crash handler must not offer that SIGABRT to the
 * guest: its handler would be delivered the same way, fail the same way and abort
 * again, without end. */
static volatile sig_atomic_t mldr_stack_switch_failed;

static void __attribute__((noreturn))
mldr_stack_switch_fatal(const char *msg)
{
    (void)!write(2, msg, strlen(msg));
    mldr_stack_switch_failed = 1;
    abort();
}

/* what XNU's sendsig() does when the frame cannot be put where it belongs */
static void __attribute__((noreturn))
mldr_signal_stack_exhausted(const char *msg)
{
    sigset_t ill;

    (void)!write(2, msg, strlen(msg));
    mldr_stack_switch_failed = 1;
    signal(SIGILL, SIG_DFL);
    sigemptyset(&ill);
    sigaddset(&ill, SIGILL);
    freebsd_raw_syscall(SYS_sigprocmask, SIG_UNBLOCK, (long)&ill, 0, 0, 0, 0);
    raise(SIGILL);
    abort();
}

/* START_MLDR_APP_STACK */
/* The alternate stack of the application is not registered anywhere in mldr: the guest library records it at the
 * top of the stack it registers for itself. These are the first members of struct sigexc_thread_stack in
 * libsystem_kernel's sigexc.c, which the layout, the magic and the place have to match. */
struct mldr_app_stack {
    uint64_t magic;
    const struct mldr_app_stack *self;
    uintptr_t sp;
    size_t size;
    int enabled;
};
#define MLDR_APP_STACK_MAGIC 0x6b63617473657873ULL
#define MLDR_APP_STACK_RECORD_SIZE 64
/* what has to stay free on it below mldr's held frames, for them to go there */
#define MLDR_APP_STACK_ROOM (16 * 1024)

/* the application's alternate stack if rsp is on it, else NULL */
static const struct mldr_app_stack *
mldr_app_stack_at(const struct mldr_sigstk_hdr *h, uintptr_t rsp)
{
    if (h->g_sp == 0)
        return NULL;
    uintptr_t end = h->g_sp + h->g_size;
    if (((end + MLDR_APP_STACK_RECORD_SIZE) & (MLDR_SIGSTK_PAGE - 1)) != 0)
        return NULL;            /* not a stack with a record; the record shares the page of its last byte */
    const struct mldr_app_stack *r = (const struct mldr_app_stack *)end;
    if (r->magic != MLDR_APP_STACK_MAGIC || r->self != r || !r->enabled)
        return NULL;
    return rsp > r->sp && rsp - r->sp <= r->size ? r : NULL;
}
/* END_MLDR_APP_STACK */

/* START_MLDR_HELD_SPILL */
/* Held frames that the application's alternate stack has no room for wait in a ring above the signal stack.
 * The records form a stack, as the handlers that own them nest: a handler that returns gives back its record and
 * whatever was taken after it. One left by siglongjmp gives nothing back itself; the next signal that cuts the
 * application's code at or above the place it was taken from does, or the return of an enclosing handler.
 * Contexts switched by hand do not nest: a record of theirs may be taken over, and its serial number then stops
 * the process when its handler returns, so that it does not go on with another's frames. */
struct mldr_spill_rec {
    uint64_t  pos;             /* its place, */
    uint64_t  serial;          /* and which record this is */
    uint64_t  prev;            /* the one below, or MLDR_SPILL_NONE */
    uintptr_t cut_rsp;         /* the application's rsp that the signal cut, */
    uintptr_t cut_stack;       /* and the alternate stack it was on */
};
_Static_assert(sizeof(struct mldr_spill_rec) <= MLDR_SPILL_ALIGN, "spill record header");

static struct mldr_spill_rec *
mldr_spill_rec_at(const struct mldr_sigstk_hdr *h, uint64_t pos)
{
    return (struct mldr_spill_rec *)(h->base + h->size + pos % MLDR_SPILL_SIZE);
}

static void *
mldr_spill_take(struct mldr_sigstk_hdr *h, size_t len, uintptr_t cut_rsp, uintptr_t cut_stack,
                uint64_t *pos, uint64_t *serial)
{
    size_t need = MLDR_SPILL_ALIGN + ((len + MLDR_SPILL_ALIGN - 1) & ~(size_t)(MLDR_SPILL_ALIGN - 1));

    /* a live handler runs below what its signal cut: the others were left by siglongjmp */
    while (h->spill_top != MLDR_SPILL_NONE) {
        const struct mldr_spill_rec *top = mldr_spill_rec_at(h, h->spill_top);
        if (top->pos != h->spill_top || top->cut_stack != cut_stack || cut_rsp < top->cut_rsp)
            break;
        h->spill_pos = top->pos;
        h->spill_top = top->prev;
    }

    size_t off = h->spill_pos % MLDR_SPILL_SIZE;
    if (off + need > MLDR_SPILL_SIZE)
        h->spill_pos += MLDR_SPILL_SIZE - off;

    struct mldr_spill_rec *rec = mldr_spill_rec_at(h, h->spill_pos);
    rec->pos = h->spill_pos;
    rec->serial = ++h->spill_serial;
    rec->prev = h->spill_top;
    rec->cut_rsp = cut_rsp;
    rec->cut_stack = cut_stack;
    *pos = rec->pos;
    *serial = rec->serial;
    h->spill_top = h->spill_pos;
    h->spill_pos += need;
    return (char *)rec + MLDR_SPILL_ALIGN;
}

/* The handler that owns the record at pos returns. Signals are blocked. */
static void
mldr_spill_give_back(struct mldr_sigstk_hdr *h, uint64_t pos, uint64_t serial)
{
    const struct mldr_spill_rec *rec = mldr_spill_rec_at(h, pos);

    if (rec->pos != pos || rec->serial != serial)
        mldr_stack_switch_fatal("[darling-mldr] FATAL: nested signal handlers overran the held frames\n");
    h->spill_pos = pos;
    h->spill_top = rec->prev;
}
/* END_MLDR_HELD_SPILL */

/*
 * The guest context under a signal. It is uc itself unless mldr's own frames were
 * interrupted; then it is the frame the kernel wrote at the top of the
 * altstack when the thread came onto it. That frame is valid from the first
 * instruction, unlike anything mldr records itself: a pending signal can be delivered
 * before the first instruction of a trap handler.
 */
static ucontext_t *
mldr_guest_ucontext(const struct mldr_sigstk_hdr *h, ucontext_t *uc)
{
    uintptr_t rsp = uc->uc_mcontext.mc_rsp;
    if (rsp < h->base || rsp >= h->base + h->size)
        return uc;

    stack_t ss;
    if (sigaltstack(NULL, &ss) != 0)
        mldr_stack_switch_fatal("[darling-mldr] FATAL: cannot read the signal stack\n");

    /* sendsig()'s layout of a frame placed at the top of the altstack */
    uintptr_t p = (uintptr_t)ss.ss_sp + ss.ss_size;
    uintptr_t xsave = 0;
    if (uc->uc_mcontext.mc_flags & _MC_HASFPXSTATE) {
        p = (p - uc->uc_mcontext.mc_xfpustate_len) & ~(uintptr_t)63;
        xsave = p;
    }
    p = (p - sizeof(struct sigframe)) & ~(uintptr_t)15;
    ucontext_t *below = &((struct sigframe *)p)->sf_uc;
    const mcontext_t *m = &below->uc_mcontext;

    if (m->mc_len != sizeof(mcontext_t) ||
        (xsave != 0 && (uintptr_t)m->mc_xfpustate != xsave) ||
        ((uintptr_t)m->mc_rsp >= h->base && (uintptr_t)m->mc_rsp < h->base + h->size))
        mldr_stack_switch_fatal("[darling-mldr] FATAL: no guest frame at the top of the signal stack\n");
    return below;
}

/* Entered by sigreturn(2) on the handler's stack, as if called. */
static void __attribute__((noreturn, used))
mldr_guest_frame_run(struct mldr_guest_frame *f)
{
    sigset_t all, before = f->uc.uc_sigmask;
    /* The handler's system calls run mldr code that sets errno, and the trap this
     * signal cut may be about to read it. By address: the handler may leave another
     * TLS base behind. */
    int *err = &errno, saved_errno = *err;

    /* The handler sees a thread inside a system call as past the instruction that
     * entered it, and what it leaves there is where the guest resumes. */
    int pending = 0;
    uintptr_t site = 0;
    if (f->trapped != NULL) {
        pending = mldr_trap_rip_pending(f->trapped);
        site = (uintptr_t)f->trapped->uc_mcontext.mc_rip;
        f->trapped->uc_mcontext.mc_rip += pending;
    }
    /* a redirect still waiting belongs to the trap this signal cut, not to the
     * ones the handler is about to take */
    uintptr_t redirect = f->hdr->trap_redirect;
    f->hdr->trap_redirect = 0;
    /* START_TRAPPED_XSTATE
     * The trap frame waits as a copy, and so does its extended FPU state: the place
     * it was taken from is in use. The frame goes back with the pointer it had. */
    __register_t xstate_home = 0;
    if (f->trapped_xstate != 0) {
        xstate_home = f->trapped->uc_mcontext.mc_xfpustate;
        f->trapped->uc_mcontext.mc_xfpustate = (__register_t)f->trapped_xstate;
    }
    /* END_TRAPPED_XSTATE */
    f->fn(f->data, &f->uc, f->trapped);
    if (f->trapped_xstate != 0)
        f->trapped->uc_mcontext.mc_xfpustate = xstate_home;
    if (pending != 0) {
        /* Until the trap handler has stepped over its ud2 it tells its site by
         * rip, so a new rip is applied when that handler returns. */
        if ((uintptr_t)f->trapped->uc_mcontext.mc_rip != site + pending)
            redirect = (uintptr_t)f->trapped->uc_mcontext.mc_rip;
        f->trapped->uc_mcontext.mc_rip = site;
    }
    f->hdr->trap_redirect = redirect;
    *err = saved_errno;

    /* A signal taken after the copy would build its frame over what was just put back. */
    sigfillset(&all);
    freebsd_raw_syscall(SYS_sigprocmask, SIG_SETMASK, (long)&all, 0, 0, 0, 0);
    if (f->spilled)
        mldr_spill_give_back(f->hdr, f->spill_pos, f->spill_serial);
    if (f->held_len != 0)
        memcpy(f->held_from, f->held, f->held_len);
    /* A signal that interrupted a system call: the mask the guest returns to is the
     * one in the trap frame, so the handler's edits of uc_sigmask go there too. */
    if (f->below != NULL) {
        for (int i = 0; i < _SIG_WORDS; i++) {
            uint32_t added = f->uc.uc_sigmask.__bits[i] & ~before.__bits[i];
            uint32_t removed = before.__bits[i] & ~f->uc.uc_sigmask.__bits[i];
            f->below->__bits[i] = (f->below->__bits[i] | added) & ~removed;
        }
    }
    /* the handler may have slept and taken the wake which the call to be entered again has to find */
    if (f->hdr->cancel_armed)
        mldr_wake_self();
    freebsd_raw_syscall(SYS_sigreturn, (long)&f->uc, 0, 0, 0, 0, 0);
    mldr_stack_switch_fatal("[darling-mldr] FATAL: cannot return from a guest signal handler\n");
}
#endif

int
mldr_deliver_guest_signal(void *uctx, int sa_onstack,
                          void (*fn)(void *data, void *interrupted, void *trapped),
                          void *data, size_t len, struct linux_stack_compat *free_top)
{
#if defined(__x86_64__)
    ucontext_t *uc = uctx;
    struct mldr_sigstk_hdr *h = mldr_cur_hdr();

    if (h != NULL && (uintptr_t)uc >= h->base && (uintptr_t)uc < h->base + h->size) {
        /* The frame is on mldr's signal stack. Another signal would be given the
         * same place on the guest stack as this one while it is being filled. */
        sigset_t all, handler_mask;
        sigfillset(&all);
        freebsd_raw_syscall(SYS_sigprocmask, SIG_SETMASK, (long)&all, (long)&handler_mask, 0, 0, 0);

        ucontext_t *guest_uc = mldr_guest_ucontext(h, uc);
        const mcontext_t *guest = &guest_uc->uc_mcontext;
        uintptr_t ir = guest->mc_rsp;
        int on_alt = h->g_sp != 0 && ir >= h->g_sp && ir < h->g_sp + h->g_size;
        int to_alt = sa_onstack && h->g_sp != 0 && !(h->g_flags & LINUX_SS_DISABLE) && !on_alt;
        uintptr_t sp = ir - 128;    /* red zone */
        uintptr_t held_from = 0, held = 0;
        size_t held_len = 0;
        const struct mldr_app_stack *app = mldr_app_stack_at(h, ir);
        uint64_t spill_pos = 0, spill_serial = 0;
        int spilled = 0;

        /* Interrupted mldr frames go to the interrupted stack even when the handler
         * takes the guest's signal stack: that one may be small. The interrupted one
         * may be the application's alternate stack and as small: what XNU would not
         * have put there does not go there. */
        if (guest_uc != uc) {
            held_from = (uc->uc_mcontext.mc_rsp - 128) & ~(uintptr_t)15;
            if (held_from < h->base)
                held_from = h->base;
            held_len = h->base + h->size - held_from;
            spilled = app != NULL && sp < app->sp + held_len + MLDR_APP_STACK_ROOM;
            if (spilled)
                held = (uintptr_t)mldr_spill_take(h, held_len, ir, app->sp, &spill_pos, &spill_serial);
            else
                sp = held = (sp - held_len) & ~(uintptr_t)63;
        }
        if (to_alt) {
            /* The guest may move on from its signal stack to the one interrupted
             * here (a handler without SA_ONSTACK): tell it where that one is free,
             * before data is copied. */
            if (free_top != NULL) {
                free_top->ss_sp = (void *)sp;
                free_top->ss_flags = MLDR_UC_STACK_FREE_TOP;
                free_top->ss_size = ir;
            }
            sp = h->g_sp + h->g_size;
        }

        /* These frames move on to the application's alternate stack, which may be
         * the 8 KB minimum: no more of the extended state than the handler sees. */
        size_t xlen = mldr_fpstate_xsave_len(uc);
        uintptr_t xsave = sp = (sp - xlen) & ~(uintptr_t)63;
        uintptr_t copy = sp = (sp - len) & ~(uintptr_t)15;
        sp = (sp - sizeof(struct mldr_guest_frame)) & ~(uintptr_t)15;
        struct mldr_guest_frame *f = (struct mldr_guest_frame *)sp;
        sp -= 8;                    /* where a call would have put the return address */

        /* a handler without SA_ONSTACK stays on the application's stack: it has to hold the frame */
        if (((on_alt || to_alt) && sp < h->g_sp) || (app != NULL && !to_alt && sp < app->sp))
            mldr_signal_stack_exhausted("[darling-mldr] guest signal stack used up\n");

        if (held_len != 0)
            memcpy((void *)held, (const void *)held_from, held_len);
        f->uc = *uc;
        if (xlen != 0) {
            memcpy((void *)xsave, (const void *)uc->uc_mcontext.mc_xfpustate, xlen);
            f->uc.uc_mcontext.mc_xfpustate = xsave;
            f->uc.uc_mcontext.mc_xfpustate_len = xlen;
        }
        memcpy((void *)copy, data, len);
        f->fn = fn;
        f->data = (void *)copy;
        f->trapped = guest_uc != uc
                         ? (ucontext_t *)(held + ((uintptr_t)guest_uc - held_from))
                         : NULL;
        /* above the trap frame on mldr's stack, so held together with it */
        f->trapped_xstate = guest_uc != uc && (guest->mc_flags & _MC_HASFPXSTATE)
                                ? held + ((uintptr_t)guest->mc_xfpustate - held_from)
                                : 0;
        f->hdr = h;
        f->held_from = (void *)held_from;
        f->held = (const void *)held;
        f->held_len = held_len;
        f->below = guest_uc != uc ? &guest_uc->uc_sigmask : NULL;
        f->spilled = spilled;
        f->spill_pos = spill_pos;
        f->spill_serial = spill_serial;
        /* unwinders see the handler called from the guest code it interrupted */
        *(uintptr_t *)sp = guest->mc_rip;

        long fsbase = 0;
        if (freebsd_raw_syscall(SYS_sysarch, AMD64_GET_FSBASE, (long)&fsbase, 0, 0, 0, 0) != 0)
            mldr_stack_switch_fatal("[darling-mldr] FATAL: cannot read the TLS base\n");

        mcontext_t *mc = &uc->uc_mcontext;
        mc->mc_rbp = guest->mc_rbp;
        mc->mc_rip = (register_t)(uintptr_t)mldr_guest_frame_run;
        mc->mc_rdi = (register_t)(uintptr_t)f;
        mc->mc_rsp = (register_t)sp;
        mc->mc_rflags &= ~(register_t)(PSL_D | PSL_T);
        mc->mc_fsbase = fsbase;             /* as a signal handler: the native TLS base */
        mc->mc_ownedfp = _MC_FPOWNED_NONE;  /* and a clean FPU */
        mc->mc_flags &= ~_MC_HASFPXSTATE;
        uc->uc_sigmask = handler_mask;
        return 1;
    }
#else
    (void)sa_onstack; (void)len; (void)free_top;
#endif
    fn(data, uctx, NULL);
#if defined(__x86_64__)
    if (h != NULL && h->cancel_armed)
        mldr_wake_self();
#endif
    return 0;
}
/* END_MLDR_GUEST_DELIVERY */

/* ── open(2) flag translation ──────────────────────────────────────────────── */

/*
 * purpose:  Convert Linux open(2) flag bits to their FreeBSD equivalents.
 *
 *           Only the access mode (O_RDONLY/O_WRONLY/O_RDWR, the low two bits)
 *           is shared between the two; every other bit sits somewhere else.
 *           Passing them through does not fail loudly — it silently requests
 *           something different. Linux O_CREAT (0x40) reads as FreeBSD O_ASYNC,
 *           so the file is simply not created and the open fails with ENOENT;
 *           Linux O_APPEND (0x400) reads as FreeBSD O_TRUNC, which quietly
 *           empties a file the caller meant to append to.
 * input:    linux_flags — the guest's flag word.
 * output:   the corresponding FreeBSD flag word.
 * sideEffects: none.
 */

/* Lock-free trap-log lines. fprintf(stderr, ...) from the trap handlers takes the FILE lock of stderr; a thread suspended by the
 * suspend signal while it holds that lock (the signal runs the guest handler nested inside the trap, which parks in thread_suspended)
 * blocks every other thread that logs, among them the suspender that has to send thread_resume: a deadlock (host state of a hung run:
 * suspender and watchdog in do_lock_umutex, worker in recvmsg). These lines are built with the converters of trap_log.h into a stack
 * buffer and emitted with one write(2). */
struct mldr_tlb { char b[320]; int n; };
static void mldr_tlb_s(struct mldr_tlb *t, const char *s) { while (*s && t->n < 300) t->b[t->n++] = *s++; }
static void mldr_tlb_d(struct mldr_tlb *t, long v) {
    char tmp[24];
    char *e = tmp + sizeof(tmp);
    char *lo = mldr_fmt_dec(e, v);
    while (lo < e && t->n < 300) t->b[t->n++] = *lo++;
}
static void mldr_tlb_mem(struct mldr_tlb *t, const char *m, int len) { for (int i = 0; i < len && t->n < 300; i++) t->b[t->n++] = m[i]; }
static void mldr_tlb_emit(struct mldr_tlb *t) { t->b[t->n++] = '\n'; (void)!write(2, t->b, (size_t)t->n); }

/* START_SOCK_DOMAIN_TYPE_TRANSLATE */
/* Linux socket type flags (packed in type arg): SOCK_CLOEXEC=02000000, SOCK_NONBLOCK=00004000 */
#define LINUX_SOCK_CLOEXEC  0x80000
#define LINUX_SOCK_NONBLOCK 0x800
#define LINUX_SOCK_TYPE_MASK 0xf

static long mldr_socket_domain_linux_to_freebsd(long domain)
{
    /* START_SOCKET_DOMAIN_XLATE */
    const mldr_const_xlate_entry *e;
    size_t i;
    for (i = 0; i < sizeof(mldr_xlate_socket_domain) / sizeof(mldr_xlate_socket_domain[0]); i++) {
        e = &mldr_xlate_socket_domain[i];
        if (mldr_xlate_src_value(e) == domain) {
            /* empty dst_value → resolve the dst_const name at compile time */
            if (e->dst_expr != NULL)
                return mldr_xlate_dst_value(e);
            if (strcmp(e->dst_const, "AF_UNIX") == 0) return AF_UNIX;
            if (strcmp(e->dst_const, "AF_INET") == 0) return AF_INET;
            if (strcmp(e->dst_const, "AF_INET6") == 0) return AF_INET6;
            return mldr_xlate_dst_value(e);
        }
    }
    return -1; /* not translated */
    /* END_SOCKET_DOMAIN_XLATE */
}

static long mldr_socket_type_linux_to_freebsd(long linux_type)
{
    /* START_SOCKET_TYPE_XLATE
     * contract: flag bits come from the const-schema table mldr_xlate_socket_type
     * (one schema, const-schema.toml). The base type (low nibble) passes through;
     * unknown flag bits are dropped (same as before). */
    long base = linux_type & LINUX_SOCK_TYPE_MASK;
    long out = base;
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_socket_type) / sizeof(mldr_xlate_socket_type[0]); i++) {
        e = &mldr_xlate_socket_type[i];
        if (strcmp(e->direction, "linux_to_freebsd") != 0)
            continue;
        if ((linux_type & mldr_xlate_src_value(e)) != 0) {
            long bv = mldr_xlate_dst_value(e);
            if (e->dst_const != NULL && e->dst_const[0] != '\0') {
                if (strcmp(e->dst_const, "SOCK_NONBLOCK") == 0) bv = SOCK_NONBLOCK;
                else if (strcmp(e->dst_const, "SOCK_CLOEXEC") == 0) bv = SOCK_CLOEXEC;
            }
            out |= bv;
        }
    }
    return out;
    /* END_SOCKET_TYPE_XLATE */
}
/* END_SOCK_DOMAIN_TYPE_TRANSLATE */

/* START_SOCKET_XNU_DEFAULTS */
/* Contract: create a host socket with XNU's defaults — a new AF_INET6 stream or datagram socket starts dual-stack
 * (IPV6_V6ONLY=0); if that option is refused, close the socket and return the error, as socreate_internal does. */
static long mldr_socket_with_xnu_defaults(long domain, long type, long protocol)
{
    long fd = freebsd_raw_syscall(SYS_socket, domain, type, protocol, 0, 0, 0);
    long base = type & LINUX_SOCK_TYPE_MASK;

    if (fd < 0 || domain != AF_INET6 ||
        (base != SOCK_STREAM && base != SOCK_DGRAM))
        return fd;
    int v6only = 0;
    long r = freebsd_raw_syscall(SYS_setsockopt, fd, IPPROTO_IPV6, IPV6_V6ONLY,
                                 (long)&v6only, sizeof(v6only), 0);
    if (r < 0) {
        freebsd_raw_syscall(SYS_close, fd, 0, 0, 0, 0, 0);
        return r;
    }
    return fd;
}
/* END_SOCKET_XNU_DEFAULTS */

/* START_SOCKADDR_LINUX_TO_HOST */
/* The one way an address of the guest reaches the host: bind(2), connect(2), sendto(2), sendmsg(2). The guest hands
 * over the Linux layout (2-byte family, then the payload); FreeBSD wants a 1-byte length, a 1-byte family and the
 * same payload. One address arrives laid out for the host already: the loader's own darlingserver address, which the
 * guest takes by pointer and sends back with the Linux length (sa_len 0, AF_UNIX in byte 1).
 * Returns the length to pass, 0 if the family is not one of these (the address is then passed as it is and the host
 * refuses it), or a negative host errno. */
static long mldr_sockaddr_linux_to_freebsd(const void *in, socklen_t len, struct sockaddr_storage *out)
{
    unsigned char local[sizeof(struct sockaddr_storage)];
    const unsigned char *src = local;
    struct sockaddr_un *un = (struct sockaddr_un *)out;
    size_t path_len;
    unsigned fam;

    if (in == NULL || len < 2)
        return 0;
    if (len > sizeof(*out))
        return -EINVAL;
    if (mldr_copyin(local, in, len) != 0)
        return -EFAULT;
    fam = src[0] | ((unsigned)src[1] << 8);
    if (fam == 1 /* AF_UNIX */ || (src[0] == 0 && src[1] == AF_UNIX)) {
        /* the host sun_path is shorter than the Linux one; a path that does not fit must not become another path */
        path_len = len - 2;
        if (strnlen((const char *)src + 2, path_len) > sizeof(un->sun_path))
            return -ENAMETOOLONG;
        if (path_len > sizeof(un->sun_path))
            path_len = sizeof(un->sun_path);
        memset(out, 0, sizeof(*out));
        memcpy(un->sun_path, src + 2, path_len);
        un->sun_family = AF_UNIX;
        un->sun_len = (unsigned char)(offsetof(struct sockaddr_un, sun_path) + path_len);
        return un->sun_len;
    }
    if (fam != 2 /* AF_INET */ && fam != 10 /* AF_INET6 */)
        return 0;
    memset(out, 0, sizeof(*out));
    memcpy((unsigned char *)out + 2, src + 2, len - 2);
    out->ss_len = (unsigned char)len;
    out->ss_family = (fam == 2) ? AF_INET : AF_INET6;
    return len;
}
/* END_SOCKADDR_LINUX_TO_HOST */

/* START_LINUX_MSGHDR */
/* The two struct msghdr agree only up to msg_control: the lengths are size_t on Linux, and msg_flags sits at
 * offset 48 there but at 44 on FreeBSD, inside the Linux msg_controllen. The host gets a header of its own and
 * the results are written back field by field. */
struct mldr_linux_msghdr {
    void *msg_name;
    uint32_t msg_namelen;
    struct iovec *msg_iov;
    size_t msg_iovlen;
    void *msg_control;
    size_t msg_controllen;
    int msg_flags;
};

static void mldr_msghdr_to_host(const struct mldr_linux_msghdr *gh, struct msghdr *mh)
{
    memset(mh, 0, sizeof(*mh));
    mh->msg_name = gh->msg_name;
    mh->msg_namelen = gh->msg_namelen;
    mh->msg_iov = gh->msg_iov;
    mh->msg_iovlen = (int)gh->msg_iovlen;
    mh->msg_control = gh->msg_control;
    mh->msg_controllen = (socklen_t)gh->msg_controllen;
}
/* END_LINUX_MSGHDR */

/* START_CMSG_TYPE_XLATE */
/* What the two sides call the control messages of a socket (Linux numbers first; SOL_SOCKET is 1 there). The
 * host names a received TOS or TTL by the option which asked for it */
static const struct mldr_cmsg_row { int linux_level, linux_type, host_level, host_sent, host_received; }
mldr_cmsg_types[] = {
    { IPPROTO_IP, 1 /* IP_TOS */, IPPROTO_IP, IP_TOS, IP_RECVTOS },
    { IPPROTO_IP, 2 /* IP_TTL */, IPPROTO_IP, IP_TTL, IP_RECVTTL },
    { IPPROTO_IPV6, 67 /* IPV6_TCLASS */, IPPROTO_IPV6, IPV6_TCLASS, IPV6_TCLASS },
    { IPPROTO_IPV6, 50 /* IPV6_PKTINFO */, IPPROTO_IPV6, IPV6_PKTINFO, IPV6_PKTINFO },
    { IPPROTO_IPV6, 52 /* IPV6_HOPLIMIT */, IPPROTO_IPV6, IPV6_HOPLIMIT, IPV6_HOPLIMIT },
    /* RFC 2292, which the host headers name for the kernel only */
    { IPPROTO_IPV6, 2 /* IPV6_2292PKTINFO */, IPPROTO_IPV6, 19, 19 },
    { IPPROTO_IPV6, 8 /* IPV6_2292HOPLIMIT */, IPPROTO_IPV6, 20, 20 },
    { 1, 29 /* SCM_TIMESTAMP */, SOL_SOCKET, SCM_TIMESTAMP, SCM_TIMESTAMP },
};

/* the other side's type of a control message, or -1 for one the table does not name; the level is the source's */
static int mldr_cmsg_type(int level, int type, int to_bsd)
{
    size_t i;

    for (i = 0; i < sizeof(mldr_cmsg_types) / sizeof(mldr_cmsg_types[0]); i++) {
        const struct mldr_cmsg_row *row = &mldr_cmsg_types[i];

        if (to_bsd && row->linux_level == level && row->linux_type == type)
            return row->host_sent;
        if (!to_bsd && row->host_level == level && row->host_received == type)
            return row->linux_type;
    }
    return -1;
}
/* END_CMSG_TYPE_XLATE */

/* a block already in the Linux layout which carries descriptors: only its data may be closed */
static int mldr_cmsg_carries_rights(const unsigned char *block)
{
    return *(const int *)(block + 8) == 1 /* SOL_SOCKET */ && *(const int *)(block + 12) == SCM_RIGHTS;
}

/* Ancillary data bridge (SCM_RIGHTS). Linux: struct cmsghdr { size_t len; int
 * level; int type; } and SOL_SOCKET == 1. FreeBSD: { socklen_t len; int level;
 * int type; } and SOL_SOCKET == 0xffff. CMSG_LEN is 16 + data in both (the
 * FreeBSD header is padded to 16) and the data starts at +16 in both, so the
 * header is rewritten in place. Without this a descriptor that darlingserver
 * sends (the kqchan reply) arrives as garbage and the guest's kevent64 fails
 * with EBADF. `to_bsd` selects the direction; a block that does not parse
 * (length out of range) is left untouched. */
static void mldr_cmsg_convert(void *ctl, size_t total, int to_bsd)
{
    unsigned char *p = (unsigned char *)ctl;
    size_t off = 0;
    while (ctl != NULL && off + 16 <= total) {
        unsigned char *h = p + off;
        uint64_t len;
        int level, type;
        if (to_bsd) {
            len = *(uint64_t *)h;
            level = *(int *)(h + 8);
            type = *(int *)(h + 12);
        } else {
            len = *(uint32_t *)h;
            level = *(int *)(h + 4);
            type = *(int *)(h + 8);
        }
        if (len < 16 || off + len > total)
            return;
        if (to_bsd) {
            /* START_CMSG_LEVEL_XLATE (const-schema mldr_xlate_msg_flag) */
            const mldr_const_xlate_entry *e;
            size_t i;
            int out_level = level;
            for (i = 0; i < sizeof(mldr_xlate_msg_flag) / sizeof(mldr_xlate_msg_flag[0]); i++) {
                e = &mldr_xlate_msg_flag[i];
                if (strcmp(e->direction, "linux_to_freebsd") != 0) continue;
                if (strcmp(e->src_const, "SOL_SOCKET") != 0) continue;
                if (level == (int)mldr_xlate_src_value(e)) { out_level = (int)mldr_xlate_dst_value(e); break; }
            }
            int out_type = mldr_cmsg_type(level, type, 1);
            /* XNU and Linux take a sent IP_TOS as an int, the host as one byte */
            int tos_word = level == IPPROTO_IP && out_type == IP_TOS && len == 16 + sizeof(int);

            *(uint32_t *)h = tos_word ? 16 + 1 : (uint32_t)len;
            *(int *)(h + 4) = out_level;
            *(int *)(h + 8) = out_type < 0 ? type : out_type;
            *(int *)(h + 12) = 0;
        } else {
            const mldr_const_xlate_entry *e;
            size_t i;
            int out_level = level;
            for (i = 0; i < sizeof(mldr_xlate_msg_flag) / sizeof(mldr_xlate_msg_flag[0]); i++) {
                e = &mldr_xlate_msg_flag[i];
                if (strcmp(e->direction, "freebsd_to_linux") != 0) continue;
                if (strcmp(e->src_const, "SOL_SOCKET") != 0) continue;
                if (level == (int)mldr_xlate_src_value(e)) { out_level = (int)mldr_xlate_dst_value(e); break; }
            }
            int out_type = mldr_cmsg_type(level, type, 0);

            *(uint64_t *)h = len;
            *(int *)(h + 8) = out_level;
            *(int *)(h + 12) = out_type < 0 ? type : out_type;
            /* END_CMSG_LEVEL_XLATE */
        }
        off += (len + 7) & ~(size_t)7;
    }
}

static long
mldr_open_flags_linux_to_freebsd(long linux_flags)
{
    /* START_OPEN_FLAG_XLATE
     * contract: the flag pairs come from the const-schema table
     * mldr_xlate_open_flag (one schema, const-schema.toml). Each pair is a bit:
     * when the guest set the Linux bit, the FreeBSD bit is added to the result.
     * The access mode (low two bits) passes through unchanged. */
    long freebsd_flags = linux_flags & 0x3; /* O_RDONLY/O_WRONLY/O_RDWR */
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_open_flag) / sizeof(mldr_xlate_open_flag[0]); i++) {
        e = &mldr_xlate_open_flag[i];
        if ((linux_flags & mldr_xlate_src_value(e)) != 0)
            freebsd_flags |= mldr_xlate_dst_value(e);
    }
    return freebsd_flags;
    /* END_OPEN_FLAG_XLATE */
}

/* openat(2) with the guest's flag word. The host answers EMLINK when O_NOFOLLOW meets a symbolic link;
 * Linux and XNU call that ELOOP. */
static long
mldr_openat(long dirfd, long path, long linux_flags, long mode)
{
    long flags = mldr_open_flags_linux_to_freebsd(linux_flags);
    long ret = freebsd_raw_syscall(SYS_openat, dirfd, path, flags, mode, 0, 0);

    if (ret == -EMLINK && (flags & O_NOFOLLOW) != 0)
        return -ELOOP;
    /* UFS does not put the name of a file it creates into the name cache, and F_KINFO reads the path of a
     * descriptor from there: F_GETPATH of a new file would be ENOENT until somebody looked the file up. */
    if (ret >= 0 && (flags & O_CREAT) != 0)
        (void)freebsd_raw_syscall(SYS_faccessat, dirfd, path, F_OK, 0, 0, 0);
    return ret;
}

/*
 * purpose:  Translate a Linux clockid(2) value to the FreeBSD clock id of the
 *           same semantics. Checked against the host header
 *           /usr/include/sys/_clock_id.h and clock_gettime(2), NOT against
 *           number identity: above 0 the two OSes number the clocks apart, and
 *           raw Linux 4..7 therefore names FreeBSD's own, different clocks
 *           (4 CLOCK_MONOTONIC, 5 CLOCK_UPTIME, 6 undefined -> EINVAL,
 *           7 CLOCK_UPTIME_PRECISE).
 *
 *           Linux ids (uapi/linux/time.h; the same values sit in-tree in
 *           src/external/xnu/darling/src/libsystem_kernel/emulation/include/
 *           linux_premigration/ext/sys/timerfd.h) map by meaning:
 *             0 CLOCK_REALTIME          -> CLOCK_REALTIME        (both 0)
 *             1 CLOCK_MONOTONIC         -> CLOCK_MONOTONIC       (host 4)
 *             2 CLOCK_PROCESS_CPUTIME_ID-> CLOCK_PROCESS_CPUTIME_ID (host 15)
 *             3 CLOCK_THREAD_CPUTIME_ID -> CLOCK_THREAD_CPUTIME_ID (host 14)
 *             4 CLOCK_MONOTONIC_RAW     -> CLOCK_MONOTONIC       (host 4):
 *                same clock class — monotonic, never wall time, not settable
 *                from userspace; FreeBSD has no separately numbered
 *                unadjusted/RAW sibling and the host header defines no Linux
 *                name for this one, so the plain monotonic clock is the
 *                nearest semantic match.
 *             5 CLOCK_REALTIME_COARSE   -> CLOCK_REALTIME_COARSE: the host
 *                header defines that Linux name as an alias of
 *                CLOCK_REALTIME_FAST (host 10) — wall clock at hardclock-tick
 *                granularity, which is what "coarse" means.
 *             6 CLOCK_MONOTONIC_COARSE  -> CLOCK_MONOTONIC_COARSE, the
 *                header's alias of CLOCK_MONOTONIC_FAST (host 12).
 *             7 CLOCK_BOOTTIME          -> CLOCK_BOOTTIME: the host header
 *                defines it as an alias of CLOCK_MONOTONIC, and
 *                clock_gettime(2) groups it with the clocks that keep
 *                counting while the system is suspended — the timescale
 *                Linux 7 asks for. Pass-through would instead land on host 7
 *                = CLOCK_UPTIME_PRECISE, a "while the machine is running"
 *                uptime clock.
 *
 *           Everything outside 0..7 (Linux 8/9 *_ALARM, 11 TAI, dynamic
 *           timer ids) has no counterpart established here and answers -1 so
 *           the caller fails with EINVAL: pass-through is not an option,
 *           because the FreeBSD number space overlaps those values with real
 *           clocks (host 11 is CLOCK_MONOTONIC_PRECISE) and would read a
 *           different clock without an error.
 * input:    linux_clockid — clockid as the guest passed it.
 * output:   FreeBSD clock id as numbered by sys/_clock_id.h, or -1 when no
 *           counterpart exists.
 * sideEffects: none.
 */
static long
mldr_clockid_linux_to_freebsd(long linux_clockid)
{
    /* START_CLOCKID_XLATE
     * contract: the pairs come from the const-schema table mldr_xlate_clockid
     * (one schema, const-schema.toml); a clockid without a counterpart
     * returns -1 so the caller fails with EINVAL - an explicit error, never a
     * silent pass-through (the FreeBSD number space overlaps the Linux one on
     * other clocks). */
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_clockid) / sizeof(mldr_xlate_clockid[0]); i++) {
        e = &mldr_xlate_clockid[i];
        if (mldr_xlate_src_value(e) == linux_clockid)
            return mldr_xlate_dst_value(e);
    }
    return -1;
    /* END_CLOCKID_XLATE */
}

/* START_MLDR_BOOTTIME_FOLLOW
 * why: XNU moves the published boot time when the wall clock is stepped. The guest's libc
 * makes CLOCK_MONOTONIC out of the two and reads the published value before and after the
 * date, so it starts over on the new pair. Every reading of the wall clock made for the
 * guest, through the entry or through the trap, ends here. */
uint64_t *mldr_boottime_usec_slot;

/* The wall clock less the uptime is the boot time, short of what passes between the two
 * reads: tens of nanoseconds, more only when the thread is interrupted there. */
#define MLDR_BOOTTIME_SLACK_USEC 10

static void
mldr_host_boottime_follow(int64_t wall_usec)
{
    struct timespec up;
    struct timeval boottime;
    size_t size = sizeof(boottime);
    int64_t off;

    if (mldr_boottime_usec_slot == NULL || clock_gettime(CLOCK_UPTIME, &up) != 0)
        return;
    off = wall_usec - ((int64_t)up.tv_sec * 1000000 + up.tv_nsec / 1000)
        - (int64_t)__atomic_load_n(mldr_boottime_usec_slot, __ATOMIC_RELAXED);
    /* this only says when to ask: what gets published is the host's own value */
    if (off > -MLDR_BOOTTIME_SLACK_USEC && off < MLDR_BOOTTIME_SLACK_USEC)
        return;
    if (sysctlbyname("kern.boottime", &boottime, &size, NULL, 0) == 0)
        __atomic_store_n(mldr_boottime_usec_slot,
            (uint64_t)boottime.tv_sec * 1000000 + boottime.tv_usec, __ATOMIC_RELAXED);
}
/* END_MLDR_BOOTTIME_FOLLOW */

/* START_MLDR_HOST_CLOCK
 * why: a guest clock read made as a system call costs a trap, a signal frame and its
 * return; made through libc it stays in user space (vDSO). The guest calls this on its
 * own thread, with its own %gs: libc keeps its thread data behind %fs, which the guest
 * leaves alone, and a successful read touches none of it. */
MLDR_GUEST_ENTRY int
mldr_host_clock_gettime(int linux_clockid, void *timespec)
{
    long clockid = mldr_clockid_linux_to_freebsd(linux_clockid);

    if (clockid < 0)
        return -bsdos_errno_host_to_guest(EINVAL);
    if (clock_gettime((clockid_t)clockid, timespec) != 0)
        return -bsdos_errno_host_to_guest(errno);
    if (clockid == CLOCK_REALTIME) {
        const struct timespec *wall = timespec;

        mldr_host_boottime_follow((int64_t)wall->tv_sec * 1000000 + wall->tv_nsec / 1000);
    }
    return 0;
}

void
mldr_host_clock_prepare(void)
{
    /* the three kinds the guest reads: the last has no vDSO form and binds the system call */
    static const clockid_t used[] = { CLOCK_MONOTONIC, CLOCK_REALTIME, CLOCK_THREAD_CPUTIME_ID };
    struct timespec ts;
    size_t i;

    for (i = 0; i < sizeof(used) / sizeof(used[0]); i++)
        (void)clock_gettime(used[i], &ts);
}
/* END_MLDR_HOST_CLOCK */

/*
 * purpose:  DARLING_TRAP_LOG diagnostic for the guest's anonymous/large mmap.
 *           Logs the arguments the guest passed, the flags and fd actually
 *           handed to the host, and the host's result. Every mmap is logged
 *           (a few hundred per Chrome start).
 * input:    path   — which trap case ("linux" or "darwin");
 *           len, prot, gflags, gfd — guest arguments;
 *           hflags, hfd — host arguments; ret — host return (-errno on error).
 * sideEffects: write(2) on stderr when DARLING_TRAP_LOG is set; nothing else.
 */
static void
mldr_mmap_log(const char *path, long len, long prot, long gflags, long gfd,
              long hflags, long hfd, long ret)
{
    if (!mldr_trap_log_enabled || !mldr_trap_log_handlers)
        return;
    mldr_tlog(path, len, prot);
    mldr_tlogx("mmap-guest-flags-fd", (const void *)(uintptr_t)gflags, gfd);
    mldr_tlogx("mmap-host-flags-fd", (const void *)(uintptr_t)hflags, hfd);
    mldr_tlog(ret < 0 ? "mmap-ret-errno" : "mmap-ret-ok", ret, 0);
}

/* ── signal number translation ─────────────────────────────────────────────── */

/*
 * purpose:  Map a Linux signal number to its FreeBSD equivalent.
 *
 *           The two agree only up to 15 and then diverge sharply: Linux
 *           SIGUSR1 is 10 where FreeBSD has SIGBUS, Linux SIGCHLD is 17 where
 *           FreeBSD has SIGSTOP, and so on. Anything that copies a signal
 *           number or a signal *mask* across the boundary without this ends up
 *           naming a different signal entirely.
 * input:    linux_signo — 1..64.
 * output:   the FreeBSD signal number, or 0 when there is no counterpart
 *           (the realtime signals from 32 up to 64 do not exist on FreeBSD
 *           at all; 16 and 30 carry SIGEMT and SIGINFO).
 * sideEffects: none.
 */
static int
mldr_linux_signo_to_freebsd(int linux_signo)
{
    /* One table for the whole boundary (bsdos_linux_xlate.h); 0 = no counterpart, and the guest realtime
     * numbers 65..126 are not part of the 1..64 range this helper answers for. */
    int r;

    if (linux_signo < 1 || linux_signo > 64)
        return 0;
    r = bsdos_signo_guest_to_host(linux_signo);
    return r < 0 ? 0 : r;
}

/* ── wait4 status / option translation ────────────────────────────────────── */

/*
 * purpose:  Re-encode a FreeBSD wait4 status word for the guest ABI.
 *
 *           FreeBSD host <sys/wait.h>: WIFEXITED is (x & 0177) == 0 and
 *           WEXITSTATUS is x >> 8; WIFSIGNALED is (x & 0177) != 0177 && != 0 &&
 *           x != 0x13 with WTERMSIG = x & 0177; WCOREDUMP is x & WCOREFLAG
 *           (0200, the kernel ORs it in before exiting: kern_ucoredump.c
 *           "sig |= WCOREFLAG"); WIFSTOPPED is (x & 0177) == 0177 with
 *           WSTOPSIG = x >> 8; WIFCONTINUED is "x == 0x13", i.e. a bare SIGCONT,
 *           built by the kernel as "cont ? SIGCONT : W_STOPCODE(p->p_xsig)".
 *
 *           Darwin's <sys/wait.h> (xnu) carries the same bits for the
 *           terminated and stopped words — union wait is w_Termsig:7,
 *           w_Coredump:1, w_Retcode:8 and w_Stopval:8, w_Stopsig:8 — and the
 *           same WCOREFLAG, but spells the continued word W_STOPCODE(SIGCONT),
 *           i.e. 0x137f, and its kernel emits "status = W_STOPCODE(SIGCONT)".
 *           A bare 0x13 matches none of Darwin's WIF* macros, so it has to be
 *           re-spelled; the signalled and stopped signal numbers need no
 *           translation because FreeBSD and Darwin share numbers 1..31
 *           (SIGSTOP 17, SIGCONT 19, SIGCHLD 20 in both).
 *
 *           Linux keeps the same exit word (code in bits 8-15), the same
 *           signalled word (signal in bits 0-6, core bit 0x80) and the same
 *           stopped word (low byte 0x7f, stop signal in bits 8-15) — the host
 *           linuxulator rebuilds exactly those in kern_wait6's caller — but
 *           its continued word is 0xffff, not 0x13, and its signal numbers
 *           diverge from FreeBSD above 15 (Linux SIGBUS 7 / SIGCHLD 17, etc.),
 *           so the signal embedded in the word goes through the signo table.
 *
 * input:    host_status — the int the FreeBSD kernel wrote for wait4.
 * output:   the same event in the guest ABI's encoding.
 * sideEffects: none.
 */
static int
mldr_wait_status_to_darwin(int host_status)
{
    /* START_WAIT_STATUS_DARWIN_XLATE
     * contract: the continued-word spelling comes from the const-schema table
     * mldr_xlate_wait_status (one schema, const-schema.toml) for the
     * freebsd_to_darwin direction. Terminated/stopped words pass through:
     * same layout and same signal numbers on both BSDs. */
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_wait_status) / sizeof(mldr_xlate_wait_status[0]); i++) {
        e = &mldr_xlate_wait_status[i];
        if (strcmp(e->direction, "freebsd_to_darwin") != 0)
            continue;
        if ((host_status & 0xffff) == mldr_xlate_src_value(e))
            return (int)mldr_xlate_dst_value(e);
    }
    return host_status & 0xffff;
    /* END_WAIT_STATUS_DARWIN_XLATE */
}

static int
mldr_wait_status_to_linux(int host_status)
{
    int low, sig;

    host_status &= 0xffff;
    low = host_status & 0x7f;

    /* START_WAIT_STATUS_LINUX_XLATE
     * contract: the continued word comes from the const-schema table
     * mldr_xlate_wait_status (one schema, const-schema.toml) for the
     * freebsd_to_linux direction; the remaining words are rebuilt as below. */
    const mldr_const_xlate_entry *ce;
    size_t ci;

    for (ci = 0; ci < sizeof(mldr_xlate_wait_status) / sizeof(mldr_xlate_wait_status[0]); ci++) {
        ce = &mldr_xlate_wait_status[ci];
        if (strcmp(ce->direction, "freebsd_to_linux") != 0)
            continue;
        if (host_status == mldr_xlate_src_value(ce))
            return (int)mldr_xlate_dst_value(ce);
    }
    /* END_WAIT_STATUS_LINUX_XLATE */

    /* FreeBSD continued word (bare SIGCONT) -> Linux's 0xffff, the same
     * mapping the host linuxulator makes (linux_misc.c: tmpstat = 0xffff). */
    if (low == 0x7f) {                  /* stopped: stop signal in bits 8-15 */
        sig = bsdos_signo_host_to_guest((host_status >> 8) & 0xff);
        if (sig < 0)
            sig = (host_status >> 8) & 0xff;
        return (host_status & 0xff) | ((sig & 0xff) << 8);
    }
    if (low == 0)                       /* exited: exit code in bits 8-15 */
        return host_status & 0xff00;
    /* signalled: terminating signal in bits 0-6, core dump bit 0x80 kept */
    sig = bsdos_signo_host_to_guest(low);
    if (sig < 0)
        sig = low;
    return (host_status & 0xff80) | (sig & 0x7f);
}

/*
 * purpose:  Translate guest wait4 option bits to the host's.
 *
 *           WNOHANG (1) and WUNTRACED (2) are the same in Linux, Darwin and
 *           FreeBSD; the continued bit is not: Linux WCONTINUED is 0x8, Darwin
 *           WCONTINUED is 0x10, FreeBSD WCONTINUED is 4. Passed through, a
 *           Darwin guest's 0x10 lands on the host's WEXITED, and a Linux
 *           guest's 0x8 on the host's WNOWAIT — either way the continued
 *           status this file now re-encodes would never be returned. On Linux
 *           wait4 0x8 is not even the host's continued bit (FreeBSD 4), so it
 *           must be mapped explicitly too.
 *
 *           Linux-only bits with no FreeBSD wait4 counterpart (__WCLONE,
 *           __WALL, __WNOTHREAD) are dropped: mldr's children are ordinary
 *           host processes, so their distinction is not observable here.
 *
 * input:    guest_options — the third argument of the guest's wait4;
 *           guest_is_linux — 1 for the Linux ABI, 0 for the Darwin ABI.
 * output:   the FreeBSD wait4 option bits.
 * sideEffects: none.
 */
static long
mldr_wait_options_to_freebsd(long guest_options, int guest_is_linux)
{
    /* START_WAIT_OPTION_XLATE
     * contract: the option bits come from the const-schema table
     * mldr_xlate_wait_option (one schema, const-schema.toml); the direction
     * field picks the ABI's WCONTINUED value, and a guest bit with no host
     * counterpart is dropped (mldr's children are ordinary host processes). */
    int guest = (int)guest_options;
    int host = 0;
    const char *want = guest_is_linux ? "linux_to_freebsd" : "darwin_to_freebsd";
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_wait_option) / sizeof(mldr_xlate_wait_option[0]); i++) {
        e = &mldr_xlate_wait_option[i];
        if (strcmp(e->direction, "bidirectional") != 0 &&
            strcmp(e->direction, want) != 0)
            continue;
        if ((guest & mldr_xlate_src_value(e)) != 0)
            host |= mldr_xlate_dst_value(e);
    }
    return host;
    /* END_WAIT_OPTION_XLATE */
}

#include "linux_ifioctl.h" /* Linux SIOCGIF* -> host ifreq ioctls; needs freebsd_raw_syscall */
#include "linux_ttyioctl.h" /* Linux terminal ioctls -> host ones; needs freebsd_raw_syscall */

/* START_EPOLL_KNOTES
 * An epoll registration is nothing but the knotes of the descriptor on the kqueue: close() and EPOLL_CTL_DEL take
 * all of it with them. So no filter here may remove its own knote -- EPOLLONESHOT is EV_DISPATCH, which only
 * disables it -- or the registration Linux keeps would be gone and EPOLL_CTL_DEL could not answer for it. What else
 * the guest asked for is kept in ext[2], which the kernel hands back with every event.
 */
#define MLDR_EPOLL_RDHUP    1u /* report the peer's half-close as EPOLLRDHUP */
#define MLDR_EPOLL_DEADPIPE 2u /* a read knote standing for the write end of a pipe without a reader */
/* bits of epoll_event.events Linux leaves unused: the errno of a socket that came up with EPOLLERR */
#define MLDR_EPOLL_SOERROR_SHIFT 16

/* 0 when a knote was there to delete; else -errno, -ENOENT for a descriptor that is not registered. */
static long
mldr_epoll_drop(int epfd, int fd)
{
    static const short filters[] = { EVFILT_READ, EVFILT_WRITE };
    struct kevent kev;
    long res = -ENOENT;
    size_t i;

    /* One at a time: deleting a filter that is not there fails, and a failed change stops the rest of a list. */
    for (i = 0; i < sizeof(filters) / sizeof(filters[0]); i++) {
        EV_SET(&kev, fd, filters[i], EV_DELETE, 0, 0, NULL);
        long r = freebsd_raw_syscall(SYS_kevent, epfd, (long)&kev, 1, 0, 0, 0);
        if (r == 0)
            res = 0;
        else if (res == -ENOENT)
            res = r;
    }
    return res;
}

static long
mldr_epoll_add(int epfd, int fd, short filter, int extra, uint64_t data, uint32_t marks)
{
    struct kevent kev;

    EV_SET(&kev, fd, filter, EV_ADD | extra, 0, 0, (void *)(uintptr_t)data);
    kev.ext[2] = marks;
    return freebsd_raw_syscall(SYS_kevent, epfd, (long)&kev, 1, 0, 0, 0);
}
/* END_EPOLL_KNOTES */

/* START_FD_IOCTL_XLATE
 * The guest issues the descriptor ioctls with Linux numbers. The arguments have the same layout on both sides, the
 * terminal settings excepted: those and the other terminal requests are in linux_ttyioctl.h.
 */
static long
linux_fd_ioctl(long fd, unsigned long cmd, long arg)
{
    unsigned long host;
    long r;

    if (ltty_ioctl(fd, (uint32_t)cmd, arg, &r))
        return r;
    switch (cmd) {
    case 0x541B: host = FIONREAD; break;
    case 0x5421: host = FIONBIO; break;
    case 0x5450: host = FIONCLEX; break;
    case 0x5451: host = FIOCLEX; break;
    case 0x5452: host = FIOASYNC; break;
    case 0x8901: host = FIOSETOWN; break;
    case 0x8903: host = FIOGETOWN; break;
    case 0x5411: /* TIOCOUTQ, SIOCOUTQ: unsent bytes of a tty or a socket */
        r = freebsd_raw_syscall(SYS_ioctl, fd, (long)FIONWRITE, arg, 0, 0, 0);
        if (r != -ENOTTY)
            return r;
        host = TIOCOUTQ;
        break;
    default:
        host = cmd;
        break;
    }
    return freebsd_raw_syscall(SYS_ioctl, fd, (long)host, arg, 0, 0, 0);
}
/* END_FD_IOCTL_XLATE */

/* ── xattr: Linux getxattr/setxattr -> FreeBSD extattr (user namespace) ───── */

/* errors stay host (FreeBSD) errnos: dispatch_linux_syscall translates them once through
 * bsdos_errno_table (ENOATTR -> ENODATA, EOPNOTSUPP -> 95) */
#define xattr_errno_to_linux(r) (r)

/*
 * purpose:  Linux getxattr(path, name, value, size) on a host path (already
 *           vchroot-expanded by the guest) via extattr_get_file in the user
 *           namespace. size 0 returns the attribute size; a buffer smaller
 *           than the attribute gives ERANGE like Linux (FreeBSD truncates).
 */
static long
linux_getxattr(long path, long name, long value, long size)
{
    long need = freebsd_raw_syscall(SYS_extattr_get_file, path, EXTATTR_NAMESPACE_USER, name, 0, 0, 0);
    if (need < 0 || size == 0)
        return xattr_errno_to_linux(need);
    if (need > size)
        return -34;         /* ERANGE, same number on both sides */
    return xattr_errno_to_linux(freebsd_raw_syscall(SYS_extattr_get_file, path, EXTATTR_NAMESPACE_USER, name, value, size, 0));
}

/*
 * purpose:  Linux setxattr(path, name, value, size, flags) via extattr_set_file.
 *           XATTR_CREATE (1) fails with EEXIST and XATTR_REPLACE (2) with
 *           ENODATA as on Linux; returns 0 on success.
 */
static long
linux_setxattr(long path, long name, long value, long size, long flags)
{
    if (flags & 3) {
        long have = freebsd_raw_syscall(SYS_extattr_get_file, path, EXTATTR_NAMESPACE_USER, name, 0, 0, 0);
        if ((flags & 1) && have >= 0)
            return -17;     /* EEXIST */
        if ((flags & 2) && have < 0)
            return xattr_errno_to_linux(have);
    }
    long r = freebsd_raw_syscall(SYS_extattr_set_file, path, EXTATTR_NAMESPACE_USER, name, value, size, 0);
    return r < 0 ? xattr_errno_to_linux(r) : 0;
}

/* Guest-visible parent pid for MACOS_SYS_getppid. Host SYS_getppid is not a
 * Darwin guest pid (probe: child ppid=-1, expected parent pid). For forked
 * children inside one mldr, parent is the forking process's guest pid. */
static pid_t g_mldr_guest_ppid = -1;

/*
 * purpose:  Host fork(2) for the guest's plain-fork forms (Linux clone(SIGCHLD, 0), fork, vfork).
 *           libc fork() (libthr's _thr_fork), not a raw SYS_fork: the child's only thread has a new
 *           tid, and _thr_fork re-initialises it together with the rtld and malloc locks. A raw
 *           SYS_fork skipped that and the child died in its first host libc call (SIGBUS in
 *           snprintf). mldr registers no pthread_atfork handlers, and fork is async-signal-safe
 *           (POSIX), so calling it here, inside the SIGSYS/SIGILL handler, is allowed.
 * output:   0 in the child, the child's pid in the parent, or -errno (FreeBSD errno).
 * sideEffects: creates a process (only the calling thread is copied); updates
 *           g_mldr_guest_ppid in the child to the parent's guest pid.
 */
static long
mldr_host_fork(void)
{
    pid_t parent_pid = getpid();
    pid_t p = fork();

    if (p == 0) {
        g_mldr_guest_ppid = parent_pid;
        mldr_sigstk_fork_child();
    }
    return p < 0 ? -(long)errno : (long)p;
}

/* ── instruction-byte recovery of original eax (x86-64) ───────────────────── */

#if defined(__x86_64__)
/*
 * purpose:  Recover the original eax value (macOS syscall number) from the
 *           instruction bytes immediately before the syscall opcode.
 *
 *           On FreeBSD, mc_rip points past the `syscall` instruction when
 *           SIGSYS is delivered, and mc_rax has been overwritten with ENOSYS.
 *           We scan backward from rip for:
 *             rip[-7-N] = 0xb8          (MOV EAX, imm32)
 *             rip[-6-N..rip-3-N] = imm32 (the macOS syscall class+number)
 *             rip[-2-N..rip-1-N] = padding (N bytes; NOP/alignment/REX)
 *             rip[-2..-1] = 0f 05       (SYSCALL opcode)
 *           where N is 0..32 (handles NOP alignment pads in dyld stubs).
 *           The recovered imm32 must have class byte 0x02 (BSD) or 0xFF (Mach)
 *           to distinguish from false 0xB8 hits in instruction operands.
 *
 * input:    rip_ptr — mc_rip as a byte pointer (points past SYSCALL)
 * output:   recovered eax value, or 0 if the pattern is not found
 * sideEffects: none (read-only access to faulting instruction bytes)
 */
static uint32_t
recover_macos_syscall_nr(const uint8_t *rip_ptr, const uint8_t *rsp_ptr)
{
    /* Confirm bytes[-2..-1] are the SYSCALL opcode (0F 05) */
    if (rip_ptr[-2] != 0x0f || rip_ptr[-1] != 0x05) {
        return 0;
    }

#define SCAN_MAX 32

    /* Scan backward up to 32 bytes for MOV EAX, imm32 (0xB8 followed by 4
     * immediate bytes) with N bytes of padding between the end of MOV and the
     * start of SYSCALL.  For N=0 this is the standard 7-byte stub pattern.
     *
     * Layout for given N:
     *   rip[-7-N] = 0xB8           (MOV EAX opcode)
     *   rip[-6-N..-3-N] = imm32    (macOS syscall number)
     *   rip[-2-N..-1-N] = padding  (N bytes; NOP/alignment/REX prefixes)
     *   rip[-2..-1] = 0F 05        (SYSCALL — already confirmed above)
     *
     * We gate on the class byte (imm32 >> 24) being 0x02 (BSD) or 0xFF (Mach)
     * to reject false 0xB8 hits from unrelated instruction operands. */
    for (int n = 0; n <= SCAN_MAX; n++) {
        const uint8_t *p = rip_ptr - 7 - n;
        if (*p == 0xb8) {
            uint32_t nr;
            memcpy(&nr, p + 1, 4);
            uint8_t cls = (uint8_t)(nr >> 24);
            /* #198: also accept a plain small integer (no class prefix) —
             * a raw Linux-ABI syscall number from the upstream dyld overlay.
             * nr!=0 excludes zero-byte padding false-hits. */
            if (cls == 0x02 || cls == 0xFF || (cls == 0x00 && nr != 0 && nr < 1024)) {
                return nr;
            }
        }
    }

    /* Fallback: generic/variadic syscall wrappers (e.g. libSystem's
     * `syscall(2)`, which dyld's own bootstrap uses) take the macOS syscall
     * number as a caller-supplied RUNTIME value, not a compile-time constant,
     * so they cannot use MOV EAX,imm32. The observed pattern instead spills
     * the number to a stack slot in the prologue and reloads it right before
     * the trap:
     *   8B 44 24 disp8   MOV EAX, [RSP+disp8]   (reload syscall nr)
     *   ...                                      (e.g. MOV R10, RCX — syscall-ABI reg fixup)
     *   0F 05            SYSCALL                 (already confirmed above)
     * RSP is intact at signal-delivery time (only RAX is clobbered by the
     * kernel's ENOSYS), so [RSP+disp8] still holds the real value — read it
     * from the saved context instead of decoding an immediate. */
    for (int n = 0; n <= SCAN_MAX; n++) {
        const uint8_t *p = rip_ptr - 4 - n;
        if (p[0] == 0x8b && p[1] == 0x44 && p[2] == 0x24) {
            int8_t disp8 = (int8_t)p[3];
            uint32_t nr;
            memcpy(&nr, rsp_ptr + disp8, 4);
            uint8_t cls = (uint8_t)(nr >> 24);
            /* #198: also accept a plain small integer (no class prefix) —
             * a raw Linux-ABI syscall number from the upstream dyld overlay.
             * nr!=0 excludes zero-byte padding false-hits. */
            if (cls == 0x02 || cls == 0xFF || (cls == 0x00 && nr != 0 && nr < 1024)) {
                return nr;
            }
        }
    }

#undef SCAN_MAX

    return 0;
}
#endif /* __x86_64__ */

/* ── MSG_* flag translation (probe class a) ──────────────────────────────── */
/* START_MSG_FLAGS_TRANSLATE */
/* Values verified against headers, not memory:
 *   macOS guest: src/external/xnu/bsd/sys/socket.h
 *   Linux guest: src/external/xnu/darling/src/libsystem_kernel/emulation/
 *                include/conversion/network/duct.h (LINUX_MSG_*)
 *   host:        /usr/include/sys/socket.h (FreeBSD 15)
 * macOS shares the low 0x1ff bits with the host (OOB 0x1 .. EOF 0x100, incl.
 * DONTWAIT 0x80 and WAITALL 0x40); only MSG_NOSIGNAL moves (macOS 0x80000 ->
 * host 0x20000), and the macOS-only bits (WAITSTREAM 0x200, FLUSH 0x400,
 * HOLD 0x800, SEND 0x1000, HAVEMORE 0x2000, RCVMORE 0x4000, NEEDSA 0x10000)
 * collide with host NOTIFICATION 0x2000 / NBIO 0x4000 / COMPAT 0x8000 /
 * SOCALLBCK 0x10000, so they are dropped instead of passing a wrong host
 * meaning through. */
static int mldr_macos_msg_flags_to_bsd(int fl)
{
    /* START_MACOS_MSG_FLAGS_XLATE
     * contract: bit pairs come from const-schema table mldr_xlate_msg_flag
     * (direction darwin_to_freebsd). Low 0x1ff bits are identical and pass
     * through; macOS-only bits with no host meaning are dropped. */
    int out = fl & 0x1ff;
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_msg_flag) / sizeof(mldr_xlate_msg_flag[0]); i++) {
        e = &mldr_xlate_msg_flag[i];
        if (strcmp(e->direction, "darwin_to_freebsd") != 0)
            continue;
        if ((fl & mldr_xlate_src_value(e)) != 0)
            out |= mldr_xlate_dst_value(e);
    }
    return out;
    /* END_MACOS_MSG_FLAGS_XLATE */
}

/* Linux -> host: EOR 0x80->0x8, TRUNC 0x20->0x10, DONTWAIT 0x40->0x80,
 * WAITALL 0x100->0x40, FIN 0x200->EOF 0x100, NOSIGNAL 0x4000->0x20000,
 * CMSG_CLOEXEC 0x40000000->0x40000. The
 * Linux-only bits (CTRUNC 0x8, PROXY 0x10, SYN 0x400, CONFIRM 0x800,
 * RST 0x1000, ERRQUEUE 0x2000, MORE 0x8000, FASTOPEN) have no
 * host input meaning and are dropped. The CTRUNC pair (Linux 0x8 -> host
 * 0x20) is recv-side output only — the recvmsg case already maps it back for
 * the guest. */
static int mldr_linux_msg_flags_to_bsd(int fl)
{
    /* START_MSG_FLAGS_XLATE
     * contract: the bit pairs come from the const-schema table
     * mldr_xlate_msg_flag (one schema, const-schema.toml); a Linux bit that
     * the host has no input meaning for is simply not in the table and is
     * dropped. The low OOB|PEEK|DONTROUTE bits are identical on both sides
     * and stay a pass-through mask. */
    int out = fl & 0x7;
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_msg_flag) / sizeof(mldr_xlate_msg_flag[0]); i++) {
        e = &mldr_xlate_msg_flag[i];
        if (strcmp(e->direction, "linux_to_freebsd") != 0)
            continue;
        if (mldr_xlate_src_value(e) > 0x7 &&
            (fl & mldr_xlate_src_value(e)) != 0)
            out |= mldr_xlate_dst_value(e);
    }
    return out;
    /* END_MSG_FLAGS_XLATE */
}
/* END_MSG_FLAGS_TRANSLATE */

/* START_MLDR_GUEST_SIGMASK */
/*
 * purpose:  sigprocmask on behalf of the guest. While a trap handler runs, the
 *           thread's kernel mask is the handler's, and sigreturn replaces it
 *           with uc_sigmask of the trap frame, so a change made with a plain
 *           syscall is thrown away on return. The guest's mask lives in that
 *           frame: it is read and written there. A trap made by a guest signal
 *           handler has its own frame, and returning from that handler restores
 *           the mask of the frame below, as POSIX requires.
 * input:    mc — machine context of the trap frame, NULL when not called from a
 *           trap (the kernel mask is then the guest mask);
 *           how — native SIG_BLOCK / SIG_UNBLOCK / SIG_SETMASK;
 *           set, oldset — native masks, either may be NULL;
 *           expressible — the signals the guest's sigset has a bit for.
 * output:   0, or -errno.
 */
static long
mldr_guest_sigprocmask(mcontext_t *mc, int how, const sigset_t *set,
                       sigset_t *oldset, const sigset_t *expressible)
{
    ucontext_t *uc = NULL;
    sigset_t cur, next;

    sigemptyset(&cur);
    if (mc != NULL) {
        uc = (ucontext_t *)(void *)((char *)mc - offsetof(ucontext_t, uc_mcontext));
        cur = uc->uc_sigmask;
    } else {
        long r = freebsd_raw_syscall(SYS_sigprocmask, SIG_BLOCK, 0, (long)&cur, 0, 0, 0);
        if (r < 0)
            return r;
    }
    if (oldset != NULL)
        *oldset = cur;
    if (set == NULL)
        return 0;
    if (how != SIG_BLOCK && how != SIG_UNBLOCK && how != SIG_SETMASK)
        return -EINVAL;

    /* SETMASK replaces only what the guest's mask can name. The rest stays as it is:
     * thread_suspend (65) and S2C (66) are blocked for the duration of their handlers,
     * and a SETMASK built from a saved guest mask must not reopen them. */
    next = cur;
    for (int nn = 1; nn <= _SIG_MAXSIG; nn++) {
        int in_set = sigismember(set, nn);
        if (how != SIG_SETMASK) {
            if (in_set && how == SIG_BLOCK)
                sigaddset(&next, nn);
            else if (in_set)
                sigdelset(&next, nn);
        } else if (sigismember(expressible, nn)) {
            if (in_set)
                sigaddset(&next, nn);
            else
                sigdelset(&next, nn);
        } else if (mldr_trap_log_enabled && nn >= 65 && sigismember(&cur, nn)) {
            struct mldr_tlb t; t.n = 0;
            mldr_tlb_s(&t, "[traplog] sigprocmask SETMASK keeps native "); mldr_tlb_d(&t, nn);
            mldr_tlb_s(&t, " blocked");
            mldr_tlb_emit(&t);
        }
    }

    /* Guest syscalls arrive as SIGILL or SIGSYS and faults as the rest; a blocked
     * synchronous signal kills the process. The traps are never left blocked. The
     * fault signals the guest may open but not newly close: a frame inside a guest
     * handler whose sa_mask holds them keeps them across a save/restore pair. */
    sigdelset(&next, SIGILL);
    sigdelset(&next, SIGSYS);
    {
        static const int fault_signals[] = { SIGTRAP, SIGBUS, SIGSEGV };
        for (size_t i = 0; i < sizeof(fault_signals) / sizeof(fault_signals[0]); i++) {
            if (!sigismember(&cur, fault_signals[i]))
                sigdelset(&next, fault_signals[i]);
        }
    }
    sigdelset(&next, SIGKILL);
    sigdelset(&next, SIGSTOP);

    if (uc != NULL) {
        uc->uc_sigmask = next;
        return 0;
    }
    long r = freebsd_raw_syscall(SYS_sigprocmask, SIG_SETMASK, (long)&next, 0, 0, 0, 0);
    return r < 0 ? r : 0;
}

/* Darwin's sigset_t is 32 bits and numbers signals 1..31 as FreeBSD does. */
static long
mldr_macos_sigprocmask(mcontext_t *mc, int how, const uint32_t *mac_set, uint32_t *mac_oldset)
{
    sigset_t nset, oset, expressible;
    uint32_t in = 0, out = 0;

    if (mac_set != NULL && mldr_copyin(&in, mac_set, sizeof(in)) != 0)
        return -EFAULT;
    sigemptyset(&nset);
    sigemptyset(&oset);
    sigemptyset(&expressible);
    for (int signo = 1; signo <= 31; signo++) {
        sigaddset(&expressible, signo);
        if (mac_set != NULL && (in & (1U << (signo - 1))) != 0)
            sigaddset(&nset, signo);
    }
    long r = mldr_guest_sigprocmask(mc, how, mac_set != NULL ? &nset : NULL,
                                    &oset, &expressible);
    if (r < 0)
        return r;
    if (mac_oldset != NULL) {
        for (int signo = 1; signo <= 31; signo++) {
            if (sigismember(&oset, signo))
                out |= 1U << (signo - 1);
        }
        if (mldr_copyout(mac_oldset, &out, sizeof(out)) != 0)
            return -EFAULT;
    }
    return 0;
}
/* END_MLDR_GUEST_SIGMASK */

/* ── macOS → FreeBSD syscall dispatcher ───────────────────────────────────── */

/*
 * purpose:  Translate a macOS BSD syscall + arguments to a FreeBSD equivalent
 *           and execute it.
 * input:    macos_nr — macOS BSD syscall number (class prefix already stripped)
 *           a1..a6  — syscall arguments from the saved mcontext
 *           mc      — that mcontext, for the calls that change the trap frame
 * output:   FreeBSD kernel retval (negative = -errno) or 0/positive on success
 * sideEffects: performs the requested kernel operation
 */
static long
dispatch_macos_bsd_syscall_once(unsigned int macos_nr,
                           long a1, long a2, long a3,
                           long a4, long a5, long a6, mcontext_t *mc)
{
    switch (macos_nr) {

    /* ── process lifecycle ──────────────────────────────────────────── */
    case MACOS_SYS_exit:
        mldr_guest_exit((int)a1);

    case MACOS_SYS_fork:
        return mldr_host_fork();

    case MACOS_SYS_getpid:
        return freebsd_raw_syscall(SYS_getpid, 0, 0, 0, 0, 0, 0);

    case MACOS_SYS_getppid:
        if (g_mldr_guest_ppid > 0)
            return (long)g_mldr_guest_ppid;
        return freebsd_raw_syscall(SYS_getppid, 0, 0, 0, 0, 0, 0);

    case MACOS_SYS_getuid:
        return freebsd_raw_syscall(SYS_getuid, 0, 0, 0, 0, 0, 0);

    case MACOS_SYS_getgid:
        return freebsd_raw_syscall(SYS_getgid, 0, 0, 0, 0, 0, 0);

    case MACOS_SYS_getpgrp:
        return freebsd_raw_syscall(SYS_getpgrp, 0, 0, 0, 0, 0, 0);

    case MACOS_SYS_setpgid:
        return freebsd_raw_syscall(SYS_setpgid, a1, a2, 0, 0, 0, 0);

    case MACOS_SYS_wait4: {
        /* The FreeBSD kernel writes its own status word and option bits; both
         * differ from Darwin's continued encoding, so translate around the
         * call. The kernel's copyout has already validated the guest pointer:
         * a bad one returns -EFAULT and nothing here runs. */
        long r = freebsd_raw_syscall(SYS_wait4, a1, a2,
                                     mldr_wait_options_to_freebsd(a3, 0), a4, 0, 0);
        if (r > 0 && a2 != 0) {
            int status;

            if (mldr_copyin(&status, (const void *)a2, sizeof(status)) != 0)
                return -EFAULT;
            status = mldr_wait_status_to_darwin(status);
            if (mldr_copyout((void *)a2, &status, sizeof(status)) != 0)
                return -EFAULT;
        }
        return r;
    }

    /* ── file descriptors ───────────────────────────────────────────── */
    case MACOS_SYS_read:
        return freebsd_raw_syscall(SYS_read, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_write:
        return freebsd_raw_syscall(SYS_write, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_readv:
        return freebsd_raw_syscall(SYS_readv, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_writev:
        return freebsd_raw_syscall(SYS_writev, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_open:
        return freebsd_raw_syscall(SYS_open, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_close:
        return freebsd_raw_syscall(SYS_close, a1, 0, 0, 0, 0, 0);

    case MACOS_SYS_access:
        return freebsd_raw_syscall(SYS_access, a1, a2, 0, 0, 0, 0);

    case MACOS_SYS_dup:
        return freebsd_raw_syscall(SYS_dup, a1, 0, 0, 0, 0, 0);

    case MACOS_SYS_dup2:
        return freebsd_raw_syscall(SYS_dup2, a1, a2, 0, 0, 0, 0);

    case MACOS_SYS_pipe:
        /* FreeBSD 15 dropped SYS_pipe in favour of SYS_pipe2; flags=0 */
        return freebsd_raw_syscall(SYS_pipe2, a1, 0, 0, 0, 0, 0);

    case MACOS_SYS_lseek:
        return freebsd_raw_syscall(SYS_lseek, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_ioctl:
        return freebsd_raw_syscall(SYS_ioctl, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_fcntl:
        return freebsd_raw_syscall(SYS_fcntl, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_fstat:
        /* FreeBSD 15: SYS_fstat = 551 (ino64 variant) */
        return freebsd_raw_syscall(SYS_fstat, a1, a2, 0, 0, 0, 0);

    /* ── memory management ──────────────────────────────────────────── */
    case MACOS_SYS_mmap:
        /* macOS mmap args: addr, len, prot, flags, fd, offset — same layout.
         * Darwin ignores fd under MAP_ANON; FreeBSD returns EINVAL for a
         * non-(-1) fd there, so anonymous mappings forward fd=-1. */
        {
            /* Only the flags whose Darwin and FreeBSD values coincide cross
             * over. Darwin-only bits would otherwise be read as FreeBSD ones:
             * MAP_NOCACHE 0x400 is MAP_STACK (EINVAL unless fd == -1 and
             * PROT_READ|PROT_WRITE), MAP_JIT 0x800 is MAP_NOSYNC, and
             * MAP_RESILIENT_CODESIGN 0x2000 is MAP_GUARD. */
            volatile long host_flags = a4 & (MAP_SHARED | MAP_PRIVATE |
                                             MAP_FIXED | MAP_ANON);
            volatile long hfd = (a4 & MAP_ANON) ? -1 : a5;
            long dr = freebsd_raw_syscall(SYS_mmap, a1, a2, a3, host_flags,
                                          hfd, a6);
            mldr_mmap_log("mmap-darwin-len-prot", a2, a3, a4, a5, host_flags,
                          hfd, dr);
            return dr;
        }

    case MACOS_SYS_munmap:
        return freebsd_raw_syscall(SYS_munmap, a1, a2, 0, 0, 0, 0);

    case MACOS_SYS_mprotect:
        return freebsd_raw_syscall(SYS_mprotect, a1, a2, a3, 0, 0, 0);

    /* ── networking ─────────────────────────────────────────────────── */
    case MACOS_SYS_socket:
        return mldr_socket_with_xnu_defaults(a1, a2, a3);

    case MACOS_SYS_connect:
        return freebsd_raw_syscall(SYS_connect, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_bind:
        return freebsd_raw_syscall(SYS_bind, a1, a2, a3, 0, 0, 0);

    case MACOS_SYS_listen:
        return freebsd_raw_syscall(SYS_listen, a1, a2, 0, 0, 0, 0);

    case MACOS_SYS_accept:
        return freebsd_raw_syscall(SYS_accept, a1, a2, a3, 0, 0, 0);

    /* macOS send/recv/sendto (101/102/133) reached the trap only via
     * non-intercepted libsystem_kernel paths and fell to default ENOSYS
     * (probe class a). send/recv map onto the six-arg host forms with a
     * null address; sendto passes the guest sockaddr through — both sides
     * are BSD-layout (sa_len first byte). */
    case MACOS_SYS_send: /* send(s, buf, len, flags) */
        return freebsd_raw_syscall(SYS_sendto, a1, a2, a3,
            (long)mldr_macos_msg_flags_to_bsd((int)a4), 0, 0);

    case MACOS_SYS_recv: /* recv(s, buf, len, flags) */
        return freebsd_raw_syscall(SYS_recvfrom, a1, a2, a3,
            (long)mldr_macos_msg_flags_to_bsd((int)a4), 0, 0);

    case MACOS_SYS_sendto: /* sendto(s, buf, len, flags, to, tolen) */
        return freebsd_raw_syscall(SYS_sendto, a1, a2, a3,
            (long)mldr_macos_msg_flags_to_bsd((int)a4), a5, a6);

    case MACOS_SYS_select:
        return freebsd_raw_syscall(SYS_select, a1, a2, a3, a4, a5, 0);

    /* ── time ───────────────────────────────────────────────────────── */
    case MACOS_SYS_gettimeofday: {
        /* The third argument takes the monotonic time that goes with the date,
         * in the nanoseconds mach_absolute_time() counts here. A two-argument
         * caller leaves anything in it, which XNU's copyout answers with
         * EFAULT. The host writes a zeroed timezone through its second
         * argument, so it is asked to write there first and fails the same way. */
        long r = freebsd_raw_syscall(SYS_gettimeofday, a1, a2 != 0 ? a2 : a3, 0, 0, 0, 0);

        if (r == 0 && a2 != 0 && a3 != 0)
            r = freebsd_raw_syscall(SYS_gettimeofday, 0, a3, 0, 0, 0, 0);
        if (r == 0 && a3 != 0) {
            struct timespec ts;
            uint64_t ns;

            clock_gettime(CLOCK_MONOTONIC, &ts);
            ns = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
            if (mldr_copyout((void *)a3, &ns, sizeof(ns)) != 0)
                return -EFAULT;
        }
        return r;
    }

    /* ── sysctl ─────────────────────────────────────────────────────── */
    case MACOS_SYS_sysctl:
        /* FreeBSD 15: __sysctl = SYS___sysctl (202) */
        return freebsd_raw_syscall(SYS___sysctl, a1, a2, a3, a4, a5, a6);

    /* ── signals ────────────────────────────────────────────────────── */
    case MACOS_SYS_sigprocmask:
        return mldr_macos_sigprocmask(mc, (int)a1, (const uint32_t *)a2, (uint32_t *)a3);

    default:
        TRAPLOG(
            "[darling-mldr] unhandled macOS BSD syscall %u (0x%x) — ENOSYS\n",
            macos_nr, macos_nr);
        return -ENOSYS;
    }
}

/* ── macOS Mach trap dispatcher ────────────────────────────────────────────── */

/* START_WPORT_SEND_FAIL_LOG
 * contract: a failed mach_msg (send or receive) is logged verbatim from the
 * message header the guest passed: msgh_bits, msgh_remote_port and msgh_id,
 * plus the trap's return code. The header layout mirrors mach_msg_header_t
 * (src/external/xnu/osfmk/mach/message.h, "typedef struct{ ... } mach_msg_header_t")
 * field for field; mldr keeps its own copy because it builds against FreeBSD
 * headers, not the Mach ones. This only logs: the trap's return value and the
 * guest-visible behaviour stay unchanged.
 */
struct mldr_mach_msg_hdr {
    uint32_t bits;
    uint32_t size;
    uint32_t remote_port;
    uint32_t local_port;
    uint32_t voucher_port;
    int32_t  id;
};

static void
mldr_wport_log(const char *trap, int ret, const void *msg)
{
    const struct mldr_mach_msg_hdr *hdr = (const struct mldr_mach_msg_hdr *)msg;

    if (hdr == NULL) {
        TRAPLOG("[darling-mldr] WPORT %s ret=%d msg=null\n", trap, ret);
        return;
    }
    TRAPLOG("[darling-mldr] WPORT %s ret=%d msgh_bits=0x%x msgh_remote_port=0x%x msgh_id=0x%x\n",
        trap, ret, hdr->bits, hdr->remote_port, (uint32_t)hdr->id);
}
/* END_WPORT_SEND_FAIL_LOG */

/*
 * purpose:  Dispatch a macOS Mach trap to darlingserver via RPC.
 *           The five early bootstrap traps (mach_reply_port, *_self_trap, and
 *           mach_msg_trap) are the only ones dyld calls before libSystem is
 *           initialised.  All others are deferred to a future expansion.
 *
 * input:    trap_nr    — raw int32_t Mach trap number (negative, e.g. -28)
 *           a1..a6     — argument registers from the saved mcontext (intact)
 *           stack_arg1 — first stack argument from the Mach-O caller's stack
 *                        (read from mc_rsp+8, past the return address).
 *                        For mach_msg_trap (-31): rcv_msg (7th argument).
 *                        For mach_msg_overwrite (-32): priority (7th argument);
 *                        rcv_msg (8th) would need a separate stack read.
 * output:   port name (uint32_t) on success, or -errno on error
 * sideEffects: issues a synchronous RPC to darlingserver; may log to stderr.
 */
static long
dispatch_mach_trap(int trap_nr,
                   long a1, long a2, long a3,
                   long a4, long a5, long a6,
                   uintptr_t stack_arg1)
{
    uint32_t port_name = 0;
    int ret;

    switch (trap_nr) {

    /* ── bootstrap port traps (no-argument, return a send right) ─────── */
    case MACH_TRAP_task_self_trap:
        ret = dserver_rpc_task_self_trap(&port_name);
        if (ret < 0) {
            TRAPLOG(
                "[darling-mldr] mach_trap: task_self_trap RPC failed: %d\n", ret);
            return (long)ret; /* negative errno */
        }
        return (long)(uint64_t)port_name;

    case MACH_TRAP_host_self_trap:
        ret = dserver_rpc_host_self_trap(&port_name);
        if (ret < 0) {
            TRAPLOG(
                "[darling-mldr] mach_trap: host_self_trap RPC failed: %d\n", ret);
            return (long)ret;
        }
        return (long)(uint64_t)port_name;

    case MACH_TRAP_thread_self_trap:
        ret = dserver_rpc_thread_self_trap(&port_name);
        if (ret < 0) {
            TRAPLOG(
                "[darling-mldr] mach_trap: thread_self_trap RPC failed: %d\n", ret);
            return (long)ret;
        }
        return (long)(uint64_t)port_name;

    case MACH_TRAP_mach_reply_port:
        ret = dserver_rpc_mach_reply_port(&port_name);
        if (ret < 0) {
            TRAPLOG(
                "[darling-mldr] mach_trap: mach_reply_port RPC failed: %d\n", ret);
            return (long)ret;
        }
        return (long)(uint64_t)port_name;

    /* ── mach_msg_trap: full IPC send/receive ────────────────────────── */
    /* macOS mach_msg_trap (-31) args:
     *   rdi=msg, rsi=option, rdx=send_size, r10=rcv_size, r8=rcv_name,
     *   r9=timeout, [rsp+8]=rcv_msg  (7th arg — first stack slot).
     * We pass rcv_msg from the Mach-O caller's stack (stack_arg1) rather
     * than duplicating msg, which is only correct for in-place receive.
     * priority defaults to 0 (not present in the 7-argument trap form). */
    case MACH_TRAP_mach_msg_trap:
        ret = dserver_rpc_mach_msg_overwrite(
            (void*)a1,               /* msg */
            (int32_t)a2,             /* option */
            (uint32_t)a3,            /* send_size */
            (uint32_t)a4,            /* rcv_size */
            (uint32_t)a5,            /* rcv_name */
            (uint32_t)a6,            /* timeout */
            0,                       /* priority (absent in 7-arg form) */
            (void*)stack_arg1        /* rcv_msg from caller's stack */
        );
        /* START_WPORT_LOG_MSG_TRAP */
        if (ret != 0) {
            mldr_wport_log("mach_msg_trap", ret, (void*)a1);
        }
        /* END_WPORT_LOG_MSG_TRAP */
        if (ret < 0) {
            TRAPLOG(
                "[darling-mldr] mach_trap: mach_msg_trap RPC failed: %d\n", ret);
            return (long)ret;
        }
        return 0; /* MACH_MSG_SUCCESS */

    case MACH_TRAP_mach_msg_overwrite:
        /* 9-argument form: a1=msg, a2=option, a3=send_sz, a4=rcv_sz,
         * a5=rcv_name, a6=timeout; [rsp+8]=priority (7th, stack_arg1),
         * [rsp+16]=rcv_msg (8th — not yet read; default to msg). */
        ret = dserver_rpc_mach_msg_overwrite(
            (void*)a1,               /* msg */
            (int32_t)a2,             /* option */
            (uint32_t)a3,            /* send_size */
            (uint32_t)a4,            /* rcv_size */
            (uint32_t)a5,            /* rcv_name */
            (uint32_t)a6,            /* timeout */
            (uint32_t)stack_arg1,    /* priority from caller's stack */
            (void*)a1                /* rcv_msg: default to msg (stack+16 TODO) */
        );
        /* START_WPORT_LOG_MSG_OVERWRITE */
        if (ret != 0) {
            mldr_wport_log("mach_msg_overwrite", ret, (void*)a1);
        }
        /* END_WPORT_LOG_MSG_OVERWRITE */
        if (ret < 0) {
            TRAPLOG(
                "[darling-mldr] mach_trap: mach_msg_overwrite RPC failed: %d\n", ret);
            return (long)ret;
        }
        return 0;

    default:
        TRAPLOG(
            "[darling-mldr] mach_trap: unhandled Mach trap %d — ENOSYS\n",
            trap_nr);
        return -ENOSYS;
    }

    /* suppress unused-parameter warnings for architectures where a1..a6
     * are not read by all paths */
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6;
    (void)stack_arg1;
}

#if defined(__x86_64__)
/* ── Linux struct stat translation (x86-64 only, #198) ────────────────────── */

/* Linux x86-64 struct stat (asm/stat.h) — 144 bytes, completely different
 * field order/sizes/count from FreeBSD's ino64 struct stat (extra
 * st_bsdflags/st_padding1/birthtime/st_flags/st_gen fields, different
 * nlink/mode widths, no nsec-adjacent-to-sec pairing). A naive pointer
 * passthrough of FreeBSD's native stat(2)/fstat(2) buffer — what this code
 * used to do — hands dyld a buffer it then reads at LINUX field offsets,
 * silently returning garbage (this is the same class of bug as the
 * sockaddr_un/sigaltstack layout mismatches above, just not yet caught by
 * a build+truss pass before now). */
struct linux_stat {
    unsigned long l_st_dev;
    unsigned long l_st_ino;
    unsigned long l_st_nlink;
    unsigned int  l_st_mode;
    unsigned int  l_st_uid;
    unsigned int  l_st_gid;
    unsigned int  l_pad0;
    unsigned long l_st_rdev;
    long          l_st_size;
    long          l_st_blksize;
    long          l_st_blocks;
    /* Named l_st_atime (not st_atime) — <sys/stat.h> #defines st_atime/
     * st_mtime/st_ctime to st_atim.tv_sec/etc, which would otherwise mangle
     * these field names via macro expansion. */
    unsigned long l_st_atime;
    unsigned long l_st_atime_nsec;
    unsigned long l_st_mtime;
    unsigned long l_st_mtime_nsec;
    unsigned long l_st_ctime;
    unsigned long l_st_ctime_nsec;
    long          l_unused[3];
};

/*
 * purpose:  Fill a Linux-ABI struct stat from a FreeBSD-native one.
 * input:    nst — a FreeBSD struct stat already populated by a real
 *           stat(2)/fstat(2)/fstatat(2) call.
 * output:   *out is overwritten with the Linux-layout equivalent.
 * sideEffects: none.
 */
static int
translate_native_stat_to_linux(const struct stat *nst, void *guest)
{
    struct linux_stat out;

    memset(&out, 0, sizeof(out));
    out.l_st_dev     = (unsigned long)nst->st_dev;
    out.l_st_ino     = (unsigned long)nst->st_ino;
    out.l_st_nlink   = (unsigned long)nst->st_nlink;
    out.l_st_mode    = (unsigned int)nst->st_mode;
    out.l_st_uid     = (unsigned int)nst->st_uid;
    out.l_st_gid     = (unsigned int)nst->st_gid;
    out.l_st_rdev    = (unsigned long)nst->st_rdev;
    out.l_st_size    = (long)nst->st_size;
    out.l_st_blksize = (long)nst->st_blksize;
    out.l_st_blocks  = (long)nst->st_blocks;
    out.l_st_atime      = (unsigned long)nst->st_atim.tv_sec;
    out.l_st_atime_nsec = (unsigned long)nst->st_atim.tv_nsec;
    out.l_st_mtime      = (unsigned long)nst->st_mtim.tv_sec;
    out.l_st_mtime_nsec = (unsigned long)nst->st_mtim.tv_nsec;
    out.l_st_ctime      = (unsigned long)nst->st_ctim.tv_sec;
    out.l_st_ctime_nsec = (unsigned long)nst->st_ctim.tv_nsec;
    return mldr_copyout(guest, &out, sizeof(out));
}

/* ── Linux-ABI syscall dispatcher (x86-64 only, #198) ─────────────────────── */

#if defined(__x86_64__)

/* ── guest image registry / diagnostic traps ───────────────────────────────── */

/* Page granularity for the mprotect() dance done when rewriting bytes of an
 * already-mapped image — used both by the MLDR_TRAP_AT sites below and by
 * mldr_patch_linux_raw_syscalls further down. */
#define MLDR_PATCH_PAGE_SIZE 4096u

/* ── timerfd ───────────────────────────────────────────────────────────────── */

/*
 * A Linux timerfd is a file descriptor that becomes readable when the timer
 * fires. Linux implements it as its own object; the closest FreeBSD object for
 * timer is EVFILT_TIMER, which lives inside a kqueue and is not a readable
 * descriptor at all, so the two halves have to be bridged: timerfd_create
 * hands back a kqueue fd (pollable, and nestable inside the outer kqueue our
 * epoll shim uses), while read() on that fd has to be answered with the
 * expiration count from the timer.
 *
 * The clockid the guest asked for is kept with the descriptor: Linux
 * timerfd_settime with TFD_TIMER_ABSTIME takes the deadline as an absolute
 * time on that clock, so converting it to a relative EVFILT_TIMER delay must
 * subtract "now" read on the same clock. EVFILT_TIMER itself runs on the
 * monotonic clock, so a CLOCK_REALTIME timerfd still cannot observe wall-clock
 * steps — only the ABSTIME conversion is made clock-correct here.
 */

/* START_TIMERFD_MARK
 * What makes a kqueue a timerfd is written into the kqueue itself, as two EVFILT_USER knotes nobody triggers: one
 * says that it is a timerfd, the other which clock it was created with. The kernel then keeps the mark exactly as
 * long as a descriptor means that kqueue (dup, SCM_RIGHTS, up to the last close), so there is no table to size, to
 * lock against other threads from the SIGILL handler, or to leave stale when a descriptor number is reused after
 * close, fork or exec.
 */
#define MLDR_TIMERFD_MARK ((uintptr_t)0x7466640000000000ULL)
/* the clock knote of FreeBSD clock id c is MLDR_TIMERFD_MARK + 1 + c */

/* A change with no flags only looks the knote up: it fails on anything that is not a kqueue holding it. */
static bool
mldr_timerfd_has(int fd, uintptr_t ident)
{
    struct kevent kev;

    EV_SET(&kev, ident, EVFILT_USER, 0, 0, 0, NULL);
    return freebsd_raw_syscall(SYS_kevent, fd, (long)&kev, 1, 0, 0, 0) == 0;
}

static bool
mldr_is_timerfd(int fd)
{
    return mldr_timerfd_has(fd, MLDR_TIMERFD_MARK);
}

/* The FreeBSD clock id a timerfd was created with. */
static int
mldr_timerfd_clockid(int fd)
{
    for (size_t i = 0; i < sizeof(mldr_xlate_clockid) / sizeof(mldr_xlate_clockid[0]); i++) {
        int clockid = (int)mldr_xlate_dst_value(&mldr_xlate_clockid[i]);

        if (mldr_timerfd_has(fd, MLDR_TIMERFD_MARK + 1 + (uintptr_t)clockid))
            return clockid;
    }
    return CLOCK_MONOTONIC;
}

/* Returns the new descriptor or -errno; a full descriptor table is EMFILE, as on Linux. */
static long
mldr_timerfd_open(int clockid, unsigned int kqueue_flags)
{
    struct kevent kev[2];
    long fd = freebsd_raw_syscall(SYS_kqueuex, kqueue_flags, 0, 0, 0, 0, 0);

    if (fd < 0)
        return fd;
    EV_SET(&kev[0], MLDR_TIMERFD_MARK, EVFILT_USER, EV_ADD, 0, 0, NULL);
    EV_SET(&kev[1], MLDR_TIMERFD_MARK + 1 + (uintptr_t)clockid, EVFILT_USER, EV_ADD, 0, 0, NULL);
    long r = freebsd_raw_syscall(SYS_kevent, fd, (long)kev, 2, 0, 0, 0);
    if (r < 0) {
        freebsd_raw_syscall(SYS_close, fd, 0, 0, 0, 0, 0);
        return r;
    }
    return fd;
}
/* END_TIMERFD_MARK */

/*
 * purpose:  Answer a read(2) on a timerfd with the u64 expiration count Linux
 *           callers expect, collected from the underlying EVFILT_TIMER.
 * input:    fd — the timerfd; buf/len — caller's buffer.
 * output:   8 on success, or a negative errno.
 * sideEffects: consumes the pending expirations from the kqueue.
 *
 *           Divergence: a Linux timerfd read blocks until the timer fires
 *           unless the fd is non-blocking, whereas this always polls and
 *           reports EAGAIN when nothing has expired. Callers reach here after
 *           their event loop said the fd was readable, so the blocking case
 *           does not arise in practice; making it block would mean sleeping
 *           inside the SIGILL handler.
 */
static long
mldr_timerfd_read(int fd, void *buf, size_t len)
{
    if (buf == NULL)
        return -EFAULT;
    if (len < sizeof(uint64_t))
        return -EINVAL;

    struct kevent kev;
    struct timespec zero = { 0, 0 };
    long n = freebsd_raw_syscall(SYS_kevent, fd, 0, 0,
                                 (long)&kev, 1, (long)&zero);
    if (n < 0)
        return n;
    if (n == 0)
        return -EAGAIN;

    /* EVFILT_TIMER reports in kev.data how many times the timeout elapsed
     * since it was last collected — the same quantity timerfd returns. */
    uint64_t count = (uint64_t)kev.data;
    if (count == 0)
        count = 1;

    if (mldr_copyout(buf, &count, sizeof(count)) != 0)
        return -EFAULT;
    return (long)sizeof(count);
}

/*
 * mldr executes the guest Mach-O images directly in its own address space, so
 * they are not host dynamic-linker modules: a host debugger sees no symbols for
 * them at all (lldb resolves `break -n objc_exception_throw` to "no locations")
 * and dyld's own image list lives only in guest memory it can't walk. Nothing
 * else records which image an address belongs to, so a crash address or a
 * return address on the stack is unattributable without this table.
 *
 * Fixed-size and never freed on purpose: this is written from the syscall
 * dispatch path, reached from a signal handler.
 */
#define MLDR_MAX_IMAGES 128
#define MLDR_MAX_TRAPS    8

struct mldr_image {
    uintptr_t base;
    size_t    size;
    char      name[64];
};

struct mldr_trap {
    uintptr_t addr;
    uintptr_t image_base;
    char      label[96];
    /* Control #103: a resumable trap saves the two bytes it replaced and
     * emulates the overwritten instruction instead of dying, so one site can
     * report every hit (lock/unlock counts). emulate: 1 = pushq %rbp,
     * 2 = xchgl %eax,(%rcx), 0 = die after reporting (the #97-#102 behaviour). */
    uint8_t   orig[4];
    int       resume;
    int       emulate;
    long      hits;
};

static struct mldr_image _mldr_images[MLDR_MAX_IMAGES];
static int _mldr_image_count;
static struct mldr_trap _mldr_traps[MLDR_MAX_TRAPS];
static int _mldr_trap_count;

/*
 * purpose:  Last path component of a path, for matching and reporting.
 * input:    path — NUL-terminated path.
 * output:   pointer into path, never NULL.
 * sideEffects: none.
 */
static const char *
mldr_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash != NULL ? slash + 1 : path;
}

/*
 * purpose:  Describe an address as "<image>+0x<offset>", the form that can be
 *           handed straight to llvm-nm/llvm-objdump on that image to get a
 *           function name.
 * input:    addr — address to resolve; out/outsz — caller's buffer.
 * output:   out, always NUL-terminated ("0x... <unknown>" if unresolvable).
 * sideEffects: none.
 */
const char *
mldr_describe_addr(uintptr_t addr, char *out, size_t outsz)
{
    /* Control #148 step 27: mldr's own text was invisible here, so the
     * rt_sigaction audit printed "from 0x2270a5 <unknown>" for what was
     * mldr's own trap dispatch (diag4181: the resetter of the SIGTRAP
     * disposition stayed unnamed). Capture the exec mapping that contains
     * this function once — kinfo_getvmmap needs no procfs, the same source
     * the SIGTRAP audit's map dump already uses; the snapshot is cached and
     * later calls stay pure lookups. */
    static uintptr_t self_lo, self_hi;
    static char self_name[32];
    static int self_done;
    if (!self_done) {
        self_done = 1;
        int cnt = 0;
        struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &cnt);
        if (v != NULL) {
            uintptr_t anchors[2] = {
                (uintptr_t)&mldr_describe_addr,
                (uintptr_t)&self_done,
            };
            for (int i = 0; i < cnt; i++) {
                uintptr_t s = (uintptr_t)v[i].kve_start;
                uintptr_t e = (uintptr_t)v[i].kve_end;
                int covers = (s <= anchors[0] && anchors[0] < e) ||
                             (s <= anchors[1] && anchors[1] < e);
                if (covers && v[i].kve_path[0] != '\0') {
                    self_lo = s;
                    self_hi = e;
                    snprintf(self_name, sizeof(self_name), "%s",
                             mldr_basename(v[i].kve_path));
                    break;
                }
            }
            free(v);
        }
    }
    if (self_hi != 0 && addr >= self_lo && addr < self_hi) {
        snprintf(out, outsz, "%s+0x%lx", self_name,
                 (unsigned long)(addr - self_lo));
        return out;
    }

    for (int i = 0; i < _mldr_image_count; i++) {
        uintptr_t base = _mldr_images[i].base;

        if (addr >= base && addr < base + _mldr_images[i].size) {
            snprintf(out, outsz, "%s+0x%lx", _mldr_images[i].name,
                     (unsigned long)(addr - base));
            return out;
        }
    }

    snprintf(out, outsz, "0x%lx <unknown>", (unsigned long)addr);
    return out;
}

/* START_MAPPED_FILE_SITE */
/* Guest dylibs and frameworks are mapped by dyld, so they are not in the
 * loader's image registry; the kernel's map still names the file, and the
 * offset in it tells which check died. Leaves out untouched when addr is not
 * in a file mapping. */
static void
mldr_describe_mapped_file(uintptr_t addr, char *out, size_t outsz)
{
    int cnt = 0;
    struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &cnt);

    for (int i = 0; v != NULL && i < cnt; i++) {
        uintptr_t lo = (uintptr_t)v[i].kve_start;

        if (addr < lo || addr >= (uintptr_t)v[i].kve_end)
            continue;
        if (v[i].kve_path[0] != '\0')
            snprintf(out, outsz, "%s+0x%llx", mldr_basename(v[i].kve_path),
                     (unsigned long long)(addr - lo + v[i].kve_offset));
        break;
    }
    free(v);
}
/* END_MAPPED_FILE_SITE */

/*
 * purpose:  Plant a one-shot ud2 breakpoint at <image>+<offset> for every entry
 *           in MLDR_TRAP_AT that names the image just mapped, so guest code
 *           reaching that address reports who called it and dies there.
 *
 *           This exists because the usual way to answer "who threw this
 *           exception" is unavailable: a host debugger cannot set a breakpoint
 *           by symbol in a guest image (see the registry comment above), and
 *           the guest images are Apple binaries that can't be rebuilt with
 *           instrumentation. mldr already maps every image and already fields
 *           #UD via sigill_handler, so it is the one component that can do
 *           this at all. Offsets come from `llvm-nm <dylib>` — for example
 *           MLDR_TRAP_AT='libc++abi.dylib+0x2c670' for __cxa_throw.
 * input:    base/size of the mapping; name — its basename.
 * output:   none.
 * sideEffects: rewrites two bytes of the mapped image and records the site;
 *           the original instruction is destroyed, so a planted trap is fatal
 *           by design rather than resumable.
 */
static void
mldr_plant_traps(uintptr_t base, size_t size, const char *name)
{
    /* Control #103: MLDR_TRAP_AT plants fatal one-shot traps (the #97-#102
     * behaviour); MLDR_TRAP_RESUME_AT plants resumable ones — the overwritten
     * instruction is emulated and execution continues, so the site reports
     * every hit and the run reaches abort instead of dying at the first lock. */
    const char *envs[2];
    int resume_flags[2];

    envs[0] = getenv("MLDR_TRAP_AT");
    resume_flags[0] = 0;
    envs[1] = getenv("MLDR_TRAP_RESUME_AT");
    resume_flags[1] = 1;

    for (int k = 0; k < 2; k++) {
        const char *spec = envs[k];

        if (spec == NULL)
            continue;

        while (*spec != '\0') {
            const char *end = strchr(spec, ',');
            size_t entry_len = (end != NULL) ? (size_t)(end - spec) : strlen(spec);

            /* Split on the LAST '+', not the first: library names contain '+' of
             * their own — libc++abi.dylib being exactly the one this gets pointed
             * at most often, where splitting on the first '+' yields the image
             * name "libc" and silently matches nothing. */
            const char *plus = NULL;
            for (size_t i = entry_len; i > 0; i--) {
                if (spec[i - 1] == '+') {
                    plus = &spec[i - 1];
                    break;
                }
            }

            if (plus != NULL) {
                size_t name_len = (size_t)(plus - spec);

                if (strlen(name) == name_len
                    && strncmp(spec, name, name_len) == 0) {
                    unsigned long off = strtoul(plus + 1, NULL, 0);

                    if (off >= size) {
                        fprintf(stderr,
                            "[darling-mldr] MLDR_TRAP_AT: offset 0x%lx is past the"
                            " end of %s's 0x%zx-byte executable mapping — ignored\n",
                            off, name, size);
                    } else if (_mldr_trap_count >= MLDR_MAX_TRAPS) {
                        fprintf(stderr,
                            "[darling-mldr] MLDR_TRAP_AT: no room for %s+0x%lx"
                            " (max %d traps)\n", name, off, MLDR_MAX_TRAPS);
                    } else {
                        uint8_t *at = (uint8_t *)(base + off);
                        uintptr_t page = (uintptr_t)at
                            & ~((uintptr_t)MLDR_PATCH_PAGE_SIZE - 1);

                        if (mprotect((void *)page, MLDR_PATCH_PAGE_SIZE * 2,
                                     PROT_READ | PROT_WRITE | PROT_EXEC) < 0) {
                            fprintf(stderr,
                                "[darling-mldr] MLDR_TRAP_AT: mprotect for %s+0x%lx"
                                " failed: %s\n", name, off, strerror(errno));
                        } else {
                            struct mldr_trap *t = &_mldr_traps[_mldr_trap_count++];

                            t->orig[0] = at[0];
                            t->orig[1] = at[1];
                            t->orig[2] = at[2];
                            t->orig[3] = at[3];
                            t->resume = resume_flags[k];
                            t->emulate = 0;
                            t->hits = 0;
                            if (t->resume) {
                                /* Emulation is chosen by the ORIGINAL bytes.
                                 * A 3-byte movq %rsp,%rbp (48 89 e5) is used
                                 * instead of the 1-byte pushq %rbp: a 2-byte
                                 * ud2 would clobber the byte after a 1-byte
                                 * instruction, and int3 does not trap in this
                                 * guest. The 3-byte form leaves the next
                                 * instruction intact and re-traps every call. */
                                if (at[0] == 0x87 && at[1] == 0x01) {
                                    t->emulate = 2;      /* xchgl %eax,(%rcx) */
                                } else if (at[0] == 0x89 && at[1] == 0xc3) {
                                    t->emulate = 4;      /* movl %eax,%ebx */
                                } else if (at[0] == 0xe8) {
                                    t->emulate = 5;      /* callq rel32 */
                                } else if (at[0] == 0x48 && at[1] == 0x89
                                           && at[2] == 0xe5) {
                                    t->emulate = 3;      /* movq %rsp,%rbp */
                                } else if (at[0] == 0x55 && at[1] == 0x48
                                           && at[2] == 0x89 && at[3] == 0xe5) {
                                    t->emulate = 6;      /* pushq %rbp; movq %rsp,%rbp */
                                } else {
                                    t->resume = 0;       /* cannot emulate: die */
                                }
                            }

                            at[0] = 0x0f;
                            at[1] = 0x0b;   /* ud2 */
                            mprotect((void *)page, MLDR_PATCH_PAGE_SIZE * 2,
                                     PROT_READ | PROT_EXEC);

                            t->addr = (uintptr_t)at;
                            t->image_base = base;
                            snprintf(t->label, sizeof(t->label), "%s+0x%lx",
                                     name, off);
                            fprintf(stderr,
                                "[darling-mldr] MLDR_TRAP_AT: armed %s at %p"
                                " (resume=%d emulate=%d orig=%02x%02x)\n",
                                t->label, (void *)at, t->resume, t->emulate,
                                t->orig[0], t->orig[1]);
                        }
                    }
                }
            }

            if (end == NULL)
                break;
            spec = end + 1;
        }
    }
}

/*
 * purpose:  Report a planted trap being hit: which site, the argument registers,
 *           the immediate caller, and every stack slot that looks like a return
 *           address into a known image — a usable backtrace where a debugger
 *           can produce none.
 *
 *           For an __cxa_throw site rsi is the std::type_info*, whose name
 *           string sits one pointer in; printing it identifies the exception
 *           type, which is the thing dyld's bare "dyld std::__terminate()"
 *           never says.
 * input:    trap — the site that was hit; mc — faulting thread context.
 * output:   none.
 * sideEffects: writes the report to stderr.
 */
/*
 * purpose:  Render the lock-word watch line for the report. MLDR_TRAP_WATCH_OFF
 *           is an offset into the trapped image; MLDR_TRAP_WATCH is
 *           "<image>+<offset>" and resolves through the image registry, so a
 *           word in a DIFFERENT image than the trap (the Chrome framework lock,
 *           trapped in libsystem_platform) is read at the right address.
 * input:    out/outsz — caller's buffer; image_base — the trapped image's base.
 * output:   out, always NUL-terminated (empty if no watch is configured).
 */
static void
mldr_watch_string(char *out, size_t outsz, uintptr_t image_base)
{
    const char *wimg = getenv("MLDR_TRAP_WATCH");
    const char *woff = getenv("MLDR_TRAP_WATCH_OFF");

    out[0] = '\0';
    if (wimg != NULL) {
        const char *plus = strrchr(wimg, '+');

        if (plus != NULL) {
            size_t nlen = (size_t)(plus - wimg);
            unsigned long o = strtoul(plus + 1, NULL, 0);

            for (int j = 0; j < _mldr_image_count; j++) {
                if (strlen(_mldr_images[j].name) == nlen
                    && strncmp(_mldr_images[j].name, wimg, nlen) == 0) {
                    uintptr_t wa = _mldr_images[j].base + (uintptr_t)o;
                    uint64_t wv = 0;
                    int ok = mldr_dump_read_guarded(wa, &wv);

                    snprintf(out, outsz,
                        "watch %.*s+0x%lx @0x%llx = 0x%016llx (ok=%d)",
                        (int)nlen, wimg, o,
                        (unsigned long long)wa, (unsigned long long)wv, ok);
                    return;
                }
            }
            snprintf(out, outsz, "watch %s: image not mapped", wimg);
        }
    } else if (woff != NULL) {
        unsigned long o = strtoul(woff, NULL, 0);
        uintptr_t wa = image_base + (uintptr_t)o;
        uint64_t wv = 0;
        int ok = mldr_dump_read_guarded(wa, &wv);

        snprintf(out, outsz, "watch +0x%lx @0x%llx = 0x%016llx (ok=%d)",
                 o, (unsigned long long)wa, (unsigned long long)wv, ok);
    }
}

static void
mldr_report_trap(struct mldr_trap *trap, const mcontext_t *mc)
{
    char buf[160];
    char watch[256];
    long host_tid = 0;
    long tsd_tid = -1;

    trap->hits++;
    freebsd_raw_syscall(SYS_thr_self, (long)&host_tid, 0, 0, 0, 0, 0);
    mldr_watch_string(watch, sizeof(watch), trap->image_base);

    /* Control #107: the id the lock itself uses is TSD slot 3 (%gs:0x18, see
     * _os_unfair_lock_lock). Read it through the guest GS base from the signal
     * context, so the lock's owner can be matched in the lock's own id space,
     * not the host thr_self space. */
    {
        uint64_t v = 0;

        if (mc->mc_gsbase != 0
            && mldr_dump_read_guarded((uintptr_t)mc->mc_gsbase + 0x18, &v))
            tsd_tid = (long)(uint32_t)v;
    }

    /* Control #103: a resumable site is hit many times, so it prints one line
     * per hit (rdi is the lock word, tid says which thread) instead of the full
     * stack walk; the count of these lines per rdi is the lock/unlock table. */
    if (trap->resume) {
        const uintptr_t *sp = (const uintptr_t *)(uintptr_t)mc->mc_rsp;
        /* emulate==3 traps the movq AFTER pushq %rbp, so [rsp] is the saved
         * rbp and the caller's return address is one slot up. */
        int retslot = (trap->emulate == 3) ? 1 : 0;

        TRAPLOG(
            "[darling-mldr] hit #%ld %s rdi=0x%llx rsi=0x%llx rdx=0x%llx rax=0x%llx tid=0x%lx tsd=0x%lx from %s %s\n",
            trap->hits, trap->label, (unsigned long long)mc->mc_rdi,
            (unsigned long long)mc->mc_rsi,
            (unsigned long long)mc->mc_rdx,
            (unsigned long long)mc->mc_rax,
            (unsigned long)host_tid, (unsigned long)tsd_tid,
            mldr_describe_addr(sp[retslot], buf, sizeof(buf)), watch);
        /* Control #110: the return chain, as in #77 — raw stack words plus every
         * slot resolving into a known image, so a back-jump cycle inside one
         * function can be told from a re-entrant call by its frames. */
        TRAPLOG("  [rsp]");
        for (int i = 0; i < 6; i++)
            TRAPLOG(" %llx", (unsigned long long)sp[i]);
        TRAPLOG("\n");
        for (int i = 0; i < 24; i++) {
            uintptr_t slot = sp[i];

            for (int j = 0; j < _mldr_image_count; j++) {
                if (slot >= _mldr_images[j].base
                    && slot < _mldr_images[j].base + _mldr_images[j].size) {
                    TRAPLOG("  [rsp+%3d] %s\n", i * 8,
                            mldr_describe_addr(slot, buf, sizeof(buf)));
                    break;
                }
            }
        }
        return;
    }

    TRAPLOG("\n[darling-mldr] === MLDR_TRAP_AT hit #%ld: %s ===\n",
            trap->hits, trap->label);
    TRAPLOG("  rdi=0x%llx rsi=0x%llx rdx=0x%llx rcx=0x%llx rax=0x%llx\n",
            (unsigned long long)mc->mc_rdi, (unsigned long long)mc->mc_rsi,
            (unsigned long long)mc->mc_rdx, (unsigned long long)mc->mc_rcx,
            (unsigned long long)mc->mc_rax);

    /* MLDR_TRAP_STR=rdi|rsi|rdx|rcx: print the NUL-terminated guest string
     * that register points to (up to 255 bytes, guarded reads). Lets a trap
     * at a call taking a C string show the argument, which the register
     * line alone cannot. */
    {
        const char *sreg = getenv("MLDR_TRAP_STR");

        if (sreg != NULL) {
            uint64_t base = 0;
            char sb[256];
            int n = 0;

            int deref = 0;

            /* "*reg": the register points to a std::string; show its three
             * words, then follow the first one (the data pointer when the
             * string is in its long form). */
            if (sreg[0] == '*') {
                deref = 1;
                sreg++;
            }
            if (strcmp(sreg, "rdi") == 0) base = mc->mc_rdi;
            else if (strcmp(sreg, "rsi") == 0) base = mc->mc_rsi;
            else if (strcmp(sreg, "rdx") == 0) base = mc->mc_rdx;
            else if (strcmp(sreg, "rcx") == 0) base = mc->mc_rcx;
            if (deref && base != 0) {
                uint64_t sw[3] = {0, 0, 0};

                for (int k = 0; k < 3; k++)
                    (void)mldr_dump_read_guarded((uintptr_t)base + 8u * k, &sw[k]);
                TRAPLOG("  MLDR_TRAP_STR struct @0x%llx: %016llx %016llx %016llx\n",
                        (unsigned long long)base, (unsigned long long)sw[0],
                        (unsigned long long)sw[1], (unsigned long long)sw[2]);
                base = sw[0];
            }
            for (; base != 0 && n < 255; n++) {
                uint64_t w = 0;

                if (!mldr_dump_read_guarded((uintptr_t)base + (uintptr_t)n, &w)
                    || (char)w == 0)
                    break;
                sb[n] = ((char)w >= 0x20 && (char)w < 0x7f) ? (char)w : '?';
            }
            sb[n] = 0;
            TRAPLOG("  MLDR_TRAP_STR %s -> \"%s\" (len %d)\n", sreg, sb, n);
            TRAPLOG("  MLDR_TRAP_STR hex:");
            for (int k = 0; base != 0 && k < 64; k++) {
                uint64_t w = 0;

                if (!mldr_dump_read_guarded((uintptr_t)base + (uintptr_t)k, &w))
                    break;
                TRAPLOG(" %02x", (unsigned)(w & 0xff));
            }
            TRAPLOG("\n");
        }
    }

    /* Control #103/#107: host thr_self names the thread; the TSD id is the one
     * the lock uses (the abort's rdi is exactly this TSD id, #104). */
    TRAPLOG("  guest tid = 0x%lx\n", (unsigned long)host_tid);
    TRAPLOG("  guest TSD tid = 0x%lx (%%gs:0x18)\n",
            (unsigned long)tsd_tid);

    /* __cxa_throw(void *exc, std::type_info *tinfo, void (*dest)(void*)) —
     * tinfo->__type_name is the second pointer of the type_info object. */
    if (strstr(trap->label, "c++abi") != NULL && mc->mc_rsi != 0) {
        const char *const *namep =
            (const char *const *)(uintptr_t)(mc->mc_rsi + 8);

        if (*namep != NULL)
            TRAPLOG("  exception type: %s\n", *namep);
    }

    /* rip is AT the ud2, so nothing has been pushed yet: [rsp] is still the
     * caller's return address. */
    const uintptr_t *sp = (const uintptr_t *)(uintptr_t)mc->mc_rsp;

    TRAPLOG("  called from %s\n",
            mldr_describe_addr(sp[0], buf, sizeof(buf)));

    /* Control #112: dump the bytes at the trap site and, for a lazy stub's
     * `jmp *disp(%rip)`, resolve the lazy pointer to its real target. The trap
     * itself overwrote the first two bytes (ud2), so take them from orig[]. */
    {
        uint8_t code[16];
        int ok = 1;

        code[0] = trap->orig[0];
        code[1] = trap->orig[1];
        for (int i = 2; i < 16; i++) {
            uint64_t w = 0;
            if (!mldr_dump_read_guarded((uintptr_t)mc->mc_rip + (uintptr_t)i, &w)) {
                ok = 0;
                break;
            }
            code[i] = (uint8_t)w;
        }
        if (ok) {
            TRAPLOG("  code @rip:");
            for (int i = 0; i < 16; i++)
                TRAPLOG(" %02x", code[i]);
            TRAPLOG("\n");
            if (code[0] == 0xff && code[1] == 0x25) {
                int32_t d = 0;
                uintptr_t ptr;
                uint64_t tgt = 0;

                memcpy(&d, code + 2, 4);
                ptr = (uintptr_t)mc->mc_rip + 6 + (intptr_t)d;
                if (mldr_dump_read_guarded(ptr, &tgt))
                    TRAPLOG("  stub jmp *0x%llx -> 0x%llx %s\n",
                            (unsigned long long)ptr, (unsigned long long)tgt,
                            mldr_describe_addr(tgt, buf, sizeof(buf)));
            }
        }
    }

    TRAPLOG("  stack slots resolving into known images:\n");
    for (int i = 0; i < 48; i++) {
        uintptr_t slot = sp[i];

        for (int j = 0; j < _mldr_image_count; j++) {
            if (slot >= _mldr_images[j].base
                && slot < _mldr_images[j].base + _mldr_images[j].size) {
                TRAPLOG("    [rsp+%3d] %s\n", i * 8,
                        mldr_describe_addr(slot, buf, sizeof(buf)));
                break;
            }
        }
    }
    if (watch[0] != '\0')
        TRAPLOG("  %s\n", watch);
}

/* 1 when MLDR_LOG_MAPPINGS asks for one line per mapping. */
static int
mldr_log_mappings(void)
{
    static int enabled = -1;

    if (enabled < 0)
        enabled = darling_env_switch("MLDR_LOG_MAPPINGS");
    return enabled;
}

/*
 * purpose:  Record a file-backed mapping in the image registry, log it when
 *           asked, and — for executable ones — arm any MLDR_TRAP_AT site that
 *           names it.
 *
 *           Non-executable segments are registered too, not just code. A guest
 *           pointer often refers to one: a format string, a constant, a vtable
 *           all live in __DATA_CONST or __TEXT,__cstring, which are mapped
 *           separately from the executable segment. Registering only the
 *           executable ones left every such pointer unresolvable, which is
 *           exactly what stalled reading a diagnostic string out of the guest.
 * input:    base/size of the mapping just created, fd it was mapped from,
 *           executable — whether the mapping carries PROT_EXEC.
 * output:   none.
 * sideEffects: appends to the image registry; writes one line per mapping to
 *           stderr when MLDR_LOG_MAPPINGS is set; may rewrite two bytes of an
 *           executable image (see mldr_plant_traps).
 */
static void
mldr_note_mapping(void *base, size_t size, int fd, bool executable)
{
    struct kinfo_file kf;
    const char *path;

    /*
     * F_KINFO, not macOS's F_GETPATH — FreeBSD has no F_GETPATH at all, and
     * kf_path is where it puts the same information. kf_structsize must be
     * filled in by the caller; the kernel rejects the request otherwise.
     *
     * Raw syscall rather than libc fcntl(): this runs from the SIGILL handler's
     * dispatch path, same reasoning as every other freebsd_raw_syscall here.
     * The path resolves through the namecache, so it can legitimately come back
     * empty for an unlinked or uncached vnode — report the mapping either way
     * instead of dropping the line, since the base address is the useful half.
     */
    kf.kf_structsize = sizeof(kf);
    if (freebsd_raw_syscall(SYS_fcntl, fd, F_KINFO, (long)&kf, 0, 0, 0) == 0
        && kf.kf_path[0] != '\0')
        path = kf.kf_path;
    else
        path = "<path unavailable>";

    if (mldr_log_mappings())
        TRAPLOG("[darling-mldr] %s-mapping %p+0x%zx fd=%d %s\n",
                executable ? "exec" : "data", base, size, fd, path);

    const char *name = mldr_basename(path);

    if (_mldr_image_count < MLDR_MAX_IMAGES) {
        struct mldr_image *img = &_mldr_images[_mldr_image_count++];

        img->base = (uintptr_t)base;
        img->size = size;
        /* Tag data segments so an address resolving into one is not mistaken
         * for a code offset that could be fed to llvm-nm. */
        snprintf(img->name, sizeof(img->name), "%s%s",
                 name, executable ? "" : " (data)");
    }

    if (executable)
        mldr_plant_traps((uintptr_t)base, size, name);
}
#endif /* __x86_64__ */

/*
 * purpose:  MLDR_ABORT_TRACE=1: when the guest kills itself with SIGABRT,
 *           print the guest frame-pointer chain (raw addresses, up to 32) and
 *           any text that rdi/rsi/rdx or the first stack slots point to, so
 *           the CHECK message of a Chromium abort is on record.
 * input:    mc — saved guest context (may be NULL)
 * sideEffects: writes to stderr; all reads are guarded and cannot fault.
 */
static void
mldr_abort_trace(const mcontext_t *mc)
{
    /* One buffer, one write(2): several guest threads can abort at once and
     * their lines must not interleave. */
    static __thread char out[12288];
    size_t len = 0;
#define AP(...) do { if (len < sizeof(out)) { int _n = snprintf(out + len, sizeof(out) - len, __VA_ARGS__); \
                     if (_n > 0) len += (size_t)_n; } } while (0)
    if (mc == NULL)
        return;
    AP("[darling-mldr] ABORT-TRACE rip=0x%llx rsp=0x%llx rbp=0x%llx\n",
       (unsigned long long)mc->mc_rip, (unsigned long long)mc->mc_rsp,
       (unsigned long long)mc->mc_rbp);
    /* Register state at abort point — rax = syscall number on ud2/syscall,
     * rdi/rsi/rdx = first three args per x86-64 ABI, rest for diagnostic. */
    AP("[darling-mldr] ABORT-REG rax=0x%llx rdi=0x%llx rsi=0x%llx rdx=0x%llx"
       " r10=0x%llx r8=0x%llx r9=0x%llx rcx=0x%llx r11=0x%llx\n",
       (unsigned long long)mc->mc_rax,
       (unsigned long long)mc->mc_rdi,
       (unsigned long long)mc->mc_rsi,
       (unsigned long long)mc->mc_rdx,
       (unsigned long long)mc->mc_r10,
       (unsigned long long)mc->mc_r8,
       (unsigned long long)mc->mc_r9,
       (unsigned long long)mc->mc_rcx,
       (unsigned long long)mc->mc_r11);
    AP("[darling-mldr] ABORT-FRAME 0 0x%llx\n", (unsigned long long)mc->mc_rip);
    uintptr_t fp = (uintptr_t)mc->mc_rbp;
    for (int i = 1; i < 32 && fp != 0 && (fp & 7) == 0; i++) {
        uint64_t nfp = 0, ret = 0;
        if (!mldr_dump_read_guarded(fp, &nfp) ||
            !mldr_dump_read_guarded(fp + 8, &ret) || ret == 0)
            break;
        AP("[darling-mldr] ABORT-FRAME %d 0x%llx\n", i, (unsigned long long)ret);
        if (nfp <= fp)
            break;
        fp = (uintptr_t)nfp;
    }
    uint64_t vals[3 + 16];
    char names[3 + 16][12];
    int nv = 0;
    vals[nv] = (uint64_t)mc->mc_rdi; snprintf(names[nv++], 12, "rdi");
    vals[nv] = (uint64_t)mc->mc_rsi; snprintf(names[nv++], 12, "rsi");
    vals[nv] = (uint64_t)mc->mc_rdx; snprintf(names[nv++], 12, "rdx");
    for (int i = 0; i < 16; i++) {
        uint64_t w = 0;
        if (!mldr_dump_read_guarded((uintptr_t)mc->mc_rsp + 8 * (uintptr_t)i, &w))
            break;
        vals[nv] = w; snprintf(names[nv++], 12, "sp+%d", 8 * i);
    }
    for (int i = 0; i < nv; i++) {
        char buf[264];
        int n = 0, done = 0;
        if (vals[i] < 0x10000)
            continue;
        for (; n < 256 && !done; n += 8) {
            uint64_t w = 0;
            if (!mldr_dump_read_guarded((uintptr_t)vals[i] + (uintptr_t)n, &w))
                break;
            memcpy(buf + n, &w, 8);
            char *z = memchr(&w, 0, 8);
            if (z) { n += (int)(z - (char *)&w); done = 1; break; }
        }
        if (n > 256) n = 256;
        int ok = n >= 4;
        for (int k = 0; k < n && ok; k++) {
            unsigned char c = (unsigned char)buf[k];
            if (!((c >= 32 && c < 127) || c == '\n' || c == '\t')) ok = 0;
        }
        if (!ok)
            continue;
        buf[n] = '\0';
        for (int k = 0; k < n; k++)
            if (buf[k] == '\n') buf[k] = ' ';
        AP("[darling-mldr] ABORT-STR %s=0x%llx \"%s\"\n", names[i],
           (unsigned long long)vals[i], buf);
    }
#undef AP
    if (len >= sizeof(out)) len = sizeof(out) - 1;
    freebsd_raw_syscall(SYS_write, 2, (long)out, (long)len, 0, 0, 0);
}

/*
 * Linux x86-64 struct sysinfo, spelled out (the guest sees the Linux layout, not FreeBSD headers):
 * 112 bytes. loads[] are fixed point with 16 fractional bits (SI_LOAD_SHIFT). Fields with no cheap
 * host source stay 0 rather than being invented: procs, sharedram, bufferram, totalswap/freeswap,
 * totalhigh/freehigh. mem_unit is 1, so the ram fields are bytes.
 */
struct mldr_linux_sysinfo {
    long          uptime;
    unsigned long loads[3];
    unsigned long totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    unsigned short procs;
    unsigned short pad;
    unsigned long totalhigh, freehigh;
    unsigned int  mem_unit;
    char          _f[20 - 2 * sizeof(long) - sizeof(int)];
};
_Static_assert(sizeof(struct mldr_linux_sysinfo) == 112, "Linux x86-64 struct sysinfo is 112 bytes");

/*
 * purpose:  Linux sysinfo(2). Runs inside the SIGILL handler: no stdio, no malloc, only raw
 *           syscalls and sysctl(3) on fixed or by-name mibs (sysctlnametomib allocates nothing).
 * input:    out — guest struct sysinfo*
 * output:   0, or -EFAULT for a NULL pointer
 * sideEffects: writes the whole 112-byte struct; a field whose sysctl fails stays 0.
 */
static long
mldr_linux_sysinfo(void *out)
{
    struct mldr_linux_sysinfo si;
    if (out == NULL)
        return -EFAULT;
    memset(&si, 0, sizeof(si));

    struct timespec ts;
    if (freebsd_raw_syscall(SYS_clock_gettime, CLOCK_UPTIME, (long)&ts, 0, 0, 0, 0) == 0)
        si.uptime = (long)ts.tv_sec;

    struct loadavg la;
    size_t len = sizeof(la);
    int mib_la[2] = { CTL_VM, VM_LOADAVG };
    if (sysctl(mib_la, 2, &la, &len, NULL, 0) == 0 && len == sizeof(la) && la.fscale > 0) {
        for (int i = 0; i < 3; i++)
            si.loads[i] = (unsigned long)(((unsigned long long)la.ldavg[i] << 16) / (unsigned long)la.fscale);
    }

    unsigned long physmem = 0;
    len = sizeof(physmem);
    int mib_pm[2] = { CTL_HW, HW_PHYSMEM };
    if (sysctl(mib_pm, 2, &physmem, &len, NULL, 0) == 0 && len == sizeof(physmem))
        si.totalram = physmem;

    unsigned int freepages = 0;
    len = sizeof(freepages);
    if (sysctlbyname("vm.stats.vm.v_free_count", &freepages, &len, NULL, 0) == 0 && len == sizeof(freepages)) {
        unsigned long fr = (unsigned long)freepages * (unsigned long)getpagesize();
        si.freeram = (si.totalram != 0 && fr > si.totalram) ? si.totalram : fr;
    }

    si.mem_unit = 1;
    return mldr_copyout(out, &si, sizeof(si)) == 0 ? 0 : -EFAULT;
}

/*
 * purpose:  Translate a raw Linux x86-64 syscall (as made directly by the
 *           upstream dyld/libdyld.dylib overlay binary, which was compiled
 *           to run on Linux) to a FreeBSD equivalent and execute it.
 * input:    linux_nr — Linux syscall number; a1..a6 — arguments (already in
 *           the right registers: Linux and FreeBSD raw syscall ABI share the
 *           same argument-register convention on x86-64); mc — the caller's
 *           mcontext_t*, needed only by arch_prctl (see its case) to patch
 *           mc_fsbase/mc_gsbase directly. May be NULL for call sites that
 *           can't reach arch_prctl (sigill_handler's two known ud2 sites).
 * output:   FreeBSD kernel retval (negative = -errno) or 0/positive on success
 * sideEffects: performs the requested kernel operation.
 */
static long mldr_linux_fcntl(long fd, long cmd, long arg, mcontext_t *mc);

/* START_LINUX_SYSCALLS_EXTRA_INCLUDE */
#include "linux_syscalls_extra.h" /* needs the helpers above */
/* END_LINUX_SYSCALLS_EXTRA_INCLUDE */

/* START_MLDR_DARLING_MOUNTS */
/*
 * The guest cannot read the host mount table: it has no /proc/self/mounts, and Linux statfs carries no mount names.
 * A private prctl option answers from statfs, fstatfs and getfsstat of the host in Darwin's statfs64 layout. The
 * mount points are host paths, the guest library maps them. An older loader answers EINVAL to the unknown option.
 */
#define DARLING_PR_MOUNTS   0x444d4e54 /* "DMNT", the guest library has the same value */
#define DARLING_MOUNTS_PATH 1
#define DARLING_MOUNTS_FD   2
#define DARLING_MOUNTS_ALL  3
#define DARLING_MOUNTS_MAX  1024

struct mldr_darwin_statfs64 {
    uint32_t f_bsize;
    int32_t  f_iosize;
    uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
    int32_t  f_fsid[2];
    uint32_t f_owner, f_type, f_flags, f_fssubtype;
    char     f_fstypename[16];
    char     f_mntonname[1024];
    char     f_mntfromname[1024];
    uint32_t f_reserved[8];
};
_Static_assert(sizeof(struct mldr_darwin_statfs64) == 2168, "Darwin statfs64 layout");

static void
mldr_darwin_statfs(const struct statfs *in, struct mldr_darwin_statfs64 *out)
{
    memset(out, 0, sizeof(*out));
    out->f_bsize  = (uint32_t)in->f_bsize;
    out->f_iosize = in->f_iosize > INT32_MAX ? INT32_MAX : (int32_t)in->f_iosize;
    out->f_blocks = in->f_blocks;
    out->f_bfree  = in->f_bfree;
    /* the host counts these below zero once the reserve is in use, Darwin's counters are unsigned */
    out->f_bavail = in->f_bavail < 0 ? 0 : (uint64_t)in->f_bavail;
    out->f_files  = in->f_files;
    out->f_ffree  = in->f_ffree < 0 ? 0 : (uint64_t)in->f_ffree;
    out->f_fsid[0] = in->f_fsid.val[0];
    out->f_fsid[1] = in->f_fsid.val[1];
    out->f_owner  = in->f_owner;
    out->f_type   = in->f_type;
    /* these bits have one value on both systems, the others do not (0x10 is MNT_NODEV there, NFSv4 ACLs here) */
    out->f_flags  = (uint32_t)(in->f_flags & (MNT_RDONLY | MNT_SYNCHRONOUS | MNT_NOEXEC | MNT_NOSUID |
        MNT_UNION | MNT_ASYNC | MNT_LOCAL | MNT_QUOTA | MNT_ROOTFS));
    strlcpy(out->f_fstypename, in->f_fstypename, sizeof(out->f_fstypename));
    strlcpy(out->f_mntonname, in->f_mntonname, sizeof(out->f_mntonname));
    strlcpy(out->f_mntfromname, in->f_mntfromname, sizeof(out->f_mntfromname));
}

/* op PATH and FD fill one entry and return 0; ALL returns the number of entries, or of mounts when out is NULL. */
static long
mldr_darling_mounts(long op, long target, struct mldr_darwin_statfs64 *out, long count)
{
    if (op == DARLING_MOUNTS_PATH || op == DARLING_MOUNTS_FD) {
        struct statfs one;
        if (out == NULL)
            return -EFAULT;
        long r = freebsd_raw_syscall(op == DARLING_MOUNTS_FD ? SYS_fstatfs : SYS_statfs,
            target, (long)&one, 0, 0, 0, 0);
        if (r < 0)
            return r;
        struct mldr_darwin_statfs64 entry;
        mldr_darwin_statfs(&one, &entry);
        return mldr_copyout(out, &entry, sizeof(entry)) == 0 ? 0 : -EFAULT;
    }
    if (op != DARLING_MOUNTS_ALL)
        return -EINVAL;
    if (out == NULL)
        return freebsd_raw_syscall(SYS_getfsstat, 0, 0, MNT_NOWAIT, 0, 0, 0);
    if (count <= 0)
        return 0;
    if (count > DARLING_MOUNTS_MAX)
        count = DARLING_MOUNTS_MAX;

    /* a struct statfs is over 2 KiB and this runs on the trap stack: take the table from the kernel directly */
    size_t bytes = (size_t)count * sizeof(struct statfs);
    long all = freebsd_raw_syscall(SYS_mmap, 0, (long)bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (all < 0)
        return all;
    long n = freebsd_raw_syscall(SYS_getfsstat, all, (long)bytes, MNT_NOWAIT, 0, 0, 0);
    long written = 0;
    for (long i = 0; i < n; i++) {
        struct mldr_darwin_statfs64 entry;

        mldr_darwin_statfs((const struct statfs *)all + i, &entry);
        if (mldr_copyout(out + i, &entry, sizeof(entry)) != 0) {
            written = -EFAULT;
            break;
        }
        written = i + 1;
    }
    freebsd_raw_syscall(SYS_munmap, all, (long)bytes, 0, 0, 0, 0);
    return written < 0 ? written : n;
}
/* END_MLDR_DARLING_MOUNTS */

/* START_MLDR_DARLING_IFLIST */
/*
 * The guest's interface list, sysctl {CTL_NET, PF_ROUTE, 0, family, NET_RT_IFLIST, ifindex}, which getifaddrs and
 * if_nametoindex read. Linux SIOCGIF* ioctls cannot give it: no IPv6 addresses, one call per field, no single
 * snapshot. A private prctl option takes the host's own list, with its real indexes and flags, and rewrites it in
 * Darwin's layout. A short buffer gets the whole records that fit and ENOMEM, as from XNU.
 */
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>

#define DARLING_PR_IFLIST      0x4449464c /* "DIFL", the guest library has the same value */
#define DARLING_PR_CANCEL      0x4443414e /* "DCAN", the guest library has the same value */
#define DARLING_AF_LINK        18
#define DARLING_AF_INET6       30
#define DARLING_RTM_VERSION    5
#define DARLING_RTM_NEWADDR    0xc
#define DARLING_RTM_IFINFO     0xe
#define DARLING_RTA_NETMASK    0x4
#define DARLING_RTA_IFP        0x10
#define DARLING_RTA_IFA        0x20
#define DARLING_RTA_BRD        0x80
#define DARLING_IFA_ROUTE      0x1
/* interface flags: the low 16 bits are the same, but for 0x20 (NOTRAILERS there, NEEDSEPOCH here) */
#define DARLING_IFF_SHARED     (0xffff & ~0x20)

struct mldr_darwin_if_data {
    uint8_t  ifi_type, ifi_typelen, ifi_physical, ifi_addrlen, ifi_hdrlen, ifi_recvquota, ifi_xmitquota, ifi_unused1;
    uint32_t ifi_mtu, ifi_metric, ifi_baudrate, ifi_ipackets, ifi_ierrors, ifi_opackets, ifi_oerrors;
    uint32_t ifi_collisions, ifi_ibytes, ifi_obytes, ifi_imcasts, ifi_omcasts, ifi_iqdrops, ifi_noproto;
    uint32_t ifi_recvtiming, ifi_xmittiming;
    int32_t  ifi_lastchange_sec, ifi_lastchange_usec;
    uint32_t ifi_unused2, ifi_hwassist, ifi_reserved1, ifi_reserved2;
};

struct mldr_darwin_if_msghdr {
    uint16_t ifm_msglen;
    uint8_t  ifm_version, ifm_type;
    int32_t  ifm_addrs, ifm_flags;
    uint16_t ifm_index;
    struct mldr_darwin_if_data ifm_data;
};
_Static_assert(sizeof(struct mldr_darwin_if_msghdr) == 112, "Darwin if_msghdr layout");

struct mldr_darwin_ifa_msghdr {
    uint16_t ifam_msglen;
    uint8_t  ifam_version, ifam_type;
    int32_t  ifam_addrs, ifam_flags;
    uint16_t ifam_index;
    int32_t  ifam_metric;
};
_Static_assert(sizeof(struct mldr_darwin_ifa_msghdr) == 20, "Darwin ifa_msghdr layout");

/* the largest record: an if_msghdr and a link address whose length is a byte */
#define MLDR_IFLIST_RECORD_MAX (sizeof(struct mldr_darwin_if_msghdr) + 256)

/* the sockaddr of kind which (RTAX_*) among those that follow a routing message header, or NULL */
static const struct sockaddr *
mldr_route_sockaddr(const char *p, int addrs, int which)
{
    if (!(addrs & (1 << which)))
        return NULL;
    for (int i = 0; i < which; i++)
        if (addrs & (1 << i))
            p += SA_SIZE((const struct sockaddr *)p);
    return (const struct sockaddr *)p;
}

/* One interface: the header and its link address (name and MAC). Returns the record's length. */
static size_t
mldr_darwin_ifinfo(const struct if_msghdrl *in, unsigned char *out)
{
    const struct sockaddr_dl *sdl = (const struct sockaddr_dl *)
        mldr_route_sockaddr((const char *)in + in->ifm_len, in->ifm_addrs, RTAX_IFP);
    const struct if_data *d = (const struct if_data *)((const char *)in + in->ifm_data_off);
    struct mldr_darwin_if_msghdr *ifm = (struct mldr_darwin_if_msghdr *)out;
    unsigned char *dl = out + sizeof(*ifm);
    size_t head = offsetof(struct sockaddr_dl, sdl_data), used = 0, len, total;

    if (sdl != NULL && sdl->sdl_len >= head) {
        used = (size_t)sdl->sdl_nlen + sdl->sdl_alen;
        if (used > sdl->sdl_len - head)
            used = sdl->sdl_len - head;
    }
    /* Darwin's sockaddr_dl is at least 20 bytes long, records are padded to 4 */
    len = head + used < 20 ? 20 : head + used;
    total = sizeof(*ifm) + ((len + 3) & ~(size_t)3);

    memset(out, 0, total);
    ifm->ifm_msglen = (uint16_t)total;
    ifm->ifm_version = DARLING_RTM_VERSION;
    ifm->ifm_type = DARLING_RTM_IFINFO;
    ifm->ifm_addrs = DARLING_RTA_IFP;
    ifm->ifm_flags = in->ifm_flags & DARLING_IFF_SHARED;
    ifm->ifm_index = in->ifm_index;

    ifm->ifm_data.ifi_type = d->ifi_type;
    ifm->ifm_data.ifi_physical = d->ifi_physical;
    ifm->ifm_data.ifi_addrlen = d->ifi_addrlen;
    ifm->ifm_data.ifi_hdrlen = d->ifi_hdrlen;
    ifm->ifm_data.ifi_mtu = d->ifi_mtu;
    ifm->ifm_data.ifi_metric = d->ifi_metric;
    ifm->ifm_data.ifi_baudrate = d->ifi_baudrate > UINT32_MAX ? UINT32_MAX : (uint32_t)d->ifi_baudrate;
    /* Darwin's counters here are 32 bits wide and wrap */
    ifm->ifm_data.ifi_ipackets = (uint32_t)d->ifi_ipackets;
    ifm->ifm_data.ifi_ierrors = (uint32_t)d->ifi_ierrors;
    ifm->ifm_data.ifi_opackets = (uint32_t)d->ifi_opackets;
    ifm->ifm_data.ifi_oerrors = (uint32_t)d->ifi_oerrors;
    ifm->ifm_data.ifi_collisions = (uint32_t)d->ifi_collisions;
    ifm->ifm_data.ifi_ibytes = (uint32_t)d->ifi_ibytes;
    ifm->ifm_data.ifi_obytes = (uint32_t)d->ifi_obytes;
    ifm->ifm_data.ifi_imcasts = (uint32_t)d->ifi_imcasts;
    ifm->ifm_data.ifi_omcasts = (uint32_t)d->ifi_omcasts;
    ifm->ifm_data.ifi_iqdrops = (uint32_t)d->ifi_iqdrops;
    ifm->ifm_data.ifi_noproto = (uint32_t)d->ifi_noproto;
    ifm->ifm_data.ifi_lastchange_sec = (int32_t)d->ifi_lastchange.tv_sec;
    ifm->ifm_data.ifi_lastchange_usec = (int32_t)d->ifi_lastchange.tv_usec;

    dl[0] = (unsigned char)len;
    dl[1] = DARLING_AF_LINK;
    memcpy(dl + 2, &in->ifm_index, sizeof(in->ifm_index));
    if (used != 0) {
        dl[4] = sdl->sdl_type;
        dl[5] = sdl->sdl_nlen;
        dl[6] = sdl->sdl_alen;
        memcpy(dl + head, sdl->sdl_data, used);
    }
    return total;
}

/* One IPv4 or IPv6 address of the interface listed before it. Returns the record's length, 0 for other families. */
static size_t
mldr_darwin_ifaddr(const struct ifa_msghdrl *in, unsigned char *out)
{
    /* in the order of their bits, which is the order they are read in */
    static const int which[3] = { RTAX_NETMASK, RTAX_IFA, RTAX_BRD };
    static const int bit[3] = { DARLING_RTA_NETMASK, DARLING_RTA_IFA, DARLING_RTA_BRD };
    struct mldr_darwin_ifa_msghdr *ifam = (struct mldr_darwin_ifa_msghdr *)out;
    const char *sas = (const char *)in + in->ifam_len;
    const struct sockaddr *addr = mldr_route_sockaddr(sas, in->ifam_addrs, RTAX_IFA);
    size_t salen, total = sizeof(*ifam);

    if (addr == NULL || (addr->sa_family != AF_INET && addr->sa_family != AF_INET6))
        return 0;
    salen = addr->sa_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
    memset(out, 0, sizeof(*ifam));
    for (int k = 0; k < 3; k++) {
        const struct sockaddr *sa = mldr_route_sockaddr(sas, in->ifam_addrs, which[k]);
        if (sa == NULL || (which[k] == RTAX_BRD && sa->sa_len == 0))
            continue;
        /* a mask may have its zeros cut off or no family: full size, the family of its address */
        memset(out + total, 0, salen);
        memcpy(out + total, sa, sa->sa_len < salen ? sa->sa_len : salen);
        out[total] = (unsigned char)salen;
        out[total + 1] = addr->sa_family == AF_INET6 ? DARLING_AF_INET6 : AF_INET;
        ifam->ifam_addrs |= bit[k];
        total += salen;
    }
    ifam->ifam_msglen = (uint16_t)total;
    ifam->ifam_version = DARLING_RTM_VERSION;
    ifam->ifam_type = DARLING_RTM_NEWADDR;
    ifam->ifam_flags = in->ifam_flags & DARLING_IFA_ROUTE;
    ifam->ifam_index = in->ifam_index;
    ifam->ifam_metric = in->ifam_metric;
    return total;
}

/* 0 and the list's length in *oldlen; with a buffer too short, the length of what was written and -ENOMEM. */
static long
mldr_darling_iflist(long family, long ifindex, char *old, size_t *oldlen)
{
    int mib[6] = { CTL_NET, PF_ROUTE, 0, family == DARLING_AF_INET6 ? AF_INET6 : (int)family,
        NET_RT_IFLISTL, (int)ifindex };
    union {
        unsigned char bytes[MLDR_IFLIST_RECORD_MAX];
        struct mldr_darwin_if_msghdr align;
    } record;
    size_t size = 0, mapped = 0, total = 0, copied = 0, capacity;
    long table = 0, r;

    if (oldlen == NULL)
        return old != NULL ? -EFAULT : 0;
    if (mldr_copyin(&capacity, oldlen, sizeof(capacity)) != 0)
        return -EFAULT;
    if (old == NULL)
        capacity = 0; /* a question about the size: the length may hold anything */

    /* the host's list goes into pages of its own: its size has no bound and this is the trap stack */
    for (int tries = 0; ; tries++) {
        r = freebsd_raw_syscall(SYS___sysctl, (long)mib, 6, 0, (long)&size, 0, 0);
        if (r < 0)
            return r;
        mapped = size + 4096; /* room for what is added in between */
        table = freebsd_raw_syscall(SYS_mmap, 0, (long)mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (table < 0)
            return table;
        size = mapped;
        r = freebsd_raw_syscall(SYS___sysctl, (long)mib, 6, table, (long)&size, 0, 0);
        if (r >= 0)
            break;
        freebsd_raw_syscall(SYS_munmap, table, (long)mapped, 0, 0, 0, 0);
        if (r != -ENOMEM || tries == 4)
            return r;
    }

    const char *p = (const char *)table, *end = p + size;
    while (p < end) {
        const struct if_msghdrl *m = (const struct if_msghdrl *)p;
        size_t n = 0;

        if (m->ifm_msglen == 0 || m->ifm_msglen > end - p)
            break;
        if (m->ifm_type == RTM_IFINFO)
            n = mldr_darwin_ifinfo(m, record.bytes);
        else if (m->ifm_type == RTM_NEWADDR)
            n = mldr_darwin_ifaddr((const struct ifa_msghdrl *)p, record.bytes);
        /* total only grows: after the first record that does not fit none is written */
        if (n != 0 && total + n <= capacity) {
            if (mldr_copyout(old + total, record.bytes, n) != 0) {
                freebsd_raw_syscall(SYS_munmap, table, (long)mapped, 0, 0, 0, 0);
                return -EFAULT;
            }
            copied = total + n;
        }
        total += n;
        p += m->ifm_msglen;
    }
    freebsd_raw_syscall(SYS_munmap, table, (long)mapped, 0, 0, 0, 0);

    {
        int over = (old != NULL && total > capacity);
        size_t cap_out = over ? copied : total;

        if (mldr_copyout(oldlen, &cap_out, sizeof(cap_out)) != 0)
            return -EFAULT;
        return over ? -ENOMEM : 0;
    }
}
/* END_MLDR_DARLING_IFLIST */

#include "darwin_ifioctl.h" /* interface ioctls under Darwin's numbers; needs DARLING_AF_INET6 */

/* START_MLDR_DARLING_PROC_INCLUDE */
#include "darling_procinfo.h" /* needs freebsd_raw_syscall */
/* END_MLDR_DARLING_PROC_INCLUDE */

static long
dispatch_linux_syscall_host_errno(unsigned int linux_nr,
                       long a1, long a2, long a3,
                       long a4, long a5, long a6,
                       mcontext_t *mc)
{
    switch (linux_nr) {

    case LINUX_SYS_read:
        /* START_TIMERFD_READ
         * A timerfd is a kqueue fd here (see timerfd_create), and the kernel answers read(2) on a kqueue with
         * EOPNOTSUPP: only then is the descriptor asked whether it is one, so ordinary reads cost nothing extra. */
        {
            long r = freebsd_raw_syscall(SYS_read, a1, a2, a3, 0, 0, 0);
            if (r == -EOPNOTSUPP && mldr_is_timerfd((int)a1))
                return mldr_timerfd_read((int)a1, (void *)a2, (size_t)a3);
            return r;
        }
        /* END_TIMERFD_READ */
    case LINUX_SYS_write:
        return freebsd_raw_syscall(SYS_write, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_open:
        /* openat below translated its flags; this one did not, though the two
         * take the same flag word. Any guest open() asking for O_CREAT got
         * O_ASYNC instead and failed with ENOENT, and one asking for O_APPEND
         * got O_TRUNC — losing the contents of a file it meant to extend. */
        return mldr_openat(AT_FDCWD, a1, a2, a3);
    case LINUX_SYS_close:
        return freebsd_raw_syscall(SYS_close, a1, 0, 0, 0, 0, 0);
    /* START_LINUX_CLOSE_RANGE */
    case LINUX_SYS_close_range:
        /* Only marking is offered: closing a whole range would take the loader's own sockets with it. */
        if ((unsigned int)a3 != LINUX_CLOSE_RANGE_CLOEXEC)
            return -EINVAL;
        return freebsd_raw_syscall(SYS_close_range, (unsigned int)a1, (unsigned int)a2, CLOSE_RANGE_CLOEXEC, 0, 0, 0);
    /* END_LINUX_CLOSE_RANGE */
    case LINUX_SYS_stat: {
        /* FreeBSD 15 dropped SYS_stat entirely (11-compat only, old ABI
         * struct); fstatat(AT_FDCWD, path, buf, 0) is the modern ino64
         * equivalent (mirrors the MACOS_SYS_fstat comment above). The
         * result then needs translate_native_stat_to_linux — see its
         * comment for why a raw buffer passthrough is wrong. */
        struct stat nst;
        long r = freebsd_raw_syscall(SYS_fstatat, AT_FDCWD, a1, (long)&nst, 0, 0, 0);
        if (r < 0) return r;
        return translate_native_stat_to_linux(&nst, (void *)a2);
    }
    case LINUX_SYS_fstat: {
        struct stat nst;
        long r = freebsd_raw_syscall(SYS_fstat, a1, (long)&nst, 0, 0, 0, 0);
        if (r < 0) return r;
        return translate_native_stat_to_linux(&nst, (void *)a2);
    }
    case LINUX_SYS_lstat: {
        /* Same as LINUX_SYS_stat but AT_SYMLINK_NOFOLLOW (don't follow the
         * final symlink component) — that's the only difference between
         * stat(2) and lstat(2). */
        struct stat nst;
        long r = freebsd_raw_syscall(SYS_fstatat, AT_FDCWD, a1, (long)&nst,
                                     AT_SYMLINK_NOFOLLOW, 0, 0);
        if (r < 0) return r;
        return translate_native_stat_to_linux(&nst, (void *)a2);
    }
    case LINUX_SYS_newfstatat: {
        /* newfstatat(dirfd, path, buf, flags) — modern glibc/musl route
         * stat/lstat/fstatat all through this one syscall. AT_FDCWD (-100)
         * happens to coincide between the two OSes, so dirfd passes
         * through as-is; AT_SYMLINK_NOFOLLOW/AT_EMPTY_PATH do NOT (Linux
         * 0x100/0x1000 vs FreeBSD 0x200/0x4000) and need bit translation. */
        long freebsd_flags = 0;
        if (a4 & 0x100)  freebsd_flags |= AT_SYMLINK_NOFOLLOW;
        if (a4 & 0x1000) freebsd_flags |= AT_EMPTY_PATH;
        struct stat nst;
        long r = freebsd_raw_syscall(SYS_fstatat, a1, a2, (long)&nst,
                                     freebsd_flags, 0, 0);
        if (r < 0) return r;
        return translate_native_stat_to_linux(&nst, (void *)a3);
    }
    case LINUX_SYS_lseek:
        return freebsd_raw_syscall(SYS_lseek, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_pread64:
        /* pread(fd, buf, count, offset) — identical signature on both OSes
         * (FreeBSD's amd64 ABI takes the 64-bit offset in a single register,
         * same as Linux). dyld reads the first 4K of every candidate dylib
         * through this call, so a missing case shows up as
         * "pread of first 4K failed: 78" (ENOSYS). */
        return freebsd_raw_syscall(SYS_pread, a1, a2, a3, a4, 0, 0);
    case LINUX_SYS_pwrite64:
        return freebsd_raw_syscall(SYS_pwrite, a1, a2, a3, a4, 0, 0);
    case LINUX_SYS_readlink:
        /* readlink(path, buf, bufsiz) — identical signature/semantics on
         * both OSes, except for the links of /proc/self. */
        return linux_readlinkat(AT_FDCWD, a1, a2, a3);
    case LINUX_SYS_clock_gettime: {
        /* clock_gettime(clockid, *tp) — struct timespec is the same layout
         * on both OSes; only the clockid VALUE needs translating, and it does
         * for every id 0..7 (mldr_clockid_linux_to_freebsd). Passing the raw
         * Linux value through sent 4/5/7 to FreeBSD's own
         * CLOCK_MONOTONIC/CLOCK_UPTIME/CLOCK_UPTIME_PRECISE and 6 to an
         * undefined id. Anything the translator has no counterpart for must
         * fail here instead of reaching the host under a FreeBSD number that
         * means yet another clock. */
        long clockid = mldr_clockid_linux_to_freebsd(a1);
        if (clockid < 0)
            return -EINVAL;
        long ret = freebsd_raw_syscall(SYS_clock_gettime, clockid, a2, 0, 0, 0, 0);
        if (ret == 0 && clockid == CLOCK_REALTIME) {
            struct timespec wall;

            if (mldr_copyin(&wall, (const void *)a2, sizeof(wall)) != 0)
                return -EFAULT;
            mldr_host_boottime_follow((int64_t)wall.tv_sec * 1000000 + wall.tv_nsec / 1000);
        }
        return ret;
    }
    case LINUX_SYS_gettimeofday: {
        /* gettimeofday(tv, tz) — struct timeval is the same layout on both
         * OSes, and the tz argument has been unused/ignored by both kernels
         * for decades (glibc/libc long ago hardcoded NULL for it) — pure
         * passthrough. Surfaced by real SQLite (#198): it timestamps its
         * B-tree/journal operations with this rather than clock_gettime. */
        long ret = freebsd_raw_syscall(SYS_gettimeofday, a1, a2, 0, 0, 0, 0);
        if (ret == 0 && a1 != 0) {
            struct timeval tv;

            if (mldr_copyin(&tv, (const void *)a1, sizeof(tv)) != 0)
                return -EFAULT;
            mldr_host_boottime_follow((int64_t)tv.tv_sec * 1000000 + tv.tv_usec);
        }
        return ret;
    }
    case LINUX_SYS_openat: {
        /* openat(dirfd, path, flags, mode) — dirfd's AT_FDCWD (-100)
         * coincides between the two OSes and access-mode bits (RDONLY/
         * WRONLY/RDWR) are identical; the rest of the flag bits are NOT
         * (see LINUX_O_* above) and must be translated explicitly. */
        return mldr_openat(a1, a2, a3, a4);
    }
    case LINUX_SYS_mmap: {
        /* Linux mmap(addr,len,prot,flags,fd,off) — same arg layout as
         * FreeBSD, and MAP_SHARED(0x1)/MAP_PRIVATE(0x2)/MAP_FIXED(0x10) DO
         * coincide — but MAP_ANONYMOUS very much does NOT (Linux 0x20 vs
         * FreeBSD MAP_ANON 0x1000). Confirmed live on 185 (#198): dyld's
         * own allocator (_simple_salloc) mmaps anonymous+private memory;
         * passing Linux's raw flags through left FreeBSD's ANON bit unset,
         * so it tried to map fd=-1 as a real file-backed mapping, failed,
         * and _simple_salloc silently returned NULL — surfacing many calls
         * later as dyld's generic "mkstringf, out of memory error". */
        long freebsd_flags = bsdos_mmap_flags_guest_to_host(a4);
#ifdef MAP_32BIT
        /* 0x40 is the guest's MAP_32BIT. The host's window is the low 2 GB, inside the 4 GB asked for. */
        if (a4 & 0x40)
            freebsd_flags |= MAP_32BIT;
#endif
        /* Darwin ignores fd under MAP_ANON; FreeBSD rejects a non-(-1) fd
         * with EINVAL, so anonymous mappings forward fd=-1. */
        /* Snapshot what is handed to the host: the syscall wrapper leaves
         * r8-r10 as plain inputs and the host kernel does not preserve them,
         * so a copy the compiler keeps in one of those registers reads back
         * as 0 after the call. */
        volatile long host_flags = freebsd_flags;
        volatile long host_fd = (a4 & 0x20) ? -1 : a5;
        long mr = freebsd_raw_syscall(SYS_mmap, a1, a2, a3, host_flags,
                                      host_fd, a6);
        mldr_mmap_log("mmap-linux-len-prot", a2, a3, a4, a5, host_flags,
                      host_fd, mr);
#if defined(__x86_64__)
        /*
         * Patch raw-syscall trampolines in every executable image dyld maps,
         * not just in dyld itself.
         *
         * mldr can only patch the dylinker it loads by hand (see loader.c);
         * libSystem.B.dylib and everything under it are mapped later, by dyld,
         * and Darling's statically-linked libsystem_kernel inside them carries
         * the same raw `syscall` thunks. Left unpatched they run FreeBSD
         * syscalls under Linux numbers — verified live via ktrace: Linux
         * open(2) executed FreeBSD fork(2), after which the parent _exit()ed
         * with the child's pid as its status.
         *
         * Every file-backed executable mapping goes through here, so this is
         * the one chokepoint that covers all of them.
         */
        if (mr >= 0 && (int)a5 >= 0) {
            bool executable = (a3 & PROT_EXEC) != 0;

            mldr_register_image_mapping((void *)mr, (size_t)a2, (int)a5, executable, NULL);
            if (executable) {
                const char *iname = NULL;
                for (int _i = _mldr_image_count - 1; _i >= 0; _i--) {
                    if (_mldr_images[_i].base == (uintptr_t)mr) {
                        iname = _mldr_images[_i].name;
                        break;
                    }
                }
                mldr_patch_linux_raw_syscalls((void *)mr, (size_t)a2, iname);
            }
        }
#endif
        return mr;
    }
    case LINUX_SYS_msync:
        /* Linux MS_SYNC is 4 where the host's is 0 (its 4 is undefined): translate or every sync request
         * is refused. Reached by the server-initiated msync (vm_msync) and by the guest's own msync(2). */
        return freebsd_raw_syscall(SYS_msync, a1, a2, bsdos_msync_flags_guest_to_host(a3), 0, 0, 0);
    case LINUX_SYS_mprotect:
        return freebsd_raw_syscall(SYS_mprotect, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_munmap:
        return freebsd_raw_syscall(SYS_munmap, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_ioctl: {
        /* Linux's SIOCGIF* numbers, which guest libraries built before
         * DARLING_PR_IFLIST use for their interface list, are translated to the
         * host's ifreq ioctls (see linux_ifioctl.h). Darwin's own interface
         * ioctls arrive under Darwin's numbers: the ones the host would answer
         * differently are in darwin_ifioctl.h. linux_fd_ioctl has the rest. */
        long answered;
        if (lif_is_linux_if_ioctl((unsigned long)a2))
            return linux_if_ioctl(a1, (unsigned long)a2, a3);
        if (mldr_darwin_if_ioctl(a1, (uint32_t)a2, a3, &answered))
            return answered;
        return linux_fd_ioctl(a1, (unsigned long)a2, a3);
    }
    case LINUX_SYS_access:
        return freebsd_raw_syscall(SYS_access, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_dup:
        return freebsd_raw_syscall(SYS_dup, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_dup2:
        return freebsd_raw_syscall(SYS_dup2, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_getpid:
        return freebsd_raw_syscall(SYS_getpid, 0, 0, 0, 0, 0, 0);
    case LINUX_SYS_getppid:
        if (g_mldr_guest_ppid > 0)
            return (long)g_mldr_guest_ppid;
        return freebsd_raw_syscall(SYS_getppid, 0, 0, 0, 0, 0, 0);
    case LINUX_SYS_setsid: /* no arguments, same semantics and EPERM on both sides */
        return freebsd_raw_syscall(SYS_setsid, 0, 0, 0, 0, 0, 0);
    case LINUX_SYS_getxattr: /* path is a host path: vchroot-expanded by the guest */
        return linux_getxattr(a1, a2, a3, a4);
    case LINUX_SYS_setxattr:
        return linux_setxattr(a1, a2, a3, a4, a5);
    case LINUX_SYS_execve: /* path (already a host path: vchroot-expanded by the guest, or mldr itself), argv, envp: same layout and errno values on both sides; a4 is the guest's own, not Linux: the signals it ignores */
        return mldr_sigaction_execve((const char *)a1, (char *const *)a2, (char *const *)a3, (uint32_t)a4);
    case LINUX_SYS_sendmsg: {
        struct msghdr host_msg, *mh = &host_msg;
        struct sockaddr_storage host_name;
        struct mldr_linux_msghdr gh;
        /* 4096 covers the largest permitted SCM_RIGHTS message (Linux SCM_MAX_FD
         * = 253 descriptors: CMSG_SPACE(253 * 4) = 1028 bytes) and is far below
         * SIGSYS_ALTSTACK_SIZE = 128 KiB of trap stack. */
        unsigned char ctl[4096];
        size_t ctllen = 0;

        if (mldr_copyin(&gh, (const void *)a2, sizeof(gh)) != 0)
            return -EFAULT;
        mldr_msghdr_to_host(&gh, mh);
        if (mh->msg_name != NULL && mh->msg_namelen != 0) {
            long nl = mldr_sockaddr_linux_to_freebsd(mh->msg_name, mh->msg_namelen, &host_name);
            if (nl < 0)
                return nl;
            if (nl != 0) {
                mh->msg_name = &host_name;
                mh->msg_namelen = (socklen_t)nl;
            }
        } else {
            /* Linux takes an address of no length for no address */
            mh->msg_name = NULL;
            mh->msg_namelen = 0;
        }

        if (mldr_trap_log_enabled && mh->msg_iov != NULL && mh->msg_iovlen >= 1) {
            struct iovec iov;
            int hd[3];

            if (mldr_copyin(&iov, mh->msg_iov, sizeof(iov)) != 0)
                return -EFAULT;
            if (iov.iov_len >= 16) {
                /* RPC diagnostic: the 16-byte header of a darlingserver call is
                 * {callnum, pid, tid, arch}; print which call this is. */
                if (mldr_copyin(hd, iov.iov_base, sizeof(hd)) != 0)
                    return -EFAULT;
                {
                    struct mldr_tlb t; t.n = 0;
                    mldr_tlb_s(&t, "[traplog] sendmsg fd="); mldr_tlb_d(&t, (long)a1);
                    mldr_tlb_s(&t, " callnum="); mldr_tlb_d(&t, hd[0]);
                    mldr_tlb_s(&t, " pid="); mldr_tlb_d(&t, hd[1]);
                    mldr_tlb_s(&t, " tid="); mldr_tlb_d(&t, hd[2]);
                    mldr_tlb_s(&t, " len="); mldr_tlb_d(&t, (long)iov.iov_len);
                    mldr_tlb_emit(&t);
                }
                if (hd[0] == 4 && iov.iov_len >= 32) {
                    /* kprintf: show the text (step 57) */
                    uint64_t kb[2] = { 0, 0 };
                    uint64_t kw = 0;

                    if (mldr_copyin(kb, (const char *)iov.iov_base + 16, sizeof(kb)) == 0 &&
                        mldr_dump_read_guarded((uintptr_t)kb[0], &kw)) {
                        int kl = kb[1] > 100 ? 100 : (int)kb[1];
                        struct mldr_tlb t; t.n = 0;
                        mldr_tlb_s(&t, "[traplog] kprintf-text tid="); mldr_tlb_d(&t, hd[2]);
                        mldr_tlb_s(&t, " \"");
                        mldr_tlb_mem(&t, (const char *)kb[0], kl);
                        mldr_tlb_s(&t, "\"");
                        mldr_tlb_emit(&t);
                    }
                }
            }
        }
        if (mh->msg_control != NULL && mh->msg_controllen > 0) {
            ctllen = (size_t)mh->msg_controllen;
            if (ctllen > sizeof(ctl))
                return -ENOBUFS;
            if (mldr_copyin(ctl, mh->msg_control, ctllen) != 0)
                return -EFAULT;
            mldr_cmsg_convert(ctl, ctllen, 1);
            mh->msg_control = ctl;
            mh->msg_controllen = (socklen_t)ctllen;
        }
        return freebsd_raw_syscall(SYS_sendmsg, a1, (long)mh,
            mldr_linux_msg_flags_to_bsd((int)a3), 0, 0, 0);
    }
    case LINUX_SYS_recvmsg: {
        struct mldr_linux_msghdr gh;
        struct msghdr host_msg, *mh = &host_msg;
        union mldr_host_sockaddr host_name;

        if (mldr_copyin(&gh, (const void *)a2, sizeof(gh)) != 0)
            return -EFAULT;
        /* the address is received into our own buffer and converted: the host layout differs */
        if (gh.msg_name != NULL && (int)gh.msg_namelen < 0)
            return -EINVAL;
        mldr_msghdr_to_host(&gh, mh);
        mh->msg_name = NULL;
        mh->msg_namelen = 0;
        if (gh.msg_name != NULL) {
            memset(&host_name, 0, sizeof(host_name));
            mh->msg_name = &host_name;
            mh->msg_namelen = sizeof(host_name.ss);
        }

        /* The kernel truncates ancillary data to the buffer it is given, and the
         * server's message carries a credentials cmsg ahead of the SCM_RIGHTS one;
         * a buffer sized for one descriptor (what the guest passes) then loses the
         * descriptor. Receive into a larger buffer, keep what the guest has a name
         * for, copy back. */
        void *orig_ctl = mh->msg_control;
        socklen_t orig_ctllen = mh->msg_controllen;
        unsigned char big_ctl[512];
        int ctrunc = 0;
        if (orig_ctl != NULL && orig_ctllen > 0) {
            mh->msg_control = big_ctl;
            mh->msg_controllen = sizeof(big_ctl);
        } else {
            mh->msg_control = NULL;
            mh->msg_controllen = 0;
        }
        if (mldr_trap_log_enabled) {
            struct mldr_tlb t; t.n = 0;
            mldr_tlb_s(&t, "[traplog] recvmsg-enter fd="); mldr_tlb_d(&t, (long)a1);
            mldr_tlb_emit(&t);
        }
        /* Linux DONTWAIT 0x40 is the host's WAITALL: passed on as it came, a receive that must not block waited for data */
        long r = freebsd_raw_syscall(SYS_recvmsg, a1, (long)mh,
            mldr_linux_msg_flags_to_bsd((int)a3), 0, 0, 0);
        if (mldr_trap_log_enabled) {
            if (r >= 8 && mh->msg_iov != NULL && mh->msg_iovlen >= 1) {
                struct iovec iov;
                int hd[2] = { 0, 0 };

                if (mldr_copyin(&iov, mh->msg_iov, sizeof(iov)) == 0)
                    mldr_copyin(hd, iov.iov_base, sizeof(hd));
                struct mldr_tlb t; t.n = 0;
                mldr_tlb_s(&t, "[traplog] recvmsg-leave fd="); mldr_tlb_d(&t, (long)a1);
                mldr_tlb_s(&t, " ret="); mldr_tlb_d(&t, r);
                mldr_tlb_s(&t, " replynum="); mldr_tlb_d(&t, hd[0]);
                mldr_tlb_s(&t, " code="); mldr_tlb_d(&t, hd[1]);
                mldr_tlb_emit(&t);
            } else {
                struct mldr_tlb t; t.n = 0;
                mldr_tlb_s(&t, "[traplog] recvmsg-leave fd="); mldr_tlb_d(&t, (long)a1);
                mldr_tlb_s(&t, " ret="); mldr_tlb_d(&t, r);
                mldr_tlb_emit(&t);
            }
        }

        if (orig_ctl != NULL && orig_ctllen > 0) {
            size_t outlen = 0;
            if (r >= 0) {
                /* keep SCM_RIGHTS and the messages of mldr_cmsg_types, which a socket option
                 * asked for (Linux would not deliver credentials without SO_PASSCRED, and
                 * the guest client reads the FIRST cmsg and insists it is SCM_RIGHTS),
                 * compacting in place */
                unsigned char *c = big_ctl;
                size_t total = mh->msg_controllen, off = 0;
                while (off + 12 <= total) {
                    unsigned char *h = c + off;
                    uint32_t len = *(uint32_t *)h;
                    int level = *(int *)(h + 4), type = *(int *)(h + 8);
                    if (len < 12 || off + len > total)
                        break;
                    size_t step = (len + 7) & ~(size_t)7;
                    if ((level == SOL_SOCKET && type == SCM_RIGHTS) || mldr_cmsg_type(level, type, 0) >= 0) {
                        if (outlen != off)
                            memmove(c + outlen, h, len);
                        outlen += step;
                    }
                    off += step;
                }
                if (outlen > total)
                    outlen = total;
                mldr_cmsg_convert(big_ctl, outlen, 0);
                if (outlen > orig_ctllen) {
                    /* like Linux (scm_detach_fds, put_cmsg): deliver what fits, close the
                     * descriptors that do not so they do not leak, and say MSG_CTRUNC */
                    size_t o = 0, kept = 0;
                    while (o + 16 <= outlen) {
                        uint64_t l = *(uint64_t *)(big_ctl + o);
                        if (l < 16 || o + l > outlen)
                            break;
                        size_t room = orig_ctllen > o ? orig_ctllen - o : 0;
                        size_t len = l;
                        if (l > room) {
                            len = room >= 16 ? room : 0;
                            ctrunc = 1;
                            if (mldr_cmsg_carries_rights(big_ctl + o)) {
                                size_t fds = (l - 16) / sizeof(int);
                                size_t fit = len ? (len - 16) / sizeof(int) : 0;
                                for (size_t k = fit; k < fds; k++)
                                    freebsd_raw_syscall(SYS_close,
                                        *(int *)(big_ctl + o + 16 + k * sizeof(int)), 0, 0, 0, 0, 0);
                                len = fit ? 16 + fit * sizeof(int) : 0;
                            }
                        }
                        if (len) {
                            *(uint64_t *)(big_ctl + o) = len;
                            kept = o + ((len + 7) & ~(size_t)7);
                            if (kept > orig_ctllen)
                                kept = orig_ctllen;
                        }
                        o += (l + 7) & ~(size_t)7;
                    }
                    outlen = kept;
                }
                if (mldr_copyout(orig_ctl, big_ctl, outlen) != 0) {
                    /* The descriptors were received from the peer but are not delivered; close
                     * them, as linux_accept closes the accepted fd when its address copy fails. */
                    size_t co = 0;
                    while (co + 16 <= outlen) {
                        uint64_t clen = *(uint64_t *)(big_ctl + co);
                        if (clen < 16 || co + clen > outlen)
                            break;
                        size_t nfds = mldr_cmsg_carries_rights(big_ctl + co) ? (clen - 16) / sizeof(int) : 0;
                        for (size_t k = 0; k < nfds; k++)
                            freebsd_raw_syscall(SYS_close,
                                *(int *)(big_ctl + co + 16 + k * sizeof(int)),
                                0, 0, 0, 0, 0);
                        co += (clen + 7) & ~(size_t)7;
                    }
                    return -EFAULT;
                }
                mh->msg_controllen = (socklen_t)outlen;
                if (mldr_trap_log_enabled && outlen >= 20) {
                    TRAPLOG("[traplog] recvmsg-cmsg controllen=%zu len=%llu level=%d type=%d fd0=%d\n",
                            outlen, (unsigned long long)*(const uint64_t *)big_ctl,
                            *(const int *)(big_ctl + 8), *(const int *)(big_ctl + 12),
                            *(const int *)(big_ctl + 16));
                }
            }
        }
        /* A failed receive (EINTR above all) leaves the msghdr as the caller built it, as on Linux.
         * Writing 0 here made the caller's retry pass a zero-length control buffer, and the kernel
         * then dropped the SCM_RIGHTS descriptor of the next message. */
        if (r >= 0) {
            /* msg_flags: FreeBSD MSG_* values differ from Linux's (EOR 0x8/0x80, TRUNC 0x10/0x20,
             * CTRUNC 0x20/0x08), and the guest tests the Linux ones */
            int nf = mh->msg_flags, lf = nf & 0x7;
            if (nf & 0x8)  lf |= 0x80;
            if (nf & 0x10) lf |= 0x20;
            if (nf & 0x20) lf |= 0x08;
            if (ctrunc)    lf |= 0x08;
            gh.msg_flags = lf;
            gh.msg_controllen = (orig_ctl != NULL && orig_ctllen > 0) ? mh->msg_controllen : 0;
            if (gh.msg_name != NULL) {
                int name_len = (int)gh.msg_namelen;

                if (mldr_sockaddr_to_guest(&host_name, mh->msg_namelen, gh.msg_name, &name_len) != 0)
                    return -EFAULT;
                gh.msg_namelen = (uint32_t)name_len;
            }
            if (mldr_copyout((void *)a2, &gh, sizeof(gh)) != 0)
                return -EFAULT;
        }

        return r;
    }
    case LINUX_SYS_poll:
        /* poll(fds, nfds, timeout) — same argument shape on both sides.
         * The guest's poll(395) lands in the overlay's sys_pselect_nocancel
         * which forwards here; a run showed exactly two "unhandled Linux
         * syscall 7" lines — the probe's main and spawned poll legs. */
        return freebsd_raw_syscall(SYS_poll, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_socket: {
        /* AF_UNIX/AF_INET share numeric values (1/2) but AF_INET6 does NOT
         * (Linux 10, FreeBSD 28). Type-flag bits also differ: Linux
         * SOCK_NONBLOCK=0x800/SOCK_CLOEXEC=0x80000 vs FreeBSD
         * SOCK_NONBLOCK=0x20000000/SOCK_CLOEXEC=0x10000000. Translate known
         * families and the two flag bits; unknown families pass through. */
        /* START_SOCKET_TRANSLATE */
        long dom = mldr_socket_domain_linux_to_freebsd(a1);
        long bsd_dom = (dom < 0) ? a1 : dom;
        long bsd_type = mldr_socket_type_linux_to_freebsd(a2);
        return mldr_socket_with_xnu_defaults(bsd_dom, bsd_type, a3);
        /* END_SOCKET_TRANSLATE */
    }
    case LINUX_SYS_shutdown:
        /* shutdown(fd, how): SHUT_RD/SHUT_WR/SHUT_RDWR are 0/1/2 on both
         * Linux and FreeBSD, plain passthrough. Crashpad's child-port
         * handshake shuts down the read side of its socketpair end and
         * CHECKs the result. */
        return freebsd_raw_syscall(SYS_shutdown, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_setsockopt:
        return linux_setsockopt(a1, a2, a3, a4, a5);
    case LINUX_SYS_getsockopt:
        /* libkqueue (built with the Linux socket constants) asks every socket it registers for
         * SO_ACCEPTCONN; without it kevent() fails on the socket */
        return linux_getsockopt(a1, a2, a3, a4, a5);
    case LINUX_SYS_epoll_create:
    case LINUX_SYS_epoll_create1:
        /* FreeBSD has no epoll — kqueue is the native readiness-notification
         * primitive, and the epoll fd is a kqueue fd throughout (see
         * epoll_ctl and epoll_wait below). epoll_create's size hint is
         * dropped, kqueue sizes itself; EPOLL_CLOEXEC (0x80000) is the only
         * flag epoll_create1 has. */
        if (linux_nr == LINUX_SYS_epoll_create1) {
            if ((a1 & ~0x80000L) != 0)
                return -EINVAL;
            return freebsd_raw_syscall(SYS_kqueuex, a1 != 0 ? KQUEUE_CLOEXEC : 0, 0, 0, 0, 0, 0);
        }
        return freebsd_raw_syscall(SYS_kqueue, 0, 0, 0, 0, 0, 0);
    case LINUX_SYS_epoll_ctl: {
        /* Translate onto the kqueue fd LINUX_SYS_epoll_create1 handed back
         * above. EPOLLIN, EPOLLOUT and EPOLLRDHUP are translated (the
         * readiness bits this codebase's socket/notification setup
         * registers); EPOLLRDHUP is registered as EVFILT_READ interest and
         * marked on the knote so epoll_wait can surface a half-close as
         * EPOLLRDHUP. EPOLLET becomes EV_CLEAR and EPOLLONESHOT becomes
         * EV_DISPATCH on the filter. Other bits are silently dropped rather
         * than rejected, matching this file's general stance of covering the
         * calls actually seen in practice over a from-scratch semantic
         * redesign.
         *
         * ADD and MOD both delete the two filters and add the requested ones:
         * the set is replaced, EV_CLEAR and EV_DISPATCH follow the new mask
         * (EV_ADD on an existing knote never updates them, kqueue_register
         * keeps kn_flags) and a one-shot registration is re-armed. */
        struct linux_epoll_event {
            uint32_t events;
            uint64_t data;
        } __attribute__((packed));

        int epfd = (int)a1;
        int op = (int)a2;
        int fd = (int)a3;
        struct linux_epoll_event ev;

        if (op == (int)mldr_epoll_op_bit("LINUX_EPOLL_CTL_DEL"))
            return mldr_epoll_drop(epfd, fd);

        if (a4 == 0)
            return -EFAULT;
        if (mldr_copyin(&ev, (const void *)a4, sizeof(ev)) != 0)
            return -EFAULT;

        uint32_t want = ev.events & mldr_epoll_bits();
        int extra = (int)mldr_epoll_extra(want);
        uint32_t marks = (want & mldr_epoll_bit("LINUX_EPOLLRDHUP")) ? MLDR_EPOLL_RDHUP : 0;
        long r = 0;

        mldr_epoll_drop(epfd, fd);
        if (mldr_epoll_filter_set(want, "EVFILT_READ"))
            r = mldr_epoll_add(epfd, fd, EVFILT_READ, extra, ev.data, marks);
        if (r >= 0 && mldr_epoll_filter_set(want, "EVFILT_WRITE")) {
            r = mldr_epoll_add(epfd, fd, EVFILT_WRITE, extra, ev.data, marks);
            if (r == -EPIPE) {
                /* Write end of a pipe whose reader is gone: FreeBSD refuses
                 * EVFILT_WRITE with EPIPE, Linux registers it and reports
                 * EPOLLOUT|EPOLLERR at once (crashpad's child_port_handshake
                 * watches the pipe this way; the refusal became a guest kevent
                 * EBADF). EVFILT_READ on that end fires at once with EV_EOF;
                 * epoll_wait reports it as EPOLLOUT|EPOLLERR. */
                mldr_epoll_drop(epfd, fd);
                r = mldr_epoll_add(epfd, fd, EVFILT_READ, 0, ev.data, MLDR_EPOLL_DEADPIPE);
            }
        }
        if (r < 0) {
            mldr_epoll_drop(epfd, fd);
            return r;
        }
        return 0;
    }
    case LINUX_SYS_epoll_wait: {
        /*
         * The missing half of the epoll-over-kqueue shim: epoll_create and
         * epoll_ctl were translated but the actual wait was not, so callers
         * registered their interest and then got ENOSYS forever. libdispatch
         * spins on this — `defaults` produced an unbroken stream of
         * "unhandled Linux syscall 232" once it got as far as its event loop.
         *
         * The epoll fd IS the kqueue fd (see epoll_create above), so this is
         * a plain kevent() with no changelist, plus a translation of the
         * returned events back into Linux's layout.
         */
        struct linux_epoll_event {
            uint32_t events;
            uint64_t data;
        } __attribute__((packed));
        const uint32_t lin_in    = mldr_epoll_bit("LINUX_EPOLLIN");
        const uint32_t lin_out   = mldr_epoll_bit("LINUX_EPOLLOUT");
        const uint32_t lin_rdhup = mldr_epoll_bit("LINUX_EPOLLRDHUP");
        const uint32_t lin_err   = mldr_epoll_dst("EV_ERROR");
        const uint32_t lin_hup   = mldr_epoll_dst("EV_EOF");

        int epfd = (int)a1;
        void *out = (void *)a2;
        int maxevents = (int)a3;
        int timeout_ms = (int)a4;

        if (out == NULL)
            return -EFAULT;
        if (maxevents <= 0)
            return -EINVAL;

        /* Bounded so the changelist stays on the stack — this runs in the
         * SIGILL handler. Returning fewer events than maxevents is explicitly
         * allowed by epoll_wait's contract (the rest are reported on the next
         * call), so this caps the batch, not the results. */
        struct kevent kev[64];
        if (maxevents > (int)(sizeof(kev) / sizeof(kev[0])))
            maxevents = (int)(sizeof(kev) / sizeof(kev[0]));

        /* Linux: negative timeout blocks indefinitely, 0 returns immediately.
         * kevent expresses "block indefinitely" as a NULL timespec. */
        struct timespec ts;
        struct timespec *tsp = NULL;
        if (timeout_ms >= 0) {
            ts.tv_sec  = timeout_ms / 1000;
            ts.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
            tsp = &ts;
        }

        long n = freebsd_raw_syscall(SYS_kevent, epfd, 0, 0,
                                     (long)kev, maxevents, (long)tsp);
        if (n < 0)
            return n;

        /*
         * MLDR_LOG_EPOLL exists because the guest's own logging cannot be used
         * to debug this: libkqueue's KQUEUE_DEBUG output travels to the host
         * through darlingserver's Kprintf RPC, and two of those from one thread
         * trip Thread::setPendingCall's "pending call overwritten while active"
         * throw, killing darlingserver before the thing under investigation
         * happens. Logging from this side has no such feedback loop.
         */
        static int log_epoll = -1;
        if (log_epoll < 0)
            log_epoll = darling_env_switch("MLDR_LOG_EPOLL");
        if (log_epoll) {
            TRAPLOG("[darling-mldr] epoll_wait(kq=%d) -> %ld event(s)\n",
                    epfd, n);
            for (long i = 0; i < n; i++) {
                TRAPLOG(
                    "    ident=%ld filter=%d flags=0x%x fflags=0x%x"
                    " data=%ld udata=%p\n",
                    (long)kev[i].ident, (int)kev[i].filter,
                    (unsigned)kev[i].flags, (unsigned)kev[i].fflags,
                    (long)kev[i].data, kev[i].udata);
            }
        }

        for (long i = 0; i < n; i++) {
            uint32_t events = 0;

            if (kev[i].filter == EVFILT_READ && (kev[i].ext[2] & MLDR_EPOLL_DEADPIPE))
                events |= lin_out | lin_err;
            else if (kev[i].filter == EVFILT_READ)
                events |= lin_in;
            else if (kev[i].filter == EVFILT_WRITE)
                events |= lin_out;

            /* EV_EOF is a state flag on a live event, not an error; EV_ERROR
             * carries the failure in kev.data. Both have direct epoll
             * counterparts that callers already handle. EV_EOF on the read
             * filter also means the peer closed its write half: a caller that
             * registered EPOLLRDHUP expects that bit, Linux reports EPOLLHUP
             * only for the fully-closed case. */
            if (kev[i].flags & EV_EOF) {
                events |= lin_hup;
                if (kev[i].filter == EVFILT_READ && (kev[i].ext[2] & MLDR_EPOLL_RDHUP))
                    events |= lin_rdhup;
                /* A socket error, a refused connect among them, is the fflags of this event. Linux reports EPOLLERR;
                 * the errno goes along because reading SO_ERROR here would take it from the caller. */
                if (kev[i].fflags != 0)
                    events |= lin_err | (uint32_t)(bsdos_errno_host_to_guest((int)kev[i].fflags) & 0xff)
                                            << MLDR_EPOLL_SOERROR_SHIFT;
            }
            if (kev[i].flags & EV_ERROR)
                events |= lin_err;

            struct linux_epoll_event e = {
                .events = events,
                .data = (uint64_t)(uintptr_t)kev[i].udata
            };

            if (mldr_copyout((char *)out + i * sizeof(e), &e, sizeof(e)) != 0)
                return -EFAULT;
        }

        return n;
    }
    case LINUX_SYS_fsync:
        return freebsd_raw_syscall(SYS_fsync, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_fdatasync:
        /* FreeBSD has fdatasync(2) proper, so this is not the usual
         * "fall back to fsync" approximation. */
        return freebsd_raw_syscall(SYS_fdatasync, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_ftruncate:
        /* ftruncate(fd, length) — same call, same order, same width on both
         * OSes. Without this case a guest's ftruncate fell through to the
         * ENOSYS arm, which a window probe reads as "shm pool allocation
         * failed: Invalid argument" — a shm problem that is really a missing
         * line in this list. 76 is unused on x86_64, so 75 and 77 are
         * neighbours here. */
        return freebsd_raw_syscall(SYS_ftruncate, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_mkdirat:
        /* Same call on both, same argument order, and the mode bits for the
         * permission half coincide — `defaults` needs this to create its
         * preferences directory. */
        return freebsd_raw_syscall(SYS_mkdirat, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_pipe:
        /* pipe(int fds[2]): FreeBSD's pipe2 with no flags fills the array the
         * way Linux's pipe does (the native pipe syscall returns the two
         * descriptors in registers instead). */
        return freebsd_raw_syscall(SYS_pipe2, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_pipe2: {
        /* pipe2(fds, flags): O_NONBLOCK (Linux 0x800, FreeBSD 0x4) and
         * O_CLOEXEC (Linux 0x80000, FreeBSD 0x100000) differ. */
        long freebsd_flags = 0;
        if (a2 & 0x800)   freebsd_flags |= O_NONBLOCK;
        if (a2 & 0x80000) freebsd_flags |= O_CLOEXEC;
        return freebsd_raw_syscall(SYS_pipe2, a1, freebsd_flags, 0, 0, 0, 0);
    }
    case LINUX_SYS_readlinkat:
        /* readlinkat(dirfd, path, buf, bufsiz): no flags, AT_FDCWD is -100
         * on both OSes. Chromium's ProcessSingleton and base::realpath need it. */
        return linux_readlinkat(a1, a2, a3, a4);
    case LINUX_SYS_symlinkat:
        /* symlinkat(target, newdirfd, linkpath): same order and meaning. */
        return freebsd_raw_syscall(SYS_symlinkat, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_renameat:
        /* renameat(olddirfd, old, newdirfd, new): same order, no flags. */
        return freebsd_raw_syscall(SYS_renameat, a1, a2, a3, a4, 0, 0);
    case LINUX_SYS_flock:
        /* flock(fd, op): LOCK_SH/EX/NB/UN are 1/2/4/8 on both OSes. */
        return freebsd_raw_syscall(SYS_flock, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_unlinkat: {
        /* unlinkat(dirfd, path, flags): only AT_REMOVEDIR is defined, and its
         * value differs (Linux 0x200, FreeBSD 0x800). */
        long freebsd_flags = (a3 & 0x200) ? AT_REMOVEDIR : 0;
        return freebsd_raw_syscall(SYS_unlinkat, a1, a2, freebsd_flags, 0, 0, 0);
    }
    case LINUX_SYS_fchmodat: {
        /* The AT_* flag values do NOT coincide: Linux AT_SYMLINK_NOFOLLOW is
         * 0x100 (which is FreeBSD's AT_EACCESS) and FreeBSD's is 0x200 — the
         * same mismatch already handled for newfstatat and faccessat. Passing
         * the flags through would silently mean something else. */
        long freebsd_flags = 0;
        if (a4 & 0x100)
            freebsd_flags |= AT_SYMLINK_NOFOLLOW;
        return freebsd_raw_syscall(SYS_fchmodat, a1, a2, a3, freebsd_flags, 0, 0);
    }
    case LINUX_SYS_fchownat: {
        /* the AT_* values differ, see LINUX_SYS_fchmodat */
        long freebsd_flags = 0;
        if (a5 & 0x100)  freebsd_flags |= AT_SYMLINK_NOFOLLOW;
        if (a5 & 0x1000) freebsd_flags |= AT_EMPTY_PATH;
        return freebsd_raw_syscall(SYS_fchownat, a1, a2, a3, a4, freebsd_flags, 0);
    }
    case LINUX_SYS_statfs:
    case LINUX_SYS_fstatfs: {
        /*
         * Both OSes have the call, but the structures share neither layout nor
         * field widths (Linux: long-sized counters, f_namelen/f_frsize;
         * FreeBSD: explicitly-sized 64-bit counters plus mount metadata), so
         * this has to be copied field by field rather than passed through —
         * the same reasoning as the stat translation above.
         */
        struct linux_statfs {
            int64_t  f_type;
            int64_t  f_bsize;
            uint64_t f_blocks;
            uint64_t f_bfree;
            uint64_t f_bavail;
            uint64_t f_files;
            uint64_t f_ffree;
            int32_t  f_fsid[2];
            int64_t  f_namelen;
            int64_t  f_frsize;
            int64_t  f_flags;
            int64_t  f_spare[4];
        };

        void *out = (void *)a2;
        struct linux_statfs ls;
        if (out == NULL)
            return -EFAULT;

        struct statfs nsb;
        long r = (linux_nr == LINUX_SYS_fstatfs)
            ? freebsd_raw_syscall(SYS_fstatfs, a1, (long)&nsb, 0, 0, 0, 0)
            : freebsd_raw_syscall(SYS_statfs, a1, (long)&nsb, 0, 0, 0, 0);
        if (r < 0)
            return r;

        memset(&ls, 0, sizeof(ls));
        /* f_type is a filesystem magic number on Linux and a small enum on
         * FreeBSD; there is no meaningful mapping, and callers here use it
         * only to special-case particular filesystems. Passing FreeBSD's
         * value through is more honest than inventing a Linux magic. */
        ls.f_type    = (int64_t)nsb.f_type;
        ls.f_bsize   = (int64_t)nsb.f_bsize;
        ls.f_blocks  = nsb.f_blocks;
        ls.f_bfree   = nsb.f_bfree;
        ls.f_bavail  = (uint64_t)nsb.f_bavail;
        ls.f_files   = nsb.f_files;
        ls.f_ffree   = (uint64_t)nsb.f_ffree;
        ls.f_fsid[0] = nsb.f_fsid.val[0];
        ls.f_fsid[1] = nsb.f_fsid.val[1];
        ls.f_namelen = (int64_t)nsb.f_namemax;
        ls.f_frsize  = (int64_t)nsb.f_bsize;
        /* f_flags mount-flag bits differ between the two OSes; leaving it
         * zero says "no special flags" rather than asserting the wrong ones. */
        return mldr_copyout(out, &ls, sizeof(ls)) == 0 ? 0 : -EFAULT;
    }
    case LINUX_SYS_timerfd_create:
        /*
         * libdispatch builds every timer on a timerfd, so without this it
         * takes ENOSYS on its first scheduled work item and aborts — the last
         * thing standing between `defaults` and running to completion.
         *
         * A kqueue fd is the closest thing FreeBSD has: it holds the timer
         * (EVFILT_TIMER, armed by timerfd_settime below), it is pollable, and
         * it nests inside the outer kqueue the epoll shim uses, so an event
         * loop watching this "timerfd" for readability behaves as it would on
         * Linux. read() on it is intercepted (see LINUX_SYS_read) because the
         * kernel cannot serve a read from a kqueue.
         *
         * The clockid is translated to the host id (same helper as
         * clock_gettime above) and kept with the descriptor, so
         * TFD_TIMER_ABSTIME converts the deadline against the clock the guest
         * actually asked for — Linux 4..7 stored raw would name FreeBSD's
         * CLOCK_MONOTONIC/CLOCK_UPTIME/... instead. EVFILT_TIMER itself runs
         * on the monotonic clock, so a CLOCK_REALTIME timerfd still cannot
         * observe wall-clock steps; only the ABSTIME delta is made
         * clock-correct.
         */
        {
            /* TFD_NONBLOCK needs nothing: a read here never blocks. */
            enum { LINUX_TFD_NONBLOCK = 04000, LINUX_TFD_CLOEXEC = 02000000 };
            long clockid = mldr_clockid_linux_to_freebsd(a1);
            if (clockid < 0 || (a2 & ~(long)(LINUX_TFD_NONBLOCK | LINUX_TFD_CLOEXEC)) != 0)
                return -EINVAL; /* no counterpart — Linux also rejects these */
            return mldr_timerfd_open((int)clockid, (a2 & LINUX_TFD_CLOEXEC) != 0 ? KQUEUE_CLOEXEC : 0);
        }
    case LINUX_SYS_timerfd_settime: {
        enum { LINUX_TFD_TIMER_ABSTIME = 1 };
        struct linux_itimerspec {
            struct timespec it_interval;
            struct timespec it_value;
        };

        int fd = (int)a1;
        int flags = (int)a2;
        struct linux_itimerspec nv, zero;
        void *ov = (void *)a4;

        if (!mldr_is_timerfd(fd))
            return -EINVAL;
        if (a3 == 0)
            return -EFAULT;
        if (mldr_copyin(&nv, (const void *)a3, sizeof(nv)) != 0)
            return -EFAULT;

        /* Reporting the previous setting would need per-fd bookkeeping this
         * shim does not keep; zero it rather than hand back a stale stack
         * value, and document that old_value always reads as disarmed. */
        if (ov != NULL) {
            memset(&zero, 0, sizeof(zero));
            if (mldr_copyout(ov, &zero, sizeof(zero)) != 0)
                return -EFAULT;
        }

        struct kevent kev;

        /* it_value == 0 disarms the timer, in Linux and here alike. */
        if (nv.it_value.tv_sec == 0 && nv.it_value.tv_nsec == 0) {
            EV_SET(&kev, 1, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
            long r = freebsd_raw_syscall(SYS_kevent, fd, (long)&kev, 1,
                                         0, 0, 0);
            /* Disarming a timer that was never armed is a no-op, not an
             * error. */
            return r == -ENOENT ? 0 : r;
        }

        int64_t first_ns = (int64_t)nv.it_value.tv_sec * 1000000000LL
                         + (int64_t)nv.it_value.tv_nsec;

        if (flags & LINUX_TFD_TIMER_ABSTIME) {
            /* This sys/event.h has no NOTE_ABSTIME, so an absolute deadline
             * has to be turned into a delay from now. The guest deadline is
             * expressed on the clock this timerfd was created with, so "now"
             * must be read on that same clock; reading REALTIME for a
             * MONOTONIC timerfd would clamp a valid uptime deadline to 1ns. */
            struct timespec now;
            int clockid = mldr_timerfd_clockid(fd);
            long r = freebsd_raw_syscall(SYS_clock_gettime, clockid,
                                         (long)&now, 0, 0, 0, 0);
            if (r < 0)
                return r;

            first_ns -= (int64_t)now.tv_sec * 1000000000LL
                      + (int64_t)now.tv_nsec;
        }

        /* A deadline already past must still fire; kqueue treats 0 as "as
         * soon as possible" only for some filters, so clamp to 1ns. */
        if (first_ns < 1)
            first_ns = 1;

        int64_t interval_ns = (int64_t)nv.it_interval.tv_sec * 1000000000LL
                            + (int64_t)nv.it_interval.tv_nsec;

        if (interval_ns > 0) {
            /*
             * EVFILT_TIMER repeats on a single period and cannot express
             * Linux's "first at it_value, then every it_interval" when those
             * differ. The period wins, so a repeating timer's FIRST fire
             * happens at it_interval instead of it_value; every fire after
             * that is correct. libdispatch arms one-shot timers and re-arms
             * them itself, so this path is the uncommon one — but the skew is
             * real, and a caller depending on the first interval would see it.
             */
            EV_SET(&kev, 1, EVFILT_TIMER, EV_ADD | EV_ENABLE,
                   NOTE_NSECONDS, (int64_t)interval_ns, NULL);
        } else {
            EV_SET(&kev, 1, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT,
                   NOTE_NSECONDS, (int64_t)first_ns, NULL);
        }

        long r = freebsd_raw_syscall(SYS_kevent, fd, (long)&kev, 1, 0, 0, 0);
        return (r < 0) ? r : 0;
    }
    case LINUX_SYS_timerfd_gettime:
        /*
         * Reporting the time remaining would need the per-fd bookkeeping this
         * shim deliberately avoids — kqueue does not expose a timer's residual
         * delay. Fail loudly rather than return a plausible-looking zero that
         * a caller would read as "timer disarmed".
         */
        TRAPLOG(
            "[darling-mldr] timerfd_gettime is not implemented (kqueue exposes"
            " no residual delay) — ENOSYS\n");
        return -ENOSYS;
    case LINUX_SYS_futex: {
        /*
         * futex(2) -> _umtx_op(2). This is what libpthread and libdispatch
         * block on inside the guest, so nothing multi-threaded gets past its
         * first contended lock without it: `defaults` reached Foundation's
         * initializer, libdispatch started a worker, and every futex came back
         * ENOSYS from here.
         *
         * FreeBSD's UMTX_OP_WAIT_UINT_PRIVATE has the same "compare the word,
         * then sleep if it still matches" contract as FUTEX_WAIT, which is the
         * part that has to be atomic and therefore the part that can't be
         * emulated from userspace.
         *
         * Deliberate, documented divergences:
         *  - A mismatched value makes FreeBSD return success-without-sleeping
         *    where Linux returns EAGAIN. Callers treat that as a spurious
         *    wakeup and re-check their own condition, which is behaviour a
         *    futex caller must tolerate anyway.
         *  - FUTEX_WAKE returns the number of threads woken on Linux;
         *    _umtx_op only reports success/failure, so this returns 0 rather
         *    than inventing a count.
         *  - The *_BITSET variants map onto the plain wait/wake ops with the
         *    bitset ignored, which is exact for FUTEX_BITSET_MATCH_ANY (what
         *    callers here pass) and over-broad for anything else: a wake could
         *    reach a waiter whose bits didn't match. Still a legal spurious
         *    wakeup, and the alternative is failing the call outright.
         *  - PRIVATE vs shared is not distinguished: the _PRIVATE ops are used
         *    for both. Cross-process futexes on a shared mapping would not be
         *    woken; nothing in this process's guest stack uses one.
         */
        const long lin_wait        = mldr_futex_named("LINUX_FUTEX_WAIT");
        const long lin_wake        = mldr_futex_named("LINUX_FUTEX_WAKE");
        const long lin_wait_bitset = mldr_futex_named("LINUX_FUTEX_WAIT_BITSET");
        const long lin_wake_bitset = mldr_futex_named("LINUX_FUTEX_WAKE_BITSET");
        const long lin_private     = mldr_futex_named("LINUX_FUTEX_PRIVATE_FLAG");
        const long lin_realtime    = mldr_futex_named("LINUX_FUTEX_CLOCK_REALTIME");

        int futex_op = (int)a2 & ~(int)(lin_private | lin_realtime);
        bool want_realtime = ((int)a2 & (int)lin_realtime) != 0;
        long host_op = mldr_futex_host_op(futex_op);

        if (futex_op == lin_wait || futex_op == lin_wait_bitset) {
            struct timespec lts;
            struct _umtx_time ut;
            long ut_size = 0;
            void *ut_ptr = NULL;

            if (a4 != 0) {
                if (mldr_copyin(&lts, (const void *)a4, sizeof(lts)) != 0)
                    return -EFAULT;
                /* Plain FUTEX_WAIT's timeout is relative; FUTEX_WAIT_BITSET's
                 * is absolute. UMTX_ABSTIME carries exactly that distinction,
                 * and getting it backwards would turn a short sleep into one
                 * that either never expires or expires immediately. */
                ut._timeout = lts;
                ut._flags   = (futex_op == lin_wait_bitset)
                              ? UMTX_ABSTIME : 0;
                ut._clockid = want_realtime ? CLOCK_REALTIME : CLOCK_MONOTONIC;
                ut_size = (long)sizeof(ut);
                ut_ptr  = &ut;
            }

            return freebsd_raw_syscall(SYS__umtx_op, a1,
                host_op, (long)(uint32_t)a3,
                ut_size, (long)ut_ptr, 0);
        }
        if (futex_op == lin_wake || futex_op == lin_wake_bitset) {
            long r = freebsd_raw_syscall(SYS__umtx_op, a1,
                host_op, (long)(uint32_t)a3, 0, 0, 0);
            return (r < 0) ? r : 0;
        }
        /* REQUEUE/CMP_REQUEUE/WAKE_OP/priority-inheritance ops have no
         * _umtx_op equivalent that preserves their semantics. Fail loudly
         * rather than silently mistranslating a lock handoff. */
        TRAPLOG(
            "[darling-mldr] futex op %d (raw 0x%lx) unimplemented"
            " — ENOSYS\n", futex_op, (unsigned long)a2);
        return -ENOSYS;
    }
    case LINUX_SYS_sendto:
    case LINUX_SYS_recvfrom:
        /*
         * The guest answers a server-to-client call with __NR_sendto (see the
         * S2C handling in its dserver-rpc-defs.h receive hook), and without
         * these it would get ENOSYS there and return a negative out of the
         * receive path — turning a serviceable S2C request into a failed RPC.
         * The six-arg form is BSD-lineage; only the address needs translating
         * (below). The flags carry Linux MSG_* values whose numbers collide
         * with host ones (EOR/TRUNC/DONTWAIT/WAITALL/FIN/NOSIGNAL all sit on
         * different bits — see mldr_linux_msg_flags_to_bsd), so they are
         * translated; untranslated passthrough turned Linux MSG_DONTWAIT
         * 0x40 into a meaningless host bit. */
        if (linux_nr == LINUX_SYS_sendto) {
            struct sockaddr_storage host_name;
            long nl = mldr_sockaddr_linux_to_freebsd((const void *)(long)a5, (socklen_t)a6, &host_name);

            if (nl < 0)
                return nl;
            return freebsd_raw_syscall(SYS_sendto, a1, a2, a3,
                (long)mldr_linux_msg_flags_to_bsd((int)a4),
                nl != 0 ? (long)&host_name : a5, nl != 0 ? nl : a6);
        }
        return linux_recvfrom(a1, a2, a3, a4, (void *)(long)a5, (int *)(long)a6);
    case LINUX_SYS_connect: {
        /* gsw-bisect: the guest's connect() draws EAFNOSUPPORT at the
         * host-facing call while the overlay's sockaddr_fixup_from_bsd
         * looks layout-correct on paper (bsd_family at offset 1, sun_path
         * at 2). A run must decide which side lies, so print the sockaddr
         * bytes this trap actually receives: garbage here means the break
         * is upstream of the trap (overlay fixup / vchroot_expand /
         * per-thread wd), clean bytes mean it is at or below the host
         * call. */
        unsigned char sb[4] = { 0, 0, 0, 0 };
        size_t sbn = (long)a3 > 0 ? ((long)a3 < 4 ? (size_t)a3 : 4) : 0;

        if (a2 != 0 && sbn != 0)
            mldr_copyin(sb, (const void *)a2, sbn);
        TRAPLOG(
                "[gsw-bisect] connect fd=%ld len=%ld bytes=%02x %02x %02x %02x\n",
                (long)a1, (long)a3,
                ((long)a3 >= 1 && sb != NULL) ? sb[0] : 0,
                ((long)a3 >= 2 && sb != NULL) ? sb[1] : 0,
                ((long)a3 >= 3 && sb != NULL) ? sb[2] : 0,
                ((long)a3 >= 4 && sb != NULL) ? sb[3] : 0);
        {
            struct sockaddr_storage native;
            long nl = mldr_sockaddr_linux_to_freebsd((const void *)(long)a2, (socklen_t)a3, &native);
            if (nl < 0)
                return nl;
            if (nl != 0)
                return freebsd_raw_syscall(SYS_connect, a1, (long)&native, nl, 0, 0, 0);
        }
        return freebsd_raw_syscall(SYS_connect, a1, a2, a3, 0, 0, 0);
    }
    case LINUX_SYS_bind: {
        /* The guest's overlay sys_bind forwards here (LINUX 49); without
         * this case it drew ENOSYS, which is why the guest could not open
         * a listening port itself. Same BSD-lineage shape as connect. The
         * byte print stays until the EAFNOSUPPORT this call used to draw
         * at the host is attributed: the overlay's fixup looks clean on
         * paper (linux_family = 2 for AF_INET), so a run must show what
         * actually arrives. */
        unsigned char sb[4] = { 0, 0, 0, 0 };
        size_t sbn = (long)a3 > 0 ? ((long)a3 < 4 ? (size_t)a3 : 4) : 0;

        if (a2 != 0 && sbn != 0)
            mldr_copyin(sb, (const void *)a2, sbn);
        TRAPLOG(
                "[gsw-bisect] bind fd=%ld len=%ld bytes=%02x %02x %02x %02x\n",
                (long)a1, (long)a3,
                ((long)a3 >= 1 && sb != NULL) ? sb[0] : 0,
                ((long)a3 >= 2 && sb != NULL) ? sb[1] : 0,
                ((long)a3 >= 3 && sb != NULL) ? sb[2] : 0,
                ((long)a3 >= 4 && sb != NULL) ? sb[3] : 0);
        {
            struct sockaddr_storage native;
            long nl = mldr_sockaddr_linux_to_freebsd((const void *)(long)a2, (socklen_t)a3, &native);
            if (nl < 0)
                return nl;
            if (nl != 0)
                return freebsd_raw_syscall(SYS_bind, a1, (long)&native, nl, 0, 0, 0);
        }
        return freebsd_raw_syscall(SYS_bind, a1, a2, a3, 0, 0, 0);
    }
    case LINUX_SYS_listen:
        /* Completes the self-listener alongside bind: listen(2) and
         * accept(2) are shape-identical BSD-lineage calls. */
        return freebsd_raw_syscall(SYS_listen, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_accept:
        return linux_accept(a1, (void *)(long)a2, (int *)(long)a3);
    case LINUX_SYS_socketpair: {
        /* Same family/flag mismatch as socket(): translate domain (AF_INET6
         * 10->28) and SOCK_CLOEXEC/SOCK_NONBLOCK type bits. */
        /* START_SOCKETPAIR_TRANSLATE */
        long dom = mldr_socket_domain_linux_to_freebsd(a1);
        long bsd_dom = (dom < 0) ? a1 : dom;
        long bsd_type = mldr_socket_type_linux_to_freebsd(a2);
        return freebsd_raw_syscall(SYS_socketpair, bsd_dom, bsd_type, a3, a4, 0, 0);
        /* END_SOCKETPAIR_TRANSLATE */
    }
    case LINUX_SYS_fcntl:
        return mldr_linux_fcntl(a1, a2, a3, mc);
    case LINUX_SYS_eventfd:
        /* The call without flags. One descriptor of the host's own: nothing
         * stays behind it at close or exec. */
        return linux_eventfd2(a1, 0);
    case LINUX_SYS_sigaltstack:
        /* Guest altstack is stored per thread for mldr_deliver_guest_signal; the
         * native altstack (mldr's own signal stack) is never touched. */
        return mldr_linux_sigaltstack((const void *)a1, (void *)a2);
    case LINUX_SYS_getrandom:
        /* Identical signature (buf, buflen, flags) AND identical GRND_*
         * bit values on both OSes — pure passthrough. */
        return freebsd_raw_syscall(SYS_getrandom, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_prlimit64: {
        /*
         * prlimit64(pid, resource, new_limit, old_limit). struct rlimit64 is
         * binary-identical on both OSes (two 8-byte {rlim_cur, rlim_max}
         * fields), but the RESOURCE NUMBERS diverge from index 5 onward
         * (Linux RSS=5,NPROC=6,NOFILE=7,MEMLOCK=8,AS=9 vs FreeBSD
         * RSS=5,MEMLOCK=6,NPROC=7,NOFILE=8,...,AS=10) — passing the number
         * through would silently target the wrong limit. Only self (pid==0)
         * is handled: that's the only case dyld/libSystem's startup path
         * exercises (querying/adjusting the calling thread's own stack
         * limit), and FreeBSD's getrlimit/setrlimit have no "target another
         * pid" form to translate the general case into anyway.
         */
        if (a1 != 0) {
            return -ESRCH;
        }
        /* START_RLIMIT_XLATE
         * contract: the Linux index -> FreeBSD RLIMIT pairs come from the
         * const-schema table mldr_xlate_rlimit (one schema,
         * const-schema.toml); an index without a counterpart answers -EINVAL,
         * never a pass-through (the two number spaces disagree above 0). */
        const mldr_const_xlate_entry *re;
        size_t ri;
        int freebsd_resource = -1;

        for (ri = 0; ri < sizeof(mldr_xlate_rlimit) / sizeof(mldr_xlate_rlimit[0]); ri++) {
            re = &mldr_xlate_rlimit[ri];
            if (mldr_xlate_src_value(re) == a2) {
                freebsd_resource = (int)mldr_xlate_dst_value(re);
                break;
            }
        }
        if (freebsd_resource < 0) {
            return -EINVAL;
        }
        /* END_RLIMIT_XLATE */
        struct rlimit rl;
        if (a4 != 0) {
            if (getrlimit(freebsd_resource, &rl) < 0) {
                return -errno;
            }
            if (mldr_copyout((void *)a4, &rl, sizeof(rl)) != 0)
                return -EFAULT;
        }
        if (a3 != 0) {
            if (mldr_copyin(&rl, (const void *)a3, sizeof(rl)) != 0)
                return -EFAULT;
            if (setrlimit(freebsd_resource, &rl) < 0) {
                return -errno;
            }
        }
        return 0;
    }
    case LINUX_SYS_faccessat: {
        /* faccessat(dirfd, path, mode, flags). R_OK/W_OK/X_OK/F_OK coincide,
         * but the AT_* flag VALUES are swapped between the two OSes:
         * Linux AT_SYMLINK_NOFOLLOW=0x100 / AT_EACCESS=0x200, FreeBSD
         * AT_EACCESS=0x100 / AT_SYMLINK_NOFOLLOW=0x200. Passing them through
         * would silently turn one into the other. */
        long freebsd_atflags = 0;
        if (a4 & 0x100) freebsd_atflags |= AT_SYMLINK_NOFOLLOW;
        if (a4 & 0x200) freebsd_atflags |= AT_EACCESS;
        return freebsd_raw_syscall(SYS_faccessat, a1, a2, a3, freebsd_atflags, 0, 0);
    }
    case LINUX_SYS_getdents64: {
        /* Linux struct linux_dirent64 { u64 d_ino; s64 d_off; u16 d_reclen;
         * u8 d_type; char d_name[]; } puts the name at offset 19; FreeBSD's
         * ino64 struct dirent carries an extra d_namlen (plus padding) and
         * puts it at 24. Layouts differ, so entries must be repacked rather
         * than passed through.
         *
         * A Linux record is never larger than the FreeBSD record it came
         * from, so reading at most the caller's buffer size guarantees the
         * repacked result fits and no directory entry is ever consumed from
         * the fd without being handed back. */
        char nbuf[4096];
        size_t want = (size_t)a3;
        if (want > sizeof(nbuf))
            want = sizeof(nbuf);
        long r = freebsd_raw_syscall(SYS_getdirentries, a1, (long)nbuf,
                                     (long)want, 0, 0, 0);
        if (r <= 0)
            return r;

        void *out = (void *)a2;
        uint8_t e[512];
        size_t in_off = 0, out_off = 0;
        /* getdirentries packs variable-length records (d_reclen), so the
         * last records of a buffer are shorter than sizeof(struct dirent);
         * bound the walk by the bytes actually returned, not by the size of
         * a maximal record. (The former bound dropped every trailing record
         * within 256 bytes of the end and returned EINVAL for a small
         * directory, which CFBundle then treated as an empty directory.) */
        while (in_off + offsetof(struct dirent, d_name) <= (size_t)r) {
            const struct dirent *nd = (const struct dirent *)(nbuf + in_off);
            if (nd->d_reclen == 0 || in_off + nd->d_reclen > (size_t)r)
                break;
            size_t namelen = nd->d_namlen;
            size_t reclen = (19 + namelen + 1 + 7) & ~(size_t)7;
            if (reclen > sizeof(e))
                return -EINVAL;
            if (out_off + reclen > (size_t)a3)
                break;
            uint64_t d_ino = nd->d_fileno;
            int64_t  d_off = nd->d_off;
            uint16_t d_rec = (uint16_t)reclen;

            memset(e, 0, reclen);
            memcpy(e +  0, &d_ino, sizeof(d_ino));
            memcpy(e +  8, &d_off, sizeof(d_off));
            memcpy(e + 16, &d_rec, sizeof(d_rec));
            e[18] = nd->d_type;
            memcpy(e + 19, nd->d_name, namelen);
            e[19 + namelen] = '\0';
            if (mldr_copyout((uint8_t *)out + out_off, e, reclen) != 0)
                return -EFAULT;
            out_off += reclen;
            in_off  += nd->d_reclen;
        }
        /* Returning 0 means end-of-directory, so never report it while native
         * entries are still pending — that would silently truncate the listing. */
        if (out_off == 0)
            return -EINVAL;
        return (long)out_off;
    }
    case LINUX_SYS_getcpu:
        /* getcpu(cpu, node, tcache) — FreeBSD has no equivalent syscall, and
         * callers use it only as a sharding/affinity hint, so reporting CPU 0
         * / NUMA node 0 is always a correct (if pessimal) answer. The third
         * argument has been ignored by Linux itself since 2.6.24. */
        {
            unsigned int zero = 0;

            if (a1 != 0 && mldr_copyout((void *)a1, &zero, sizeof(zero)) != 0)
                return -EFAULT;
            if (a2 != 0 && mldr_copyout((void *)a2, &zero, sizeof(zero)) != 0)
                return -EFAULT;
        }
        return 0;
    case LINUX_SYS_sched_yield:
        /* Linux sched_yield() == FreeBSD sched_yield(2) (syscall 331). */
        return freebsd_raw_syscall(SYS_sched_yield, 0, 0, 0, 0, 0, 0);
    case LINUX_SYS_sysinfo:
        return mldr_linux_sysinfo((void *)a1);
    case LINUX_SYS_uname: {
        /* Linux struct new_utsname: six char[65] fields (sysname, nodename,
         * release, version, machine, domainname), 390 bytes. FreeBSD's
         * struct utsname has different field widths, so fill the Linux layout
         * directly. The guest is a Mach-O program that sees Linux only through
         * this bridge, so the strings only need to be plausible and stable. */
        char u[6 * 65];
        if (a1 == 0)
            return -EFAULT;
        memset(u, 0, sizeof(u));
        strcpy(u + 0 * 65, "Linux");
        char host[64] = "";
        if (gethostname(host, sizeof(host) - 1) == 0)
            host[sizeof(host) - 1] = '\0';
        strncpy(u + 1 * 65, host, 64);
        strcpy(u + 2 * 65, "5.15.0");
        strcpy(u + 3 * 65, "#1 SMP");
#if defined(__x86_64__)
        strcpy(u + 4 * 65, "x86_64");
#elif defined(__aarch64__)
        strcpy(u + 4 * 65, "aarch64");
#endif
        strcpy(u + 5 * 65, "(none)");
        return mldr_copyout((void *)a1, u, sizeof(u)) == 0 ? 0 : -EFAULT;
    }
    case LINUX_SYS_prctl: {
        /* Minimal prctl(2). The option is logged under DARLING_TRAP_LOG so
         * the set actually used by a workload is on record. Accepted without
         * effect (no FreeBSD counterpart worth emulating): PR_SET_PDEATHSIG,
         * PR_SET_DUMPABLE, PR_SET_NAME, PR_SET_TIMERSLACK, PR_SET_NO_NEW_PRIVS.
         * Anything else is EINVAL, which callers of prctl already handle,
         * rather than ENOSYS. */
        if (mldr_trap_log_enabled) {
            TRAPLOG("[darling-mldr] prctl option=%ld arg2=0x%lx\n", a1, (unsigned long)a2);
        }
        switch (a1) {
        case 1:  /* PR_SET_PDEATHSIG */
        case 4:  /* PR_SET_DUMPABLE */
        case 29: /* PR_SET_TIMERSLACK */
        case 38: /* PR_SET_NO_NEW_PRIVS */
            return 0;
        case 15: /* PR_SET_NAME */
            return mldr_proc_set_thread_name((const char *)a2);
        case DARLING_PR_MOUNTS:
            return mldr_darling_mounts(a2, a3, (struct mldr_darwin_statfs64 *)a4, a5);
        case DARLING_PR_IFLIST:
            return mldr_darling_iflist(a2, a3, (char *)a4, (size_t *)a5);
        case DARLING_PR_PROC:
            return mldr_darling_proc(a2, (int)a3, (uint64_t)a4, (void *)a5, a6);
        case DARLING_PR_CANCEL:
            return mldr_darling_cancel(a2);
        case 2:  /* PR_GET_PDEATHSIG: int *arg2 */
            if (a2 != 0) {
                int zero = 0;

                if (mldr_copyout((void *)a2, &zero, sizeof(zero)) != 0)
                    return -EFAULT;
            }
            return 0;
        case 3:  /* PR_GET_DUMPABLE */
            return 1;
        case 16: /* PR_GET_NAME: char[16] at arg2 */
            if (a2 == 0) return -EFAULT;
            {
                char name[16] = "darling";

                if (mldr_copyout((void *)a2, name, sizeof(name)) != 0)
                    return -EFAULT;
            }
            return 0;
        case 30: /* PR_GET_TIMERSLACK */
            return 50000;
        case 39: /* PR_GET_NO_NEW_PRIVS */
            return 0;
        default:
            return -EINVAL;
        }
    }
    case LINUX_SYS_gettid:
        /* FreeBSD has no 1:1 gettid; thr_self(2) returns the equivalent
         * lightweight-thread id via an out-pointer. */
        {
            long tid = 0;
            long r = freebsd_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
            return (r < 0) ? r : tid;
        }
    case LINUX_SYS_wait4: {
        /* Same as the Darwin case above, with Linux's continued word (0xffff)
         * and Linux signal numbering. */
        long r = freebsd_raw_syscall(SYS_wait4, a1, a2,
                                     mldr_wait_options_to_freebsd(a3, 1), a4, 0, 0);
        if (r > 0 && a2 != 0) {
            int status;

            if (mldr_copyin(&status, (const void *)a2, sizeof(status)) != 0)
                return -EFAULT;
            status = mldr_wait_status_to_linux(status);
            if (mldr_copyout((void *)a2, &status, sizeof(status)) != 0)
                return -EFAULT;
        }
        return r;
    }
    case LINUX_SYS_tgkill:
    case LINUX_SYS_kill:
        /* START_THREAD_DIRECTED_SEND */
        /* tgkill(2) names (process, thread, signal) as thr_kill2(2) does, and gettid
         * above is thr_self. The last two change places, so that the code below finds
         * the signal where kill(2) has it. Both ids are pid_t and Linux refuses those
         * which are not positive; to thr_kill2 a thread id of -1 is every thread. */
        if (linux_nr == LINUX_SYS_tgkill) {
            int process = (int)a1, thread = (int)a2;
            if (process <= 0 || thread <= 0)
                return -EINVAL;
            a1 = process;
            a2 = a3;
            a3 = thread;
        }
        /* END_THREAD_DIRECTED_SEND */
        if (a2 == 4 || a2 == 5 || a2 == 6) {
            char kds[96];
            mldr_describe_addr((uintptr_t)mc->mc_rip, kds, sizeof(kds));
            TRAPLOG("[darling-mldr] KILL-AUDIT: pid=%ld sig=%ld from %s\n",
                (long)a1, (long)a2, kds);
        }
        /* START_KILL_STACK_DUMP */
        /* KILL-STACK: the ABORT-TRACE block names the register file and the
         * raw ABORT-FRAME chain, but not what each frame IS; a recent run
         * left the kill(0, SIGABRT) caller unnamed (frames 1-2 were bare
         * numbers). Dump the guest stack AT the syscall trap, the same way
         * the SIGBUS-OBJ-DUMP block does: every frame's return address is
         * described by mldr_describe_addr (image+offset, mldr's own text
         * included), and the stack window under rsp goes out through
         * mldr_dump_guarded_stack so build-freebsd/decode-crash.py can scan
         * the raw words as candidate return addresses. Guarded reads only:
         * this runs inside the trap dispatch, and a fault here would replace
         * the abort being diagnosed with a crash of the diagnostic. */
        if (a2 == 6 /* Linux SIGABRT */ && (a1 == 0 || a1 == (long)getpid())) {
            char ksite[256];
            mldr_describe_addr((uintptr_t)mc->mc_rip, ksite, sizeof(ksite));
            TRAPLOG("[darling-mldr] KILL-STACK: kill(%ld,%ld) trap rip=0x%llx at %s\n",
                (long)a1, (long)a2, (unsigned long long)mc->mc_rip, ksite);
            uintptr_t kfp = (uintptr_t)mc->mc_rbp;
            for (int i = 1; i <= 16 && kfp != 0 && (kfp & 7) == 0; i++) {
                uint64_t nfp = 0, kret = 0;
                if (!mldr_dump_read_guarded(kfp, &nfp) ||
                    !mldr_dump_read_guarded(kfp + 8, &kret) || kret == 0)
                    break;
                mldr_describe_addr((uintptr_t)kret, ksite, sizeof(ksite));
                TRAPLOG("[darling-mldr] KILL-STACK: frame %d ret=0x%llx at %s\n",
                    i, (unsigned long long)kret, ksite);
                if (nfp <= kfp)
                    break;
                kfp = (uintptr_t)nfp;
            }
            mldr_dump_guarded_stack("kill stack dump at rsp",
                                    (uintptr_t)mc->mc_rsp,
                                    MLDR_STACK_DUMP_WORDS);
        }
        /* END_KILL_STACK_DUMP */
        if (a2 == 6 /* Linux SIGABRT */ && (a1 == 0 || a1 == (long)getpid())) {
            const char *e = getenv("MLDR_ABORT_TRACE");
            if (e != NULL && e[0] == '1')
                mldr_abort_trace(mc);
        }
        {
            /* the guest names Linux signals: SIGUSR1 is 10 there, SIGBUS on this host */
            int host_sig = bsdos_signo_guest_to_host((int)a2);
            if (host_sig < 0)
                return -EINVAL;
            if (linux_nr == LINUX_SYS_tgkill)
                return freebsd_raw_syscall(SYS_thr_kill2, a1, a3, host_sig, 0, 0, 0);
            return freebsd_raw_syscall(SYS_kill, a1, host_sig, 0, 0, 0, 0);
        }
    case LINUX_SYS_rt_sigaction: {
        void *newh = NULL;

        if (a2 != 0)
            mldr_copyin(&newh, (const void *)a2, sizeof(newh));
        /* Was a passthrough, which cannot work: the two struct sigaction
         * layouts differ (Linux carries sa_restorer and an 8-byte mask,
         * FreeBSD has no restorer and a 16-byte mask), no sa_flags bit value
         * coincides, and signal numbers diverge above 15. It failed with
         * EINVAL, which is why the guest's sigexc machinery — the path that
         * turns hardware faults into Mach exceptions — never installed a
         * handler. See sigaction_translate.c and docs/SPEC-signal-abi-bridge.md. */
        /* Control #148 step 26: audit every guest rt_sigaction whose Linux
         * signal maps to native SIGTRAP (5) — names the old/new handler and
         * the caller, so the last owner of the SIGTRAP disposition before
         * the death is on record. */
        if (mldr_trap_log_enabled && (int)a1 == 5 /* LINUX_SIGTRAP */) {
            char cb[256];
            long atid = 0;
            freebsd_raw_syscall(SYS_thr_self, (long)&atid, 0, 0, 0, 0, 0);
            mldr_describe_addr((uintptr_t)__builtin_return_address(0), cb, sizeof(cb));
            TRAPLOG(
                "[darling-mldr] SIGTRAP-AUDIT: rt_sigaction(5) tid=%ld from %s"
                " old=%p new=%p\n",
                atid, cb, mldr_sat_sigtrap_disposition(), newh);
        }
        {
            long rr = mldr_sys_rt_sigaction((int)a1, (const void *)a2,
                                            (void *)a3, (size_t)a4);
            /* START_TRACEE_STOP_ARRIVES */
            /* a stop or the wake of a cancel, held across the exec (mldr_sigaction_execve),
             * is taken as soon as the image can: the mask is the one of the trap frame. The mask
             * of the guest cannot name either number, so nothing else would unblock them */
            if (rr == 0 && ((int)a1 == MLDR_TRACEE_STOP_SIGNAL || (int)a1 == MLDR_CANCEL_SIGNAL) &&
                newh != NULL) {
                sigset_t held;
                sigemptyset(&held);
                sigaddset(&held, (int)a1);
                (void)mldr_guest_sigprocmask(mc, SIG_UNBLOCK, &held, NULL, NULL);
            }
            /* END_TRACEE_STOP_ARRIVES */
            if (mldr_trap_log_enabled && (int)a1 >= 32) {
                /* real-time signal audit (DARLING_TRAP_LOG): who registers a
                 * handler for a signal number above 31, and what mldr answers. */
                char cb[256];
                mldr_describe_addr((uintptr_t)__builtin_return_address(0), cb, sizeof(cb));
                TRAPLOG(
                    "[darling-mldr] RTSIG-AUDIT: rt_sigaction(%d) handler=%p"
                    " ret=%ld from %s\n", (int)a1, newh, rr, cb);
            }
            return rr;
        }
    }
    case LINUX_SYS_rt_sigprocmask: {
        /*
         * Passing this through was wrong in two ways at once, and the
         * consequences were not "signals behave oddly" but silent RPC
         * corruption.
         *
         * First, `how`: Linux numbers SIG_BLOCK/UNBLOCK/SETMASK 0/1/2, FreeBSD
         * numbers them 1/2/3. Linux's SIG_BLOCK therefore arrived as 0, which
         * FreeBSD rejects outright — so every attempt by the guest to block
         * signals failed with EINVAL and the mask was never applied. The
         * generated RPC layer wraps each call in exactly such a block
         * (dserver_rpc_hooks_atomic_begin/end) to keep a request and its reply
         * atomic. With the block silently failing, a signal could land
         * mid-call, its handler would issue its own RPC on the SAME per-thread
         * socket, and the outer call would then read the inner one's reply.
         * That surfaces as the caller getting -ECOMM (-70, a Linux errno: the
         * guest's RPC layer is a Linux build) while darlingserver's log shows
         * it answered that very call successfully — seen here on
         * psynch_mutexwait and semaphore_signal, and intermittent because it
         * depends on whether a signal fell inside the window.
         *
         * Second, the mask itself: Linux's sigset_t is 8 bytes, FreeBSD's is
         * 16. Handing the guest's pointer straight to the kernel means reading
         * 8 bytes of adjacent memory as part of the mask and, for oldset,
         * writing 16 bytes into the guest's 8-byte object.
         *
         * Signal NUMBERS also differ above 15 (Linux SIGUSR1=10 vs FreeBSD 30,
         * SIGCHLD 17 vs 20, SIGSTOP 19 vs 17, ...), so the bits are remapped
         * per signal rather than copied as a word.
         */
        int linux_how = (int)a1;
        uint64_t in_set = 0;
        const uint64_t *lin_set = (a2 != 0) ? &in_set : NULL;
        void *lin_oldset = (void *)a3;
        int freebsd_how;

        if (lin_set != NULL && mldr_copyin(&in_set, (const void *)a2, sizeof(in_set)) != 0)
            return -EFAULT;

        /* START_SIGPROCMASK_HOW_XLATE */
        {
            const mldr_const_xlate_entry *he;
            size_t hi;
            int found = 0;
            for (hi = 0; hi < sizeof(mldr_xlate_sigprocmask_how) / sizeof(mldr_xlate_sigprocmask_how[0]); hi++) {
                he = &mldr_xlate_sigprocmask_how[hi];
                if (mldr_xlate_src_value(he) == linux_how) {
                    if (strcmp(he->dst_const, "SIG_BLOCK") == 0) freebsd_how = SIG_BLOCK;
                    else if (strcmp(he->dst_const, "SIG_UNBLOCK") == 0) freebsd_how = SIG_UNBLOCK;
                    else if (strcmp(he->dst_const, "SIG_SETMASK") == 0) freebsd_how = SIG_SETMASK;
                    else freebsd_how = SIG_BLOCK;
                    found = 1;
                    break;
                }
            }
            if (!found) {
                /* Only meaningful when there is no set to apply; Linux allows a
                 * query-only call with set == NULL and any how. */
                if (lin_set != NULL)
                    return -EINVAL;
                freebsd_how = SIG_BLOCK;
            }
        }
        /* END_SIGPROCMASK_HOW_XLATE */

        sigset_t nset, oset, expressible;
        sigemptyset(&nset);
        sigemptyset(&oset);
        sigemptyset(&expressible);
        for (int linux_signo = 1; linux_signo <= 64; linux_signo++) {
            int native = mldr_linux_signo_to_freebsd(linux_signo);
            if (native <= 0)
                continue;
            sigaddset(&expressible, native);
            if (lin_set != NULL && (*lin_set & (1ULL << (linux_signo - 1))) != 0)
                sigaddset(&nset, native);
        }

        long r = mldr_guest_sigprocmask(mc, freebsd_how, lin_set != NULL ? &nset : NULL,
                                        &oset, &expressible);
        if (r < 0)
            return r;

        if (lin_oldset != NULL) {
            uint64_t bits = 0;
            for (int linux_signo = 1; linux_signo <= 64; linux_signo++) {
                int native = mldr_linux_signo_to_freebsd(linux_signo);
                if (native > 0 && sigismember(&oset, native))
                    bits |= 1ULL << (linux_signo - 1);
            }
            if (mldr_copyout(lin_oldset, &bits, sizeof(bits)) != 0)
                return -EFAULT;
        }

        /* A server call ends by putting the mask back, and its sleep may have taken the wake of a cancel. */
        if (lin_set != NULL && freebsd_how == SIG_SETMASK) {
            struct mldr_sigstk_hdr *h = mldr_cur_hdr();

            if (h != NULL && h->cancel_armed)
                mldr_wake_self();
        }

        return 0;
    }

    case LINUX_SYS_exit:
        TRAPLOG("[darling-mldr] SIGTRAP-AUDIT-POST: disposition=exit status=%ld\n", a1);
        mldr_guest_exit((int)a1);
    case LINUX_SYS_exit_group:
        /* FreeBSD has no process-group exit_group; _exit(2) is the closest
         * single-thread-process equivalent dyld's bootstrap needs. */
        TRAPLOG("[darling-mldr] SIGTRAP-AUDIT-POST: disposition=exit_group status=%ld\n", a1);
        mldr_guest_exit((int)a1);

    case LINUX_SYS_arch_prctl:
        /* Linux arch_prctl(ARCH_SET_FS/GS, addr) sets the %fs/%gs segment
         * base for the current thread. sysarch(AMD64_SET_FSBASE/GSBASE)
         * looks like the obvious FreeBSD bridge, and it DOES work — but
         * only for the instant it's called: this dispatch runs inside a
         * signal handler (SIGSYS for arch_prctl's MOV EAX,imm32 site), and
         * FreeBSD's sigreturn(2) unconditionally restores mc_fsbase/
         * mc_gsbase from the mcontext_t handed to the handler — captured
         * at signal ENTRY, i.e. *before* any in-handler sysarch call — so
         * the base silently reverts to its pre-signal value (0, since it's
         * never been set yet) the instant the handler returns. Confirmed
         * empirically with a standalone SIGUSR1/SA_SIGINFO test on 185:
         * an in-handler sysarch(SET_GSBASE) round-trips correctly via an
         * immediate readback but is gone by the time the caller resumes.
         * The actual fix is to skip sysarch entirely and patch mc_fsbase/
         * mc_gsbase directly — sigreturn then restores THAT value, and it
         * sticks. (Also verified empirically: no sysarch call is needed at
         * all, the mcontext patch alone is sufficient.) */
        if (mc == NULL) {
            /* Can only happen if a future ud2-patched signature ever routes
             * arch_prctl through sigill_handler, which doesn't have a
             * matching mcontext-patch story yet. */
            TRAPLOG(
                "[darling-mldr] arch_prctl: no mcontext available for op"
                " 0x%lx — ENOSYS\n", a1);
            return -ENOSYS;
        }
        if (a1 == LINUX_ARCH_SET_FS) {
            mc->mc_fsbase = a2;
            return 0;
        } else if (a1 == LINUX_ARCH_GET_FS) {
            long base = (long)mc->mc_fsbase;

            return mldr_copyout((void *)a2, &base, sizeof(base)) == 0 ? 0 : -EFAULT;
        } else if (a1 == LINUX_ARCH_SET_GS) {
            mc->mc_gsbase = a2;
            return 0;
        } else if (a1 == LINUX_ARCH_GET_GS) {
            long base = (long)mc->mc_gsbase;

            return mldr_copyout((void *)a2, &base, sizeof(base)) == 0 ? 0 : -EFAULT;
        }
        TRAPLOG(
            "[darling-mldr] arch_prctl: unhandled op 0x%lx — ENOSYS\n", a1);
        return -ENOSYS;

    /* Plain process fork. The guest's sys_fork issues clone(SIGCHLD, 0) and
     * does all Darwin post-fork bookkeeping itself; it only needs the kernel
     * fork. vfork runs as fork (allowed by vfork's semantics). Any other clone
     * (threads, CLONE_VM, a child stack) stays ENOSYS below. */
    case LINUX_SYS_clone:
        if (a1 != LINUX_SIGCHLD_NR || a2 != 0)
            goto unhandled;
        return mldr_host_fork();
    case LINUX_SYS_fork:
    case LINUX_SYS_vfork:
        return mldr_host_fork();

    /* START_LINUX_SYSCALLS_EXTRA_CASES
     * Numbers and handlers: linux_syscalls_extra.h. */
    case LINUX_SYS_select:
        return linux_select(a1, a2, a3, a4, (const struct timeval *)a5);
    case LINUX_SYS_pselect6:
        return linux_pselect6(a1, a2, a3, a4, a5, (const uint64_t *)a6);
    case LINUX_SYS_ppoll:
        return linux_ppoll(a1, a2, a3, (const uint64_t *)a4, (size_t)a5);
    case LINUX_SYS_nanosleep:
        return freebsd_raw_syscall(SYS_nanosleep, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_clock_nanosleep:
        return linux_clock_nanosleep(a1, a2, a3, a4);
    case LINUX_SYS_rt_sigsuspend:
        return linux_rt_sigsuspend((const uint64_t *)a1, (size_t)a2);
    case LINUX_SYS_rt_sigtimedwait:
        return linux_rt_sigtimedwait((const uint64_t *)a1, (struct linux_siginfo_compat *)a2, a3,
                                     (size_t)a4);
    case LINUX_SYS_rt_sigpending:
        return linux_rt_sigpending((uint64_t *)a1, (size_t)a2);
    case LINUX_SYS_waitid:
        return linux_waitid((int)a1, (int)a2, (struct linux_siginfo_compat *)a3, a4);
    case LINUX_SYS_getitimer:
        return freebsd_raw_syscall(SYS_getitimer, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_setitimer:
        return freebsd_raw_syscall(SYS_setitimer, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_readv:
        return freebsd_raw_syscall(SYS_readv, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_writev:
        return freebsd_raw_syscall(SYS_writev, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_eventfd2:
        return linux_eventfd2(a1, a2);
    case LINUX_SYS_inotify_init:
        return linux_inotify_init1(0);
    case LINUX_SYS_inotify_init1:
        return linux_inotify_init1(a1);
    case LINUX_SYS_inotify_add_watch:
        return freebsd_raw_syscall(SYS_inotify_add_watch_at, a1, AT_FDCWD, a2, a3, 0, 0);
    case LINUX_SYS_inotify_rm_watch:
        return freebsd_raw_syscall(SYS_inotify_rm_watch, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_getsockname:
        return linux_getname(SYS_getsockname, a1, (void *)a2, (int *)a3);
    case LINUX_SYS_getpeername:
        return linux_getname(SYS_getpeername, a1, (void *)a2, (int *)a3);
    case LINUX_SYS_mincore:
        return linux_mincore(a1, (size_t)a2, (unsigned char *)a3);
    case LINUX_SYS_madvise:
        return linux_madvise(a1, a2, a3);
    case LINUX_SYS_mlock:
        return freebsd_raw_syscall(SYS_mlock, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_munlock:
        return freebsd_raw_syscall(SYS_munlock, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_getrusage:
        return freebsd_raw_syscall(SYS_getrusage, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_getpriority:
        return linux_getpriority((int)a1, (int)a2);
    case LINUX_SYS_setpriority:
        return freebsd_raw_syscall(SYS_setpriority, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_setpgid:
        return freebsd_raw_syscall(SYS_setpgid, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_getpgrp:
        return freebsd_raw_syscall(SYS_getpgrp, 0, 0, 0, 0, 0, 0);
    case LINUX_SYS_getpgid:
        return freebsd_raw_syscall(SYS_getpgid, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_getsid:
        return freebsd_raw_syscall(SYS_getsid, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_chdir:
        return freebsd_raw_syscall(SYS_chdir, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_fchdir:
        return freebsd_raw_syscall(SYS_fchdir, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_chmod:
        return freebsd_raw_syscall(SYS_chmod, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_fchmod: {
        /* A descriptor of a symbolic link is an O_PATH one here and fchmod(2) refuses it with EBADF; XNU
         * changes the link itself. A descriptor that is not open gets EBADF from both calls. */
        long ret = freebsd_raw_syscall(SYS_fchmod, a1, a2, 0, 0, 0, 0);
        if (ret == -EBADF)
            ret = freebsd_raw_syscall(SYS_fchmodat, a1, (long)"", a2, AT_EMPTY_PATH, 0, 0);
        return ret;
    }
    case LINUX_SYS_chown:
        return freebsd_raw_syscall(SYS_chown, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_fchown:
        return freebsd_raw_syscall(SYS_fchown, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_lchown:
        return freebsd_raw_syscall(SYS_lchown, a1, a2, a3, 0, 0, 0);
    case LINUX_SYS_umask:
        return freebsd_raw_syscall(SYS_umask, a1, 0, 0, 0, 0, 0);
    case LINUX_SYS_truncate:
        return freebsd_raw_syscall(SYS_truncate, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_sync:
        return freebsd_raw_syscall(SYS_sync, 0, 0, 0, 0, 0, 0);
    case LINUX_SYS_utimes:
        return freebsd_raw_syscall(SYS_utimes, a1, a2, 0, 0, 0, 0);
    case LINUX_SYS_utimensat:
        return linux_utimensat(a1, a2, (const struct timespec *)a3, a4);
    case LINUX_SYS_mknod:
        return linux_mknod(a1, a2);
    case LINUX_SYS_linkat:
        return linux_linkat(a1, a2, a3, a4, a5);
    case LINUX_SYS_lsetxattr:
        return linux_setxattr_at(SYS_extattr_get_link, SYS_extattr_set_link, a1, a2, a3, a4, a5);
    case LINUX_SYS_fsetxattr:
        return linux_setxattr_at(SYS_extattr_get_fd, SYS_extattr_set_fd, a1, a2, a3, a4, a5);
    case LINUX_SYS_fgetxattr:
        return linux_fgetxattr(a1, a2, a3, a4);
    case LINUX_SYS_listxattr:
        return linux_listxattr(SYS_extattr_list_file, a1, (char *)a2, (size_t)a3);
    case LINUX_SYS_llistxattr:
        return linux_listxattr(SYS_extattr_list_link, a1, (char *)a2, (size_t)a3);
    case LINUX_SYS_flistxattr:
        return linux_listxattr(SYS_extattr_list_fd, a1, (char *)a2, (size_t)a3);
    case LINUX_SYS_removexattr:
        return freebsd_raw_syscall(SYS_extattr_delete_file, a1, EXTATTR_NAMESPACE_USER, a2, 0, 0, 0);
    case LINUX_SYS_lremovexattr:
        return freebsd_raw_syscall(SYS_extattr_delete_link, a1, EXTATTR_NAMESPACE_USER, a2, 0, 0, 0);
    case LINUX_SYS_fremovexattr:
        return freebsd_raw_syscall(SYS_extattr_delete_fd, a1, EXTATTR_NAMESPACE_USER, a2, 0, 0, 0);
    /* END_LINUX_SYSCALLS_EXTRA_CASES */

    /* Deliberately NOT translated (need real semantic redesign, not a
     * number swap — see file header comment):
     *   clone   — thread/process creation semantics differ fundamentally
     *             from FreeBSD rfork(2)/thr_new(2); no 1:1 mapping. Only
     *             clone(SIGCHLD, stack 0) is a plain fork (case above).
     *   futex   — FreeBSD's equivalent is _umtx_op(2), different op encoding.
     *   brk     — FreeBSD has no program-break syscall in the modern ABI;
     *             callers need to be steered to mmap(MAP_ANON) instead. */
    default:
    unhandled:
        TRAPLOG(
            "[darling-mldr] unhandled Linux syscall %u — ENOSYS\n", linux_nr);
#if defined(__x86_64__)
        /* Control #64: name the guest site of each unhandled raw syscall, so
         * patch_linux_raw_syscalls can be judged against real sites. Capped so
         * a syscall loop cannot flood the log. */
        {
            static int mldr_raw_site_logged = 0;
            if (mc != NULL && mldr_raw_site_logged < 32) {
                char site[256];
                mldr_describe_addr((uintptr_t)mc->mc_rip, site, sizeof(site));
                TRAPLOG(
                    "[darling-mldr]   at %s rip=0x%llx rax=0x%llx\n",
                    site, (unsigned long long)mc->mc_rip,
                    (unsigned long long)mc->mc_rax);
                mldr_raw_site_logged++;
            }
        }
#endif
        /* exit-caller logging slice: name the caller of the unhandled
         * raw-Linux syscall (times(99) in the (a) window is the target) */
        if (mldr_trap_log_enabled && mldr_trap_log_handlers)
            mldr_tlog("linux-unhandled", (long)linux_nr, (long)a1);
        /* The guest is the Linux-ABI libsystem_kernel: it reads the result as a
         * Linux errno. FreeBSD's ENOSYS is 78, which the guest takes for
         * EREMCHG and, in sys_fork, for a pid (fork() returned -78 with errno 0).
         * Linux ENOSYS is 38. */
        return -ENOSYS;
    }
}
/*
 * purpose:  fcntl(2) for the guest. Command numbers, the file-status flag word and struct flock all differ
 *           between Linux and the host (Linux F_GETLK is 5 where the host's 5 is F_GETOWN; Linux O_NONBLOCK
 *           is 0x800 where the host's is 0x4), so a plain passthrough silently did something else.
 * input:    fd, Linux command, argument, and the mcontext of the trapping
 *           thread (for the FCNTL-GETLK-PROBE caller name; NULL at call sites
 *           that have none).
 * output:   result or -errno (host errno; the caller translates).
 */
static long
mldr_fcntl_flags_linux_to_freebsd(long linux_flags)
{
    /* START_FCNTL_FLAG_XLATE
     * contract: the flag pairs come from the const-schema table
     * mldr_xlate_fcntl_flag (one schema, const-schema.toml). Each pair is a bit:
     * when the guest set the Linux bit, the FreeBSD bit is added to the result. */
    long freebsd_flags = 0;
    const mldr_const_xlate_entry *e;
    size_t i;

    for (i = 0; i < sizeof(mldr_xlate_fcntl_flag) / sizeof(mldr_xlate_fcntl_flag[0]); i++) {
        e = &mldr_xlate_fcntl_flag[i];
        if ((linux_flags & mldr_xlate_src_value(e)) != 0)
            freebsd_flags |= mldr_xlate_dst_value(e);
    }
    return freebsd_flags;
    /* END_FCNTL_FLAG_XLATE */
}

static long
mldr_linux_fcntl(long fd, long cmd, long arg, mcontext_t *mc)
{
    long hcmd = -1;
    /* START_FCNTL_CMD_XLATE
     * contract: the command pairs come from the const-schema table
     * mldr_xlate_fcntl_cmd (one schema, const-schema.toml). An unknown Linux
     * command leaves hcmd at -1 and falls to the -EINVAL default below. */
    {
        const mldr_const_xlate_entry *e;
        size_t i;
        for (i = 0; i < sizeof(mldr_xlate_fcntl_cmd) / sizeof(mldr_xlate_fcntl_cmd[0]); i++) {
            e = &mldr_xlate_fcntl_cmd[i];
            if (mldr_xlate_src_value(e) == cmd) {
                hcmd = mldr_xlate_dst_value(e);
                break;
            }
        }
    }
    /* END_FCNTL_CMD_XLATE */
    switch (hcmd) {
    case F_DUPFD:         return freebsd_raw_syscall(SYS_fcntl, fd, F_DUPFD, arg, 0, 0, 0);
    case F_DUPFD_CLOEXEC: return freebsd_raw_syscall(SYS_fcntl, fd, F_DUPFD_CLOEXEC, arg, 0, 0, 0);
    case F_GETFD:         return freebsd_raw_syscall(SYS_fcntl, fd, F_GETFD, 0, 0, 0, 0);
    case F_SETFD:         return freebsd_raw_syscall(SYS_fcntl, fd, F_SETFD, arg, 0, 0, 0);
    case F_SETOWN:        return freebsd_raw_syscall(SYS_fcntl, fd, F_SETOWN, arg, 0, 0, 0);
    case F_GETOWN:        return freebsd_raw_syscall(SYS_fcntl, fd, F_GETOWN, 0, 0, 0, 0);
    case F_GETFL: {
        long r = freebsd_raw_syscall(SYS_fcntl, fd, F_GETFL, 0, 0, 0, 0);
        long g;
        if (r < 0)
            return r;
        g = r & 0x3;
        /* START_FCNTL_FLAG_XLATE_REVERSE */
        {
            const mldr_const_xlate_entry *e;
            size_t i;
            for (i = 0; i < sizeof(mldr_xlate_fcntl_flag) / sizeof(mldr_xlate_fcntl_flag[0]); i++) {
                e = &mldr_xlate_fcntl_flag[i];
                if (r & mldr_xlate_dst_value(e))
                    g |= mldr_xlate_src_value(e);
            }
        }
        /* END_FCNTL_FLAG_XLATE_REVERSE */
        return g;
    }
    case F_SETFL:
        /* only the status flags F_SETFL can change; access mode and creation flags are ignored by it */
        return freebsd_raw_syscall(SYS_fcntl, fd, F_SETFL,
                                   mldr_fcntl_flags_linux_to_freebsd(arg),
                                   0, 0, 0);
    case F_GETLK:
    case F_SETLK:
    case F_SETLKW: {
        /* Linux x86-64 struct flock: short type @0, short whence @2, off_t start @8, off_t len @16, int pid @24;
         * type RDLCK/WRLCK/UNLCK = 0/1/2 (host 1/3/2). */
        unsigned char lf[32];
        struct flock hf;
        long r;
        short lt;

        if (arg == 0)
            return -EFAULT;
        if (mldr_copyin(lf, (const void *)arg, sizeof(lf)) != 0)
            return -EFAULT;
        /* START_FCNTL_GETLK_PROBE */
        /* FCNTL-GETLK-PROBE: who reaches the GETLK writeback path, and what the
         * guest's Linux struct flock holds on the way in. The r4g71 death is a
         * SEGV_MAPERR at the writeback (mldr+0x2065e) whose fault address
         * (0x28) does not match the stack read the disassembly shows, so the
         * first question is whether this path is entered at all before the
         * crash and with what fd/cmd/arg. Bounded: the first hits print in
         * full, then every 256th, so a hot path cannot fill the log. */
        {
            static volatile unsigned int s_getlk_in_n;
            unsigned int n = __atomic_add_fetch(&s_getlk_in_n, 1,
                                                __ATOMIC_RELAXED);
            if (n <= 8u || n % 256u == 0u) {
                char cs[128];
                const char *cn = (mc != NULL)
                    ? mldr_describe_addr((uintptr_t)mc->mc_rip, cs, sizeof(cs))
                    : "no-mc";
                uint64_t w0 = 0, w1 = 0;
                int ok0 = mldr_dump_read_guarded((uintptr_t)lf, &w0);
                int ok1 = mldr_dump_read_guarded((uintptr_t)(lf + 8), &w1);
                TRAPLOG(
                    "[darling-mldr] FCNTL-GETLK-PROBE: n=%u caller=%s"
                    " fd=%ld cmd=%ld arg=0x%lx lf_ok=%d%d"
                    " lf[0..7]=0x%016llx lf[8..15]=0x%016llx\n",
                    n, cn, fd, cmd, (unsigned long)arg, ok0, ok1,
                    (unsigned long long)w0, (unsigned long long)w1);
            }
        }
        /* END_FCNTL_GETLK_PROBE */
        memset(&hf, 0, sizeof(hf));
        lt = *(short *)(lf + 0);
        /* START_FLOCK_TYPE_XLATE */
        {
            const mldr_const_xlate_entry *fe;
            size_t fi;
            hf.l_type = F_UNLCK; /* default_value(F_UNLCK) */
            for (fi = 0; fi < sizeof(mldr_xlate_flock_type) / sizeof(mldr_xlate_flock_type[0]); fi++) {
                fe = &mldr_xlate_flock_type[fi];
                if (mldr_xlate_src_value(fe) == lt) {
                    hf.l_type = mldr_xlate_dst_value(fe);
                    break;
                }
            }
        }
        /* END_FLOCK_TYPE_XLATE */
        hf.l_whence = *(short *)(lf + 2);
        hf.l_start = *(long *)(lf + 8);
        hf.l_len = *(long *)(lf + 16);
        r = freebsd_raw_syscall(SYS_fcntl, fd, hcmd, (long)&hf, 0, 0, 0);
        /* START_FCNTL_GETLK_OUT */
        /* FCNTL-GETLK-PROBE: the host struct flock as the kernel left it, and
         * the result the writeback is about to turn into the guest's flock.
         * r4g71 dies at the writeback, so the pair (what the kernel wrote,
         * what the branch is about to store) is the evidence the triage could
         * not get: it had the register file but not hf. */
        {
            static volatile unsigned int s_getlk_out_n;
            unsigned int n = __atomic_add_fetch(&s_getlk_out_n, 1,
                                                __ATOMIC_RELAXED);
            if (n <= 8u || n % 256u == 0u)
                TRAPLOG(
                    "[darling-mldr] FCNTL-GETLK-PROBE-OUT: n=%u fd=%ld"
                    " cmd=%ld r=%ld hf.l_type=%d hf.l_whence=%d"
                    " hf.l_start=%lld hf.l_len=%lld hf.l_pid=%d\n",
                    n, fd, cmd, r, (int)hf.l_type, (int)hf.l_whence,
                    (long long)hf.l_start, (long long)hf.l_len,
                    (int)hf.l_pid);
        }
        /* END_FCNTL_GETLK_OUT */
        if (r == 0 && hcmd == F_GETLK) {
            /* START_FLOCK_TYPE_REVERSE_XLATE */
            {
                const mldr_const_xlate_entry *fe;
                size_t fi;
                short linux_lt = 2; /* default UNLCK */
                for (fi = 0; fi < sizeof(mldr_xlate_flock_type) / sizeof(mldr_xlate_flock_type[0]); fi++) {
                    fe = &mldr_xlate_flock_type[fi];
                    if (mldr_xlate_dst_value(fe) == hf.l_type) {
                        linux_lt = (short)mldr_xlate_src_value(fe);
                        break;
                    }
                }
                *(short *)(lf + 0) = linux_lt;
            }
            /* END_FLOCK_TYPE_REVERSE_XLATE */
            *(short *)(lf + 2) = hf.l_whence;
            *(long *)(lf + 8) = hf.l_start;
            *(long *)(lf + 16) = hf.l_len;
            *(int *)(lf + 24) = hf.l_pid;
            if (mldr_copyout((void *)arg, lf, sizeof(lf)) != 0)
                return -EFAULT;
        }
        return r;
    }
    default:
        return -EINVAL;
    }
}

/* START_MLDR_SYSCALL_RESTART */
/* The server stops a thread with a host signal (thread_suspend, task_suspend, reading or writing
 * its registers), and XNU does not disturb the wait of a thread it stops. Both handlers carry
 * SA_RESTART, but FreeBSD still ends poll, select, kevent, nanosleep, _umtx_op, sigsuspend and
 * connect with EINTR. Such a call is entered again here, with what is left of its time. A call
 * that a signal of the guest interrupted ends as before, and so does one that a cancel of the
 * cancelation point the thread is in interrupted. */
enum mldr_wait_time { MLDR_TIME_NONE, MLDR_TIME_MS, MLDR_TIME_SPEC, MLDR_TIME_VAL, MLDR_TIME_DARWIN };

struct mldr_wait {
    enum mldr_wait_time form;   /* how the call names its timeout */
    int arg;                    /* the argument that holds it */
    int is_close;
    int is_connect;
    int fails_on_signal;        /* BSD never restarts it after a handler of the guest */
    int64_t total_ns;
    struct timespec began;
    union { struct timespec ts; struct timeval tv; } left;
};

typedef long (*mldr_call_fn)(unsigned int, long, long, long, long, long, long, mcontext_t *);

#define MLDR_NS_PER_SEC   1000000000LL

static void
mldr_wait_timed(struct mldr_wait *w, enum mldr_wait_time form, int arg)
{
    w->form = form;
    w->arg = arg;
}

/* Called before the first entry: the timeout is read while it is still the caller's. */
static void
mldr_wait_begin(struct mldr_wait *w, const long *a)
{
    if (w->form == MLDR_TIME_MS) {
        w->total_ns = (int64_t)(int)a[w->arg] * 1000000;
        if (w->total_ns <= 0)
            w->form = MLDR_TIME_NONE;
    } else if (w->form != MLDR_TIME_NONE) {
        long pair[2];
        long sec, frac;

        if (a[w->arg] == 0 || mldr_copyin(pair, (const void *)a[w->arg], sizeof(pair)) != 0) {
            w->form = MLDR_TIME_NONE;
        } else {
            sec = pair[0];
            frac = w->form == MLDR_TIME_DARWIN ? (long)(int32_t)pair[1] : pair[1];
            /* a negative value is refused before any sleep; past 30 years is for ever */
            if (sec < 0 || frac < 0 || sec >= MLDR_NS_PER_SEC || frac >= MLDR_NS_PER_SEC * 1000)
                w->form = MLDR_TIME_NONE;
            else
                w->total_ns = sec * MLDR_NS_PER_SEC + (w->form == MLDR_TIME_SPEC ? frac : frac * 1000);
        }
    }
    if (w->form != MLDR_TIME_NONE)
        clock_gettime(CLOCK_MONOTONIC, &w->began);
}

static int64_t
mldr_ns_since(const struct timespec *then)
{
    struct timespec now;

    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - then->tv_sec) * MLDR_NS_PER_SEC + (now.tv_nsec - then->tv_nsec);
}

/* Point the timeout argument at what is left, rounded up. */
static void
mldr_wait_put_left(struct mldr_wait *w, long *a)
{
    int64_t left;

    if (w->form == MLDR_TIME_NONE)
        return;
    left = w->total_ns - mldr_ns_since(&w->began);
    if (left < 0)
        left = 0;
    if (w->form == MLDR_TIME_MS) {
        a[w->arg] = (long)((left + 999999) / 1000000);
    } else if (w->form == MLDR_TIME_SPEC) {
        w->left.ts.tv_sec = left / MLDR_NS_PER_SEC;
        w->left.ts.tv_nsec = left % MLDR_NS_PER_SEC;
        a[w->arg] = (long)&w->left.ts;
    } else {
        left = (left + 999) / 1000;
        w->left.tv.tv_sec = left / 1000000;
        w->left.tv.tv_usec = left % 1000000;
        a[w->arg] = (long)&w->left.tv;
    }
}

/* connect() goes on by itself once interrupted, and a second one would only answer EALREADY. */
static long
mldr_finish_connect(int fd)
{
    struct pollfd p = { .fd = fd, .events = POLLOUT };
    int err = 0;
    socklen_t len = sizeof(err);
    long r = freebsd_raw_syscall(SYS_poll, (long)&p, 1, -1 /* no limit */, 0, 0, 0);

    if (r < 0)
        return r;
    r = freebsd_raw_syscall(SYS_getsockopt, fd, SOL_SOCKET, SO_ERROR, (long)&err, (long)&len, 0);
    return r < 0 ? r : -(long)err;
}

/*
 * purpose:  run one guest system call so that stopping the thread does not show in its result.
 * input:    once - the dispatcher; a - the guest's arguments; w - what the call is; h - counters.
 * output:   what the dispatcher returns (host errno).
 * A guest signal between the last check and the entry of a repeated call is handled but does not
 * end the sleep, as with one that lands just before the guest's first entry.
 */
static long
mldr_call_through_stops(mldr_call_fn once, unsigned int nr, long *a, mcontext_t *mc,
                        const struct mldr_sigstk_hdr *h, struct mldr_wait *w)
{
    uint64_t start, last, now;
    int connecting = 0;
    long r;

    mldr_wait_begin(w, a);
    start = last = mldr_counts_of(h);
    r = once(nr, a[0], a[1], a[2], a[3], a[4], a[5], mc);
    while (r == -EINTR) {
        now = mldr_counts_of(h);
        if (!elfcalls_cut_short_by_server(start, last, now))
            break;
        last = now;
        if (w->is_close)
            return 0; /* the descriptor is gone already */
        if (h->cancel_armed)
            break;    /* the cancel counts with the server's signals, but what it ends stays ended */
        if (w->is_connect || connecting) {
            connecting = 1;
            r = mldr_finish_connect((int)a[0]);
            continue;
        }
        mldr_wait_put_left(w, a);
        if (w->fails_on_signal && (uint32_t)mldr_counts_of(h) != (uint32_t)start)
            return -EINTR;
        r = once(nr, a[0], a[1], a[2], a[3], a[4], a[5], mc);
    }
    return r;
}

/* Fill w for a Linux call. 0 for a call that needs none of this, which then costs nothing extra:
 * it never sleeps, or it is one of the reads and writes FreeBSD restarts itself under SA_RESTART,
 * on the path of every server call. A call not named here is taken to need it. */
static int
mldr_linux_wait_of(unsigned int nr, const long *a, struct mldr_wait *w)
{
    switch (nr) {
    case LINUX_SYS_clock_gettime:
    case LINUX_SYS_gettimeofday:
    case LINUX_SYS_getpid:
    case LINUX_SYS_getppid:
    case LINUX_SYS_gettid:
    case LINUX_SYS_mmap:
    case LINUX_SYS_munmap:
    case LINUX_SYS_mprotect:
    case LINUX_SYS_lseek:
    case LINUX_SYS_sched_yield:
    case LINUX_SYS_rt_sigprocmask:
    case LINUX_SYS_read:
    case LINUX_SYS_write:
    case LINUX_SYS_readv:
    case LINUX_SYS_writev:
    case LINUX_SYS_pread64:
    case LINUX_SYS_pwrite64:
    case LINUX_SYS_sendmsg:
    case LINUX_SYS_recvmsg:
    case LINUX_SYS_sendto:
    case LINUX_SYS_recvfrom:
        return 0;
    case LINUX_SYS_close:
        w->is_close = 1;
        break;
    case LINUX_SYS_connect:
        w->is_connect = 1;
        break;
    case LINUX_SYS_poll:
        mldr_wait_timed(w, MLDR_TIME_MS, 2);
        w->fails_on_signal = 1;
        break;
    case LINUX_SYS_epoll_wait:
        mldr_wait_timed(w, MLDR_TIME_MS, 3);
        w->fails_on_signal = 1;
        break;
    case LINUX_SYS_select:
        mldr_wait_timed(w, MLDR_TIME_VAL, 4);
        w->fails_on_signal = 1;
        break;
    case LINUX_SYS_pselect6:
        mldr_wait_timed(w, MLDR_TIME_SPEC, 4);
        w->fails_on_signal = 1;
        break;
    case LINUX_SYS_ppoll:
    case LINUX_SYS_rt_sigtimedwait:
        mldr_wait_timed(w, MLDR_TIME_SPEC, 2);
        w->fails_on_signal = 1;
        break;
    case LINUX_SYS_nanosleep:
        mldr_wait_timed(w, MLDR_TIME_SPEC, 0);
        w->fails_on_signal = 1;
        break;
    case LINUX_SYS_clock_nanosleep:
        if ((a[1] & TIMER_ABSTIME) == 0)
            mldr_wait_timed(w, MLDR_TIME_SPEC, 2);
        w->fails_on_signal = 1;
        break;
    case LINUX_SYS_rt_sigsuspend:
        w->fails_on_signal = 1;
        break;
    case LINUX_SYS_futex: {
        /* FUTEX_WAIT counts from now, FUTEX_WAIT_BITSET names a point in time */
        long op = a[1] & ~(mldr_futex_named("LINUX_FUTEX_PRIVATE_FLAG") |
                           mldr_futex_named("LINUX_FUTEX_CLOCK_REALTIME"));

        if (op == mldr_futex_named("LINUX_FUTEX_WAIT"))
            mldr_wait_timed(w, MLDR_TIME_SPEC, 3);
        break;
    }
    default:
        break;
    }
    return 1;
}

static int
mldr_macos_wait_of(unsigned int nr, struct mldr_wait *w)
{
    switch (nr) {
    case MACOS_SYS_exit:
    case MACOS_SYS_fork:
    case MACOS_SYS_getpid:
    case MACOS_SYS_getppid:
    case MACOS_SYS_mmap:
    case MACOS_SYS_munmap:
    case MACOS_SYS_mprotect:
    case MACOS_SYS_lseek:
    case MACOS_SYS_gettimeofday:
    case MACOS_SYS_sigprocmask:
    case MACOS_SYS_read:
    case MACOS_SYS_write:
    case MACOS_SYS_readv:
    case MACOS_SYS_writev:
    case MACOS_SYS_send:
    case MACOS_SYS_recv:
    case MACOS_SYS_sendto:
        return 0;
    case MACOS_SYS_close:
        w->is_close = 1;
        break;
    case MACOS_SYS_connect:
        w->is_connect = 1;
        break;
    case MACOS_SYS_select:
        mldr_wait_timed(w, MLDR_TIME_DARWIN, 4);
        w->fails_on_signal = 1;
        break;
    default:
        break;
    }
    return 1;
}

static long
dispatch_macos_bsd_syscall(unsigned int macos_nr,
                           long a1, long a2, long a3,
                           long a4, long a5, long a6, mcontext_t *mc,
                           const struct mldr_sigstk_hdr *h)
{
    struct mldr_wait w = { .form = MLDR_TIME_NONE };
    long a[6] = { a1, a2, a3, a4, a5, a6 };

    if (h == NULL || !mldr_macos_wait_of(macos_nr, &w))
        return dispatch_macos_bsd_syscall_once(macos_nr, a1, a2, a3, a4, a5, a6, mc);
    return mldr_call_through_stops(dispatch_macos_bsd_syscall_once, macos_nr, a, mc, h, &w);
}

static long
mldr_linux_syscall(unsigned int linux_nr,
                   long a1, long a2, long a3,
                   long a4, long a5, long a6,
                   mcontext_t *mc, const struct mldr_sigstk_hdr *h)
{
    struct mldr_wait w = { .form = MLDR_TIME_NONE };
    long a[6] = { a1, a2, a3, a4, a5, a6 };

    if (h == NULL || !mldr_linux_wait_of(linux_nr, a, &w))
        return dispatch_linux_syscall_host_errno(linux_nr, a1, a2, a3, a4, a5, a6, mc);
    return mldr_call_through_stops(dispatch_linux_syscall_host_errno, linux_nr, a, mc, h, &w);
}
/* END_MLDR_SYSCALL_RESTART */

/*
 * purpose:  Entry point for every raw Linux-ABI syscall of the guest. The cases above run FreeBSD syscalls and
 *           so produce FreeBSD errno values; the guest compares what it gets against Linux numbers, where
 *           EAGAIN is 11 (not 35), ETIMEDOUT 110 (not 60), ENOTEMPTY 39 (not 66) and so on. Translate every
 *           error here, once, through the shared table, instead of case by case.
 * input:    as dispatch_linux_syscall_host_errno.
 * output:   retval, or -(Linux errno) on error.
 */
static long
dispatch_linux_syscall(unsigned int linux_nr,
                       long a1, long a2, long a3,
                       long a4, long a5, long a6,
                       mcontext_t *mc, const struct mldr_sigstk_hdr *h)
{
    long r = mldr_linux_syscall(linux_nr, a1, a2, a3, a4, a5, a6, mc, h);

    if (r < 0 && r > -4096)
        r = -(long)bsdos_errno_host_to_guest((int)-r);
    return r;
}

/* ── raw-Linux-syscall trampoline patching (dyld load-time, #198) ─────────── */

/*
 * Every genuine `syscall` instruction found in the upstream dyld overlay
 * binary (confirmed by scanning artefacts/darling-overlay/usr/lib/dyld's
 * x86_64 slice section-by-section — the only two hits inside an EXEC
 * section that aren't just a CALL rel32's displacement bytes) belongs to
 * one of exactly two fixed byte sequences. SIGSYS cannot reliably intercept
 * either: most low Linux syscall numbers collide with real, implemented
 * FreeBSD syscalls at the same number (e.g. Linux rt_sigprocmask=14 vs.
 * FreeBSD's COMPAT_FREEBSD11 mknod=14; Linux rt_sigreturn=15 vs. FreeBSD
 * chmod=15) — the FreeBSD kernel recognises the number and just runs its
 * own syscall with garbage arguments, and SIGSYS never fires at all.
 *
 * Both sequences are 2-byte-aligned around their `syscall` (0F 05) opcode,
 * which is the same length as `ud2` (0F 0B) — an in-place, no-relocation
 * rewrite that unconditionally raises #UD/SIGILL instead, regardless of
 * whether FreeBSD thinks the number is valid.
 */
static const uint8_t SIG_GENERIC_THUNK[] = {
    0x8b, 0x44, 0x24, 0x08,   /* mov eax, [rsp+8]  (reload syscall nr) */
    0x49, 0x89, 0xca,         /* mov r10, rcx      (syscall-ABI reg fixup) */
    0x0f, 0x05,               /* syscall */
    0xc3                      /* ret */
};
#define SIG_GENERIC_THUNK_SYSCALL_OFF 7

static const uint8_t SIG_SIGRETURN_TRAMP[] = {
    0xb8, 0x0f, 0x00, 0x00, 0x00, /* mov eax, 15  (Linux __NR_rt_sigreturn) */
    0x0f, 0x05                    /* syscall */
};
#define SIG_SIGRETURN_TRAMP_SYSCALL_OFF 5

/*
 * Control #65: the addresses at which patch_one_signature planted its own
 * `ud2`. sigill_handler uses this to tell a ud2 THIS loader planted (a
 * raw-syscall site to dispatch) from a ud2 that was already in the image — a
 * genuine `__builtin_trap()`, e.g. libsystem_platform's os_unfair_lock /
 * os_once abort routines, which must crash honestly rather than be dispatched
 * as a raw syscall with a garbage rax.
 */
#define MLDR_MAX_UD2_SITES 64
static uintptr_t _mldr_ud2_sites[MLDR_MAX_UD2_SITES];
static int _mldr_ud2_site_count = 0;

#if defined(__x86_64__)
/* How far sigill_handler has yet to move the rip of the trap frame at the top of
 * the signal stack. A signal that found the guest about to execute a ud2 has the
 * same rip and nothing pending, hence the look at what raised the frame. */
static int
mldr_trap_rip_pending(const ucontext_t *frame)
{
    const struct sigframe *sf =
        (const struct sigframe *)((const char *)frame - offsetof(struct sigframe, sf_uc));
    int code = sf->sf_si.si_code;
    if (sf->sf_si.si_signo != SIGILL || code == SI_USER || code == SI_QUEUE || code == SI_LWP)
        return 0;
    for (int i = 0; i < _mldr_ud2_site_count; i++)
        if (_mldr_ud2_sites[i] == (uintptr_t)frame->uc_mcontext.mc_rip)
            return 2;
    return 0;
}
#endif


/*
 * purpose:  Find and rewrite one fixed byte signature's `syscall` opcode to
 *           `ud2` within [base, base+size).
 * input:    base/size — byte range to scan; sig/sig_len — exact bytes to
 *           match; syscall_off — offset of the 0F 05 within sig;
 *           name — used only for the "matched more than once" warning.
 * output:   number of sites patched (0, 1, or more)
 * sideEffects: writes 2 bytes per match; logs to stderr if match count > 1
 *              (a single dyld build is expected to contain each trampoline
 *              exactly once — more suggests the signature now also matches
 *              unrelated code, which needs a human look, not silent action).
 */
static size_t
patch_one_signature(uint8_t *base, size_t size,
                     const uint8_t *sig, size_t sig_len, size_t syscall_off,
                     const char *name)
{
    size_t found = 0;

    if (size < sig_len) {
        return 0;
    }

    for (size_t i = 0; i + sig_len <= size; i++) {
        if (memcmp(base + i, sig, sig_len) == 0) {
            base[i + syscall_off]     = 0x0f;
            base[i + syscall_off + 1] = 0x0b; /* ud2 */
            if (_mldr_ud2_site_count < MLDR_MAX_UD2_SITES)
                _mldr_ud2_sites[_mldr_ud2_site_count++] =
                    (uintptr_t)(base + i + syscall_off);
            found++;
        }
    }

    if (found > 1) {
        fprintf(stderr,
            "[darling-mldr] patch_linux_raw_syscalls: signature '%s' matched"
            " %zu times (expected 0 or 1) — this dyld build may need a new"
            " signature, or something unrelated is being patched\n",
            name, found);
    }

    return found;
}

void
mldr_register_image_mapping(void *base, size_t size, int fd, bool executable, const char *name)
{
#if defined(__x86_64__)
	if (name != NULL) {
		/* Register with a caller-supplied name (e.g. dyld, whose fd is
		 * already closed by the time registration runs, so F_KINFO cannot
		 * resolve the path). The name is used for MLDR_TRAP_AT matching
		 * and address resolution. */
		if (_mldr_image_count < MLDR_MAX_IMAGES) {
			struct mldr_image *img = &_mldr_images[_mldr_image_count++];
			img->base = (uintptr_t)base;
			img->size = size;
			snprintf(img->name, sizeof(img->name), "%s%s",
			         name, executable ? "" : " (data)");
		}
		if (executable)
			mldr_plant_traps((uintptr_t)base, size, name);
	} else {
		mldr_note_mapping(base, size, fd, executable);
	}
#else
	(void)base; (void)size; (void)fd; (void)executable; (void)name;
#endif
}

void
mldr_patch_linux_raw_syscalls(void *base, size_t size, const char *image_name)
{
    uintptr_t page_start = (uintptr_t)base & ~((uintptr_t)MLDR_PATCH_PAGE_SIZE - 1);
    uintptr_t page_end   = ((uintptr_t)base + size + MLDR_PATCH_PAGE_SIZE - 1)
                           & ~((uintptr_t)MLDR_PATCH_PAGE_SIZE - 1);
    size_t map_len = (size_t)(page_end - page_start);

    if (mprotect((void *)page_start, map_len,
                  PROT_READ | PROT_WRITE | PROT_EXEC) < 0) {
        fprintf(stderr,
            "[darling-mldr] patch_linux_raw_syscalls: mprotect(RWX) failed: %s"
            " — raw Linux syscalls in this segment stay on the broken"
            " SIGSYS-collision path\n", strerror(errno));
        return;
    }

    size_t n1 = patch_one_signature((uint8_t *)base, size,
        SIG_GENERIC_THUNK, sizeof(SIG_GENERIC_THUNK),
        SIG_GENERIC_THUNK_SYSCALL_OFF, "generic-thunk");
    size_t n2 = patch_one_signature((uint8_t *)base, size,
        SIG_SIGRETURN_TRAMP, sizeof(SIG_SIGRETURN_TRAMP),
        SIG_SIGRETURN_TRAMP_SYSCALL_OFF, "sigreturn-trampoline");

    if (n1 || n2) {
        if (mldr_trap_log_enabled)
            fprintf(stderr,
                "[darling-mldr] patched raw-syscall trampolines to ud2:"
                " generic-thunk=%zu sigreturn-tramp=%zu\n", n1, n2);
    } else if (size > MLDR_PATCH_PAGE_SIZE) {
        /*
         * Both signatures are exact byte matches against known dyld and
         * libsystem_kernel builds (see #198: a naive scan for bare `0F 05`
         * false-positives on unrelated code, e.g. the trailing bytes of
         * `CALL rel32`, so only the two fixed signatures are checked).
         *
         * A missing match is significant only for the images that are required
         * to carry these trampolines — dyld and the guest's libsystem_kernel —
         * where it means their raw Linux-ABI syscalls silently fall back to
         * the broken SIGSYS-collision path (see this file's header comment).
         * Every other dylib normally has no trampoline of its own, so those
         * mappings are reported only under MLDR_LOG_MAPPINGS instead of once
         * per process for whichever unrelated mapping happened to be scanned
         * first.
         */
        const char *iname = image_name ? mldr_basename(image_name) : NULL;
        int required = iname != NULL &&
            (strcmp(iname, "libsystem_kernel.dylib") == 0 ||
             strcmp(iname, "dyld") == 0);
        int verbose = mldr_log_mappings();

        if (required || verbose)
            fprintf(stderr,
                "[darling-mldr] patch_linux_raw_syscalls: no known raw-syscall"
                " trampoline signature matched in %s (%zu-byte executable"
                " mapping at %p) — if this image makes raw Linux-ABI syscalls,"
                " they will silently run as FreeBSD syscalls under Linux"
                " numbers instead of failing (see freebsd_syscall_trap.c's"
                " file header)%s\n",
                iname ? iname : "<unknown>", size, base,
                verbose ? "" :
                "; MLDR_LOG_MAPPINGS=1 reports every executable mapping");
    }

    if (mprotect((void *)page_start, map_len, PROT_READ | PROT_EXEC) < 0) {
        fprintf(stderr,
            "[darling-mldr] patch_linux_raw_syscalls: mprotect(restore R-X)"
            " failed: %s\n", strerror(errno));
    }
}
#endif /* __x86_64__ */

/* START_SENT_SIGNAL */
/* What a process or a thread sends arrives in the handler mldr has for the faults and
 * the traps of the same number, and is not one of them. */
static int
mldr_signal_was_sent(const siginfo_t *info)
{
    return info->si_code == SI_USER || info->si_code == SI_QUEUE || info->si_code == SI_LWP;
}
/* END_SENT_SIGNAL */

/* START_SENT_TRAP_SIGNAL */
/* SIGILL and SIGSYS are mldr's system call traps, so one that a process or a thread
 * sent arrives in the same handler, where it would run a call nobody made.
 * output: 1 when info says the signal was sent; it has then been given to the guest,
 * discarded or left to kill the process, and the caller returns. */
static int
mldr_trap_signal_was_sent(int signo, siginfo_t *info, void *uctx_void)
{
    if (!mldr_signal_was_sent(info))
        return 0;
    if (mldr_sat_guest_disposition(signo) != (void *)SIG_IGN &&
        !mldr_sat_chain_fatal(signo, info, uctx_void)) {
        struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
        sigaction(signo, &sa_dfl, NULL);
        raise(signo);
    }
    return 1;
}
/* END_SENT_TRAP_SIGNAL */

/* ── SIGSYS handler ────────────────────────────────────────────────────────── */

/*
 * purpose:  SA_SIGINFO SIGSYS handler — intercepts macOS `syscall` instructions.
 *
 *           On FreeBSD:
 *             - mc_rip is already advanced past the syscall instruction.
 *             - mc_rax has been overwritten with ENOSYS by the kernel.
 *             - Argument registers (rdi, rsi, rdx, r10, r8, r9) are intact.
 *             - The original eax is recovered by scanning backward from rip
 *               for B8 (MOV EAX, imm32) with a valid macOS class byte.
 *
 * input:    signo — SIGSYS
 *           info  — siginfo_t
 *           uctx  — ucontext_t* with saved register state
 * output:   (none — modifies *uctx in place)
 * sideEffects: executes the translated syscall or Mach RPC; may write to
 *              stderr; terminates process only for truly unrecognised classes.
 */
/* exit-attribution diagnostic (DARLING_TRAP_LOG only): ring of the last
 * guest syscalls seen by the SIGSYS handler (raw eax, trapping rip, the
 * return address at [rsp]). Dumped just before exit/kill/abort_with_payload
 * so the caller of the guest's termination is named. Racy by design. */
#define MLDR_SYSRING_N 32
static struct { unsigned int eax; unsigned long rip, ret; } mldr_sysring[MLDR_SYSRING_N];
static unsigned long mldr_sysring_n;

static void
mldr_sysring_dump(const char *why, unsigned int eax, long a1)
{
    mldr_tlog(why, (long)eax, a1);
    unsigned long n = mldr_sysring_n;
    for (unsigned long i = n > MLDR_SYSRING_N ? n - MLDR_SYSRING_N : 0; i < n; i++) {
        unsigned long k = i % MLDR_SYSRING_N;
        mldr_tlogx("ring-rip", (const void *)mldr_sysring[k].rip, (long)mldr_sysring[k].eax);
        mldr_tlogx("ring-ret", (const void *)mldr_sysring[k].ret, (long)mldr_sysring[k].eax);
    }
}

static void
sigsys_handler_inner(int signo, siginfo_t *info, void *uctx_void,
                     const struct mldr_sigstk_hdr *h)
{
    if (mldr_trap_signal_was_sent(signo, info, uctx_void))
        return;

    ucontext_t *uctx = (ucontext_t *)uctx_void;

    /* exit-caller logging slice: handler entry — did this thread ever get
     * here, and does the handler ever return? */
    if (mldr_trap_log_enabled && mldr_trap_log_handlers)
        mldr_tlog("SIGSYS ENTER", (long)(uintptr_t)uctx, 0);

#if defined(__x86_64__)
    mcontext_t *mc = &uctx->uc_mcontext;

    /* Recover the original macOS syscall number from instruction bytes
     * (or, for variadic wrappers, from the saved stack — see the function). */
    const uint8_t *rip = (const uint8_t *)(uintptr_t)mc->mc_rip;
    const uint8_t *rsp = (const uint8_t *)(uintptr_t)mc->mc_rsp;
    uint32_t raw_eax = recover_macos_syscall_nr(rip, rsp);

    if (raw_eax == 0) {
        /* Could not recover — dump 16 bytes before rip for diagnosis */
        TRAPLOG(
            "[darling-mldr] SIGSYS: cannot recover syscall nr at rip=0x%llx\n"
            "  bytes[-16..+1]:",
            (unsigned long long)mc->mc_rip);
        for (int i = -16; i <= 1; i++) {
            TRAPLOG(" %02x", (unsigned)rip[i]);
        }
        TRAPLOG("\n");
        if (mldr_trap_log_enabled && mldr_trap_log_handlers)
            mldr_tlog("SIGSYS RE-RAISE(recover-fail)", (long)mc->mc_rip, 0);
        struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
        sigaction(SIGSYS, &sa_dfl, NULL);
        raise(SIGSYS);
        return;
    }

    /* Argument registers are always intact (rdi, rsi, rdx, r10, r8, r9) */
    long a1 = (long)mc->mc_rdi;
    long a2 = (long)mc->mc_rsi;
    long a3 = (long)mc->mc_rdx;
    long a4 = (long)mc->mc_r10;
    long a5 = (long)mc->mc_r8;
    long a6 = (long)mc->mc_r9;

    /* Read the first stack argument from the Mach-O caller's stack.
     * Under System V AMD64 ABI, [rsp+0] holds the return address pushed by
     * the `call` instruction, so the first stack-passed argument lives at
     * [rsp+8].  This is used by Mach traps that have more than 6 arguments:
     *   mach_msg_trap (-31):      arg7 = rcv_msg   at [rsp+8]
     *   mach_msg_overwrite (-32): arg7 = priority  at [rsp+8] */
    uintptr_t stack_arg1 = *((const uintptr_t *)(uintptr_t)(mc->mc_rsp + 8));

    long ret;
    bool linux_abi_retval = false;

    if (mldr_trap_log_enabled && mldr_trap_log_handlers) {
        unsigned long k = mldr_sysring_n++ % MLDR_SYSRING_N;
        mldr_sysring[k].eax = raw_eax;
        mldr_sysring[k].rip = (unsigned long)mc->mc_rip;
        mldr_sysring[k].ret = *(const unsigned long *)(uintptr_t)mc->mc_rsp;
        unsigned int nr = raw_eax & 0x00FFFFFFu;
        if ((raw_eax & MACOS_BSD_CLASS_MASK) == MACOS_BSD_CLASS &&
            (nr == 1 || nr == 37 || nr == 521))
            mldr_sysring_dump("EXIT-SYSCALL", raw_eax, a1);
    }

    if ((raw_eax & MACOS_BSD_CLASS_MASK) == MACOS_BSD_CLASS) {
        /* ── macOS BSD syscall (class 0x02000000) ──────────────────── */
        unsigned int macos_nr = MACOS_BSD_NR(raw_eax);
        ret = dispatch_macos_bsd_syscall(macos_nr, a1, a2, a3, a4, a5, a6, mc, h);
    } else if ((int32_t)raw_eax < 0 && (raw_eax & MACOS_BSD_CLASS_MASK) == 0xFF000000u) {
        /* ── macOS Mach trap (negative eax, upper byte = 0xFF) ────────
         *   e.g. task_self_trap = -28 = 0xFFFFFFE4, stored in uint32_t.
         *   We interpret as int32_t to pass the negative trap number. */
        int trap_nr = (int32_t)raw_eax;
        ret = dispatch_mach_trap(trap_nr, a1, a2, a3, a4, a5, a6, stack_arg1);
    } else if (raw_eax != 0 && raw_eax < 1024) {
        /* ── raw Linux-ABI syscall (#198, upstream dyld overlay binary) ──
         * Only reachable for raw-Linux syscall sites NOT covered by
         * mldr_patch_linux_raw_syscalls's two known signatures (patched
         * sites raise SIGILL instead, handled by sigill_handler below).
         * Kept as a fallback since it still works correctly for any
         * MOV EAX,imm32 site whose immediate happens not to collide with a
         * real FreeBSD syscall number. */
        ret = dispatch_linux_syscall(raw_eax, a1, a2, a3, a4, a5, a6, mc, h);
        linux_abi_retval = true;
    } else {
        /* Unknown syscall class — log and re-raise as default signal */
        TRAPLOG(
            "[darling-mldr] SIGSYS: unhandled syscall class 0x%02x (raw_eax=0x%08x)"
            " at rip=0x%llx\n",
            (raw_eax >> 24) & 0xff, raw_eax,
            (unsigned long long)mc->mc_rip);
        if (mldr_trap_log_enabled && mldr_trap_log_handlers)
            mldr_tlog("SIGSYS RE-RAISE(unknown-class)", (long)raw_eax,
                      (long)mc->mc_rip);
        struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
        sigaction(SIGSYS, &sa_dfl, NULL);
        raise(SIGSYS);
        return;
    }

    /* Write result back.  FreeBSD has already advanced rip past syscall;
     * we must NOT adjust rip further.
     *
     * macOS ABI (BSD syscalls + Mach traps) on error: carry flag set,
     * rax = errno (positive). On success: carry cleared, rax = retval.
     *
     * Linux raw-syscall ABI (dispatch_linux_syscall's own contract): rax =
     * retval directly, negative rax IS -errno already — no carry flag.
     * Mixing the two up here was a latent, never-exercised bug: this branch
     * used to always apply the macOS carry-flag encoding, which is wrong
     * for the Linux class. */
    if (linux_abi_retval) {
        mc->mc_rax = (uint64_t)ret;
    } else if (ret < 0) {
        mc->mc_rax = (uint64_t)(long)(-ret); /* positive errno */
        mc->mc_rflags |= 0x1ULL;             /* set carry flag */
    } else {
        mc->mc_rax = (uint64_t)ret;
        mc->mc_rflags &= ~0x1ULL;            /* clear carry flag */
    }
    /* rip is already past the syscall — no mc_rip adjustment needed */
    if (mldr_trap_log_enabled && mldr_trap_log_handlers)
        mldr_tlog("SIGSYS LEAVE", (long)mc->mc_rax, 0);

#elif defined(__aarch64__)
    /*
     * aarch64 macOS syscall ABI (XNU):
     *   x16 = 0x2000000 | bsd_nr  (BSD class), or negative Mach trap number.
     *   x0..x5 = args 1-6.
     *   svc #0x80 — the trap instruction.
     *
     * FreeBSD SIGSYS delivery on aarch64:
     *   mc_gpregs.gp_elr is already advanced past the svc instruction.
     *   mc_gpregs.gp_x[16] is intact — NOT overwritten by the kernel.
     *   mc_gpregs.gp_x[0..5] hold the argument registers (intact).
     *   Stack arg7: [sp+0] — no return address slot (LR lives in gp_lr).
     *
     * Error return (macOS ABI):
     *   CPSR carry (bit 29 of gp_spsr) set → x0 = positive errno.
     *   Carry clear → x0 = return value.
     */
    mcontext_t *mc = &uctx->uc_mcontext;

    /* x16 holds the intact macOS syscall class+number */
    uint32_t raw_x16 = (uint32_t)mc->mc_gpregs.gp_x[16];

    long a1 = (long)mc->mc_gpregs.gp_x[0];
    long a2 = (long)mc->mc_gpregs.gp_x[1];
    long a3 = (long)mc->mc_gpregs.gp_x[2];
    long a4 = (long)mc->mc_gpregs.gp_x[3];
    long a5 = (long)mc->mc_gpregs.gp_x[4];
    long a6 = (long)mc->mc_gpregs.gp_x[5];

    /* Stack arg7: [sp+0] — no return-address slot on aarch64 */
    uintptr_t stack_arg1 = *((const uintptr_t *)(uintptr_t)mc->mc_gpregs.gp_sp);

    long ret;

    if ((raw_x16 & MACOS_BSD_CLASS_MASK) == MACOS_BSD_CLASS) {
        /* ── macOS BSD syscall (class 0x02000000) ──────────────────── */
        unsigned int macos_nr = MACOS_BSD_NR(raw_x16);
        ret = dispatch_macos_bsd_syscall(macos_nr, a1, a2, a3, a4, a5, a6, mc, h);
    } else if ((int32_t)raw_x16 < 0 && (raw_x16 & MACOS_BSD_CLASS_MASK) == 0xFF000000u) {
        /* ── macOS Mach trap (negative x16, upper byte = 0xFF) ────────
         *   e.g. task_self_trap = -28 = 0xFFFFFFE4 in low 32 bits of x16. */
        int trap_nr = (int32_t)raw_x16;
        ret = dispatch_mach_trap(trap_nr, a1, a2, a3, a4, a5, a6, stack_arg1);
    } else {
        /* Unknown syscall class — log and re-raise as default signal */
        TRAPLOG(
            "[darling-mldr] SIGSYS(aarch64): unhandled class 0x%02x"
            " (x16=0x%08x) at elr=0x%llx\n",
            (raw_x16 >> 24) & 0xff, raw_x16,
            (unsigned long long)mc->mc_gpregs.gp_elr);
        struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
        sigaction(SIGSYS, &sa_dfl, NULL);
        raise(SIGSYS);
        return;
    }

    /* Write result back.
     * macOS ABI on error: carry flag (bit 29 of CPSR/SPSR) set, x0 = errno.
     * On success: carry cleared, x0 = return value.
     * gp_elr already advanced past svc — no adjustment needed. */
    if (ret < 0) {
        mc->mc_gpregs.gp_x[0] = (uint64_t)(long)(-ret); /* positive errno */
        mc->mc_gpregs.gp_spsr |= (1u << 29);              /* set CPSR carry */
    } else {
        mc->mc_gpregs.gp_x[0] = (uint64_t)ret;
        mc->mc_gpregs.gp_spsr &= ~(1u << 29);             /* clear CPSR carry */
    }
#else
    (void)uctx;
    struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
    sigaction(SIGSYS, &sa_dfl, NULL);
    raise(SIGSYS);
#endif
}

#if defined(__x86_64__)
/* ── SIGILL handler (patched raw-Linux-syscall trampolines, #198) ─────────── */

/* Control #65: the honest crash path, defined further down; sigill_handler
 * hands a genuine (non-patched) ud2 to it. */
static void crash_debug_handler(int signo, siginfo_t *info, void *uctx_void);

/*
 * purpose:  DARLING_TRAP_LOG diagnostic: for a trapped Linux syscall that takes
 *           a path, print the path the guest passed ("[traplog] path nr=<n>
 *           <string>"). The ENTER/LEAVE lines carry the number and result but
 *           no arguments, so a failing lookup could not be told from a missing
 *           file. Up to 200 bytes; the read is guarded, so a bad pointer ends
 *           the string instead of faulting inside the handler.
 * input:    nr — Linux syscall number; a1, a2 — the first two arguments.
 * sideEffects: write(2) on stderr when DARLING_TRAP_LOG is set; nothing else.
 */
static void
mldr_path_log(unsigned int nr, long a1, long a2)
{
    char buf[256];
    long path;
    int o;

    if (!mldr_trap_log_enabled || !mldr_trap_log_handlers)
        return;
    switch (nr) {
    case 2: case 4: case 6: case 21: case 89:       /* open stat lstat access readlink */
        path = a1;
        break;
    case 257: case 262: case 267: case 269:         /* openat newfstatat readlinkat faccessat */
        path = a2;
        break;
    default:
        return;
    }
    memcpy(buf, "[traplog] path nr=", 18);
    o = 18;
    {
        char d[8];
        int n = 0;
        unsigned int v = nr;

        do { d[n++] = (char)('0' + v % 10); v /= 10; } while (v != 0 && n < 8);
        while (n > 0)
            buf[o++] = d[--n];
    }
    buf[o++] = ' ';
    for (int i = 0; i < 200; i++) {
        uint64_t w = 0;

        if (!mldr_dump_read_guarded((uintptr_t)path + (uintptr_t)i, &w))
            break;
        if ((char)w == 0)
            break;
        buf[o++] = ((char)w >= 0x20 && (char)w < 0x7f) ? (char)w : '?';
    }
    buf[o++] = '\n';
    (void)!write(2, buf, (size_t)o);
}

/*
 * purpose:  SA_SIGINFO SIGILL handler — catches the `ud2` we wrote into
 *           dyld's raw-Linux-syscall trampolines (see
 *           mldr_patch_linux_raw_syscalls) and dispatches them, since the
 *           corresponding SIGSYS path can't be trusted: most low Linux
 *           syscall numbers collide with real, implemented FreeBSD
 *           syscalls, so the kernel runs its own syscall instead of ever
 *           raising SIGSYS for them.
 *
 *           Unlike SIGSYS, FreeBSD delivers #UD with mc_rip pointing AT the
 *           faulting instruction (the CPU never executed it), and nothing
 *           is clobbered — this is a real illegal-instruction fault, not a
 *           syscall trap. By construction (see the two signatures in
 *           mldr_patch_linux_raw_syscalls), rax already holds the intended
 *           Linux syscall number and rdi/rsi/rdx/r10/r8/r9 already hold its
 *           arguments — exactly what the trampoline's own preceding
 *           instructions set up before reaching the (now-patched) opcode.
 *
 * input:    signo — SIGILL; info — siginfo_t; uctx — ucontext_t*
 * output:   (none — modifies *uctx in place)
 * sideEffects: executes the translated syscall; advances rip past the
 *              2-byte ud2 (which, unlike SIGSYS's syscall, was never
 *              actually executed by the CPU); re-raises as the default
 *              action for any #UD that isn't one of our own patches.
 */
/* Step 56 residual-path diagnostics (DARLING_SIG65_COUNT set). Per thread (slot = tid & 63, no TLS: guest threads rewrite fsbase): sigill_handler
 * depth, signal 65+ trampoline depth, and sequence numbers of the last emulated ud2 (rip += 2) and of the last signal 65+ entry. A duplicate
 * (Step 56 branch) records si_addr - rip, whether sigill_handler is nested on the thread, whether a signal 65+ handler is running on the
 * thread, and whether the thread entered a signal 65+ handler after its last emulation. Fixed array claimed by one atomic add; no locks,
 * stdio or malloc in the handler. The histogram is written at exit (mldr_guest_exit, atexit) with write(2). */
#define MLDR_DUPREC_MAX 256
struct mldr_duprec { long delta; unsigned long long ns, gap_ns; long tid; int si_code, si_pid; unsigned char nested, sig65_active, sig65_since_emu, valid; };
static struct mldr_duprec mldr_duprecs[MLDR_DUPREC_MAX];
static volatile unsigned long mldr_duprec_n;
static volatile int mldr_sigill_depth[64];
static volatile int mldr_sig65_depth[64];
static volatile unsigned long mldr_emu_seq[64], mldr_sig65_seq[64];
static volatile unsigned long long mldr_emu_ns[64];   /* CLOCK_MONOTONIC ns of the last emulation on the thread */

static unsigned long long
mldr_dupdiag_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}
static volatile unsigned long mldr_dupdiag_seq;
static int mldr_dupdiag_on = -1;

static int
mldr_dupdiag_enabled(void)
{
    if (mldr_dupdiag_on < 0)
        mldr_dupdiag_on = darling_env_switch("DARLING_SIG65_COUNT");
    return mldr_dupdiag_on;
}

static long mldr_dupdiag_last_tid;   /* racy: only for the record just made by the caller's thread, see mldr_dupdiag_record */
static int
mldr_dupdiag_slot(void)
{
    long ht = 0;
    freebsd_raw_syscall(SYS_thr_self, (long)&ht, 0, 0, 0, 0, 0);
    mldr_dupdiag_last_tid = ht;
    return (int)(ht & 63);
}

void
mldr_dupdiag_sig65_enter(void)
{
    int slot;
    if (!mldr_dupdiag_enabled())
        return;
    slot = mldr_dupdiag_slot();
    __atomic_add_fetch(&mldr_sig65_depth[slot], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&mldr_sig65_seq[slot], __atomic_add_fetch(&mldr_dupdiag_seq, 1, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
}

void
mldr_dupdiag_sig65_leave(void)
{
    if (!mldr_dupdiag_enabled())
        return;
    __atomic_sub_fetch(&mldr_sig65_depth[mldr_dupdiag_slot()], 1, __ATOMIC_RELAXED);
}

static void
mldr_dupdiag_emulated(void)
{
    if (!mldr_dupdiag_enabled())
        return;
    int slot = mldr_dupdiag_slot();
    __atomic_store_n(&mldr_emu_seq[slot], __atomic_add_fetch(&mldr_dupdiag_seq, 1, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
    __atomic_store_n(&mldr_emu_ns[slot], mldr_dupdiag_now(), __ATOMIC_RELAXED);
}

static void
mldr_dupdiag_record(long delta, const siginfo_t *info)
{
    unsigned long idx;
    int slot;
    if (!mldr_dupdiag_enabled())
        return;
    idx = __atomic_fetch_add(&mldr_duprec_n, 1, __ATOMIC_RELAXED);
    if (idx >= MLDR_DUPREC_MAX)
        return;
    slot = mldr_dupdiag_slot();
    mldr_duprecs[idx].ns = mldr_dupdiag_now();
    mldr_duprecs[idx].gap_ns = mldr_duprecs[idx].ns - __atomic_load_n(&mldr_emu_ns[slot], __ATOMIC_RELAXED);
    mldr_duprecs[idx].tid = mldr_dupdiag_last_tid;
    mldr_duprecs[idx].si_code = info->si_code;
    mldr_duprecs[idx].si_pid = (int)info->si_pid;
    mldr_duprecs[idx].delta = delta;
    mldr_duprecs[idx].nested = __atomic_load_n(&mldr_sigill_depth[slot], __ATOMIC_RELAXED) > 1;
    mldr_duprecs[idx].sig65_active = __atomic_load_n(&mldr_sig65_depth[slot], __ATOMIC_RELAXED) > 0;
    mldr_duprecs[idx].sig65_since_emu = __atomic_load_n(&mldr_sig65_seq[slot], __ATOMIC_RELAXED) > __atomic_load_n(&mldr_emu_seq[slot], __ATOMIC_RELAXED);
    __atomic_store_n(&mldr_duprecs[idx].valid, 1, __ATOMIC_RELEASE);
}

static void
mldr_dupdiag_fmt(char **pp, long v)
{
    char tmp[24];
    char *e = tmp + sizeof(tmp);
    char *lo;
    char *p = *pp;
    if (v < 0) {
        *p++ = '-';
        v = -v;
    }
    lo = mldr_fmt_dec(e, v);
    while (lo < e)
        *p++ = *lo++;
    *pp = p;
}

static volatile int mldr_dupdiag_reported;
static void
mldr_dupdiag_report(void)
{
    static const char tag[] = "[sigill-dup-hist] delta nested sig65_on_thread sig65_since_emu count\n";
    static const char ovf[] = "[sigill-dup-hist] overflow (records beyond 256 dropped)\n";
    unsigned long n = __atomic_load_n(&mldr_duprec_n, __ATOMIC_RELAXED);
    unsigned char done[MLDR_DUPREC_MAX];
    if (n == 0 || __atomic_exchange_n(&mldr_dupdiag_reported, 1, __ATOMIC_RELAXED))
        return;
    if (n > MLDR_DUPREC_MAX)
        n = MLDR_DUPREC_MAX;
    memset(done, 0, sizeof(done));
    (void)!write(2, tag, sizeof(tag) - 1);
    for (unsigned long i = 0; i < n; i++) {
        char rb[192];
        char *q = rb;
        if (!mldr_duprecs[i].valid)
            continue;
        memcpy(q, "[sigill-dup-rec] ns=", 20);
        q += 20;
        mldr_dupdiag_fmt(&q, (long)mldr_duprecs[i].ns);
        memcpy(q, " tid=", 5); q += 5;
        mldr_dupdiag_fmt(&q, mldr_duprecs[i].tid);
        memcpy(q, " delta=", 7); q += 7;
        mldr_dupdiag_fmt(&q, mldr_duprecs[i].delta);
        memcpy(q, " si_code=", 9); q += 9;
        mldr_dupdiag_fmt(&q, mldr_duprecs[i].si_code);
        memcpy(q, " si_pid=", 8); q += 8;
        mldr_dupdiag_fmt(&q, mldr_duprecs[i].si_pid);
        memcpy(q, " gap_ns=", 8); q += 8;
        mldr_dupdiag_fmt(&q, (long)mldr_duprecs[i].gap_ns);
        *q++ = '\n';
        (void)!write(2, rb, (size_t)(q - rb));
    }
    for (unsigned long i = 0; i < n; i++) {
        long cnt = 0;
        char buf[96];
        char *p = buf;
        if (done[i] || !__atomic_load_n(&mldr_duprecs[i].valid, __ATOMIC_ACQUIRE))
            continue;
        for (unsigned long j = i; j < n; j++) {
            if (!done[j] && mldr_duprecs[j].valid && mldr_duprecs[j].delta == mldr_duprecs[i].delta &&
                mldr_duprecs[j].nested == mldr_duprecs[i].nested && mldr_duprecs[j].sig65_active == mldr_duprecs[i].sig65_active &&
                mldr_duprecs[j].sig65_since_emu == mldr_duprecs[i].sig65_since_emu) {
                done[j] = 1;
                cnt++;
            }
        }
        memcpy(p, "[sigill-dup-hist] ", 18);
        p += 18;
        mldr_dupdiag_fmt(&p, mldr_duprecs[i].delta);
        *p++ = ' ';
        mldr_dupdiag_fmt(&p, mldr_duprecs[i].nested);
        *p++ = ' ';
        mldr_dupdiag_fmt(&p, mldr_duprecs[i].sig65_active);
        *p++ = ' ';
        mldr_dupdiag_fmt(&p, mldr_duprecs[i].sig65_since_emu);
        *p++ = ' ';
        mldr_dupdiag_fmt(&p, cnt);
        *p++ = '\n';
        (void)!write(2, buf, (size_t)(p - buf));
    }
    if (__atomic_load_n(&mldr_duprec_n, __ATOMIC_RELAXED) > MLDR_DUPREC_MAX)
        (void)!write(2, ovf, sizeof(ovf) - 1);
}
__attribute__((constructor)) static void
mldr_dupdiag_register_atexit(void)
{
    atexit(mldr_dupdiag_report);
}

/* sig-reentry diagnostic (DARLING_TRAP_LOG only): the last SIGILL frame seen per host
 * thread. Racy by design, nothing is printed on the hot path; the not-ours branch
 * below prints the previous and the current record. */
struct mldr_h1rec { long tid; uintptr_t uctx, info, rip_in, rip_out; unsigned long rax_out, seq; };
static struct mldr_h1rec mldr_h1[64];
static unsigned long mldr_h1_seq;

/* Step 56 duplicates: SIGILL deliveries of a trap that was already emulated (resumed without touching the context). The count is written at
 * process exit with write(2), without stdio, when DARLING_SIG65_COUNT is set (the same switch as the signal 65 trampoline counter); the
 * probe turns it into the SIGILL-DUP=N item of its summary. The report runs from mldr_guest_exit (every _exit of the guest) and from
 * atexit (an exit(3) of the loader or of a host library). */
volatile unsigned long mldr_sigill_dups = 0;
static volatile int mldr_sigill_dups_reported = 0;
static void
mldr_sigill_dup_write_report(void)
{
    char buf[64];
    char *p = buf;
    char *e;
    char tmp[24];
    char *lo;
    static const char tag[] = "[sigill-dup] dups=";
    if (!darling_env_switch("DARLING_SIG65_COUNT"))
        return;
    if (__atomic_exchange_n(&mldr_sigill_dups_reported, 1, __ATOMIC_RELAXED))
        return;
    memcpy(p, tag, sizeof(tag) - 1);
    p += sizeof(tag) - 1;
    e = tmp + sizeof(tmp);
    lo = mldr_fmt_dec(e, (long)__atomic_load_n(&mldr_sigill_dups, __ATOMIC_RELAXED));
    while (lo < e)
        *p++ = *lo++;
    *p++ = '\n';
    (void)!write(2, buf, (size_t)(p - buf));
}
__attribute__((constructor)) static void
mldr_sigill_dup_register_atexit(void)
{
    atexit(mldr_sigill_dup_write_report);
}

/* START_GUEST_EXIT */
extern void __mldr_unlink_rpc_sockets(void); /* mldr.c */

/* The one way the guest leaves of its own accord. Darwin's _exit flushes nothing and runs no handler, so the host's
 * exit(3) is not it: that runs the atexit handlers and thread destructors of every host library and flushes their
 * streams, in a fork child those it shares with the parent. What happens first is only what mldr owes itself: its
 * reports and the sockets bound under this pid. The server needs no word, it watches the process. The caller may be
 * in a signal handler. */
_Noreturn void
mldr_guest_exit(int status)
{
    mldr_sigill_dup_write_report();
    mldr_dupdiag_report();
    __mldr_unlink_rpc_sockets();
    for (;;)
        freebsd_raw_syscall(SYS__exit, status & 0xff, 0, 0, 0, 0, 0);
}
/* END_GUEST_EXIT */

static void
sigill_handler_inner(int signo, siginfo_t *info, void *uctx_void,
                     const struct mldr_sigstk_hdr *h)
{
    ucontext_t *uctx = (ucontext_t *)uctx_void;
    mcontext_t *mc = &uctx->uc_mcontext;
    const uint8_t *pc = (const uint8_t *)(uintptr_t)mc->mc_rip;
    struct mldr_h1rec *h1 = NULL, h1prev;
    memset(&h1prev, 0, sizeof(h1prev));
    if (mldr_trap_log_enabled) {
        long ht = 0;
        freebsd_raw_syscall(SYS_thr_self, (long)&ht, 0, 0, 0, 0, 0);
        h1 = &mldr_h1[ht & 63];
        h1prev = *h1;
        h1->tid = ht; h1->uctx = (uintptr_t)uctx; h1->info = (uintptr_t)info;
        h1->rip_in = (uintptr_t)mc->mc_rip; h1->rip_out = 0; h1->rax_out = 0;
        h1->seq = ++mldr_h1_seq;
    }

    /* exit-caller logging slice: handler entry with the faulting pc */
    if (mldr_trap_log_enabled && mldr_trap_log_handlers)
        mldr_tlogx("SIGILL ENTER", pc, (long)mc->mc_rax);
    if (pc[0] == 0x0f && pc[1] == 0x0b)
        mldr_path_log((unsigned int)mc->mc_rax, (long)mc->mc_rdi, (long)mc->mc_rsi);

    /* whatever rip is: a thread interrupted at a patched site has not made the call */
    if (mldr_trap_signal_was_sent(signo, info, uctx_void))
        return;

    /* Step 56: a SIGILL whose siginfo names one of our patched ud2 sites, but whose context
     * rip is somewhere else, is not a fresh trap (a real #UD is reported with si_addr equal to
     * the context rip): it is a second delivery of a trap that was already emulated, and the
     * context is whatever the thread was doing when the kernel got round to delivering it
     * (the instruction after the ud2 in the measured crashes, the raw syscall inside this
     * handler in the ones with a signal 65). The trap itself is done; resume without
     * touching the context. */
    if (info->si_addr != NULL && (uintptr_t)info->si_addr != (uintptr_t)mc->mc_rip) {
        for (int i = 0; i < _mldr_ud2_site_count; i++) {
            if (_mldr_ud2_sites[i] == (uintptr_t)info->si_addr) {
                unsigned long n = __atomic_add_fetch(&mldr_sigill_dups, 1, __ATOMIC_RELAXED);
                mldr_dupdiag_record((long)((intptr_t)info->si_addr - (intptr_t)mc->mc_rip), info);
                if (mldr_trap_log_enabled)
                    mldr_tlogx("SIGILL DUPLICATE-RESUME", pc, (long)n);
                return;
            }
        }
    }

    if (pc[0] != 0x0f || pc[1] != 0x0b) {
        /* Not one of ours — a genuine illegal instruction elsewhere: a fault
         * like any other, for the crash handler to report and hand over. */
        if (mldr_trap_log_enabled && mldr_trap_log_handlers) {
            /* exit-attribution diagnostic: registers, a stack window and
             * the recent SIGSYS ring, so the faulting site is attributable. */
            mldr_tlogx("SIGILL-FAULT rip", pc, (long)mc->mc_rax);
            /* who raised it: a #UD has si_code ILL_*, a signal sent by another
             * thread or process has SI_USER/SI_LWP and a pid */
            TRAPLOG(
                "[darling-mldr] SIGILL-FAULT info: si_code=0x%x si_pid=%d si_uid=%d"
                " si_addr=%p rip=%p bytes=%02x %02x\n",
                (unsigned)info->si_code, (int)info->si_pid, (int)info->si_uid,
                info->si_addr, (const void *)pc, pc[0], pc[1]);
            TRAPLOG(
                "[darling-mldr] SIGILL-FAULT ctx: trapno=%ld err=%ld flags=0x%lx onstack=%ld"
                " rsp=0x%llx altstack sp=%p size=%zu flags=0x%x si_trapno=%d\n",
                (long)mc->mc_trapno, (long)mc->mc_err, (unsigned long)mc->mc_flags,
                (long)mc->mc_onstack, (unsigned long long)mc->mc_rsp,
                uctx->uc_stack.ss_sp, (size_t)uctx->uc_stack.ss_size,
                (unsigned)uctx->uc_stack.ss_flags, (int)info->si_trapno);
            TRAPLOG(
                "[darling-mldr] SIGILL-FAULT h1: prev tid=%ld seq=%lu uctx=%p info=%p rip_in=%p rip_out=%p rax_out=0x%lx |"
                " now seq=%lu uctx=%p info=%p rip=%p rsp=%p sigmask0=0x%x\n",
                h1prev.tid, h1prev.seq, (void *)h1prev.uctx, (void *)h1prev.info, (void *)h1prev.rip_in,
                (void *)h1prev.rip_out, h1prev.rax_out, h1 ? h1->seq : 0UL, (void *)uctx, (void *)info,
                (void *)(uintptr_t)mc->mc_rip, (void *)(uintptr_t)mc->mc_rsp,
                (unsigned)*(const uint32_t *)(const void *)&uctx->uc_sigmask);
            mldr_tlogx("SIGILL-FAULT rsp", (const void *)(uintptr_t)mc->mc_rsp, 0);
            mldr_tlogx("SIGILL-FAULT rbp", (const void *)(uintptr_t)mc->mc_rbp, 0);
            mldr_tlogx("SIGILL-FAULT rcx", (const void *)(uintptr_t)mc->mc_rcx, 0);
            mldr_tlogx("SIGILL-FAULT rdi", (const void *)(uintptr_t)mc->mc_rdi, 0);
            mldr_tlogx("SIGILL-FAULT rsi", (const void *)(uintptr_t)mc->mc_rsi, 0);
            mldr_tlogx("SIGILL-FAULT rdx", (const void *)(uintptr_t)mc->mc_rdx, 0);
            for (int sw = 0; sw < 16; sw++)
                mldr_tlogx("SIGILL-FAULT stack", (const void *)(uintptr_t)
                           ((const uint64_t *)(uintptr_t)mc->mc_rsp)[sw], sw);
            mldr_sysring_dump("SIGILL-FAULT sysring", 0, 0);
        }
        if (mldr_trap_log_enabled && mldr_trap_log_handlers)
            mldr_tlogx("SIGILL RE-RAISE(not-ours)", pc, (long)mc->mc_rax);
        crash_debug_handler(signo, info, uctx);
        return;
    }

    /*
     * A diagnostic trap planted by MLDR_TRAP_AT is also a ud2, so it has to be
     * recognised before the raw-syscall path below tries to read a syscall
     * number out of rax. A fatal trap (MLDR_TRAP_AT) reports and dies: the
     * instruction it overwrote is gone, so there is nothing to resume to. A
     * resumable trap (MLDR_TRAP_RESUME_AT, Control #103) emulates the
     * overwritten instruction and continues, so the site reports every hit.
     */
    for (int i = 0; i < _mldr_trap_count; i++) {
        if ((uintptr_t)mc->mc_rip == _mldr_traps[i].addr) {
            struct mldr_trap *t = &_mldr_traps[i];

            if (t->resume && t->emulate == 3) {
                /* movq %rsp,%rbp (48 89 e5): rbp = rsp; continue past. Used
                 * instead of pushq %rbp (1 byte) so the 2-byte ud2 does not
                 * clobber the instruction after the trap. */
                mldr_report_trap(t, mc);
                mc->mc_rbp = mc->mc_rsp;
                mc->mc_rip = t->addr + 3;
                return;
            } else if (t->resume && t->emulate == 6) {
                /* pushq %rbp; movq %rsp,%rbp (55 48 89 e5): the ud2 clobbers
                 * 55 48, leaving 89 e5. Emulate both: save old rbp on the
                 * stack, set rbp to the new rsp, skip all 4 bytes. */
                uintptr_t nsp = (uintptr_t)mc->mc_rsp - 8;
                mldr_report_trap(t, mc);
                *(volatile uint64_t *)nsp = mc->mc_rbp;
                mc->mc_rsp = nsp;
                mc->mc_rbp = nsp;
                mc->mc_rip = t->addr + 4;
                return;
            } else if (t->resume && t->emulate == 4) {
                /* movl %eax,%ebx (89 c3): ebx = eax (32-bit, zero-extended). */
                mldr_report_trap(t, mc);
                mc->mc_rbx = (uint64_t)(uint32_t)mc->mc_rax;
                mc->mc_rip = t->addr + 2;
                return;
            } else if (t->resume && t->emulate == 5) {
                /* callq rel32 (e8): push the return address and jump to the
                 * target (a stub or a function), so the call itself is counted
                 * and the callee still runs. */
                int32_t disp = 0;
                uintptr_t tgt;
                uintptr_t nsp;
                uint64_t probe = 0;

                memcpy(&disp, (const void *)(t->addr + 1), 4);
                tgt = t->addr + 5 + (intptr_t)disp;
                nsp = (uintptr_t)mc->mc_rsp - 8;
                mldr_report_trap(t, mc);
                if (mldr_dump_read_guarded(nsp, &probe)) {
                    *(volatile uint64_t *)nsp = (uint64_t)(t->addr + 5);
                    mc->mc_rsp = nsp;
                    mc->mc_rip = tgt;
                    return;
                }
                TRAPLOG(
                    "[darling-mldr] resume: stack below rsp unreadable,"
                    " dying honestly\n");
            } else if (t->resume && t->emulate == 2) {
                /* xchgl %eax, (%rcx) (0x87 0x01): atomic 32-bit exchange. */
                uint64_t oldw = 0;
                int ok;

                mldr_report_trap(t, mc);
                ok = mldr_dump_read_guarded((uintptr_t)mc->mc_rcx, &oldw);
                if (ok) {
                    *(volatile uint32_t *)(uintptr_t)mc->mc_rcx
                        = (uint32_t)mc->mc_rax;
                    mc->mc_rax = (uint64_t)(uint32_t)oldw;
                    mc->mc_rip = t->addr + 2;
                    return;
                }
                TRAPLOG(
                    "[darling-mldr] resume: lock word unreadable,"
                    " dying honestly\n");
            } else {
                mldr_report_trap(t, mc);
            }

            struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
            if (mldr_trap_log_enabled && mldr_trap_log_handlers)
                mldr_tlogx("SIGILL RE-RAISE(trap-site)", pc, (long)i);
            sigaction(signo, &sa_dfl, NULL);
            raise(signo);
            return;
        }
    }

    /*
     * Control #65: only a ud2 THIS loader planted (patch_linux_raw_syscalls)
     * is a raw-syscall site. A ud2 that was already in the image is a genuine
     * `__builtin_trap()` — e.g. libsystem_platform's os_unfair_lock / os_once
     * abort routines — and must crash honestly instead of being dispatched
     * with a garbage rax (the #64 finding).
     */
    {
        int is_ours = 0;
        for (int i = 0; i < _mldr_ud2_site_count; i++) {
            if ((uintptr_t)mc->mc_rip == _mldr_ud2_sites[i]) {
                is_ours = 1;
                break;
            }
        }
        if (!is_ours) {
            char site[256];
            mldr_describe_addr((uintptr_t)mc->mc_rip, site, sizeof(site));
            mldr_describe_mapped_file((uintptr_t)mc->mc_rip, site, sizeof(site));

            TRAPLOG(
                "[darling-mldr] genuine SIGILL (ud2, not a patched trampoline)"
                " at %s rip=0x%llx rax=0x%llx\n",
                site, (unsigned long long)mc->mc_rip,
                (unsigned long long)mc->mc_rax);
            /* Control #67: dump 32 bytes of guest memory at rbx — the live
             * lock register. Step 0 showed rdi is NOT the lock at the ud2:
             * the abort routine is entered with edi=0x307 and only does
             * `movl %edi,-4(%rbp); ud2`, so rdi holds the abort's small
             * argument, while the caller's lock object is rbx (callee-saved,
             * untouched by the abort). Guarded: a bad pointer must not fault
             * inside the handler. */
            {
                uintptr_t lp = (uintptr_t)mc->mc_rbx;
                uint64_t w[4] = {0, 0, 0, 0};
                int ok[4];
                for (int i = 0; i < 4; i++)
                    ok[i] = mldr_dump_read_guarded(lp + (uintptr_t)(8 * i), &w[i]);
                TRAPLOG(
                    "[darling-mldr] lock word @0x%llx:"
                    " %016llx %016llx %016llx %016llx (ok=%d%d%d%d rdi=0x%llx)\n",
                    (unsigned long long)lp,
                    (unsigned long long)w[0], (unsigned long long)w[1],
                    (unsigned long long)w[2], (unsigned long long)w[3],
                    ok[0], ok[1], ok[2], ok[3],
                    (unsigned long long)mc->mc_rdi);
            }
            /* Control #71/#72: name the re-entry. Print the host thread id
             * (thr_self, which is also what the guest gettid() returns — see
             * LINUX_SYS_gettid above) next to the guest pid, and walk the
             * guest stack resolving each word to image+offset. #72 raised the
             * depth to 512 so an earlier holder of the lock would show up. */
            {
                long host_tid = 0;
                freebsd_raw_syscall(SYS_thr_self, (long)&host_tid, 0, 0, 0, 0, 0);
                TRAPLOG(
                    "[darling-mldr] reentry: host_tid=%ld guest_pid=%ld rsp=0x%llx\n",
                    host_tid, (long)getpid(), (unsigned long long)mc->mc_rsp);
            }
            {
                char ws[256];
                for (int i = 0; i < 512; i++) {
                    uint64_t w = 0;
                    uintptr_t a = (uintptr_t)mc->mc_rsp + (uintptr_t)(8 * i);
                    if (!mldr_dump_read_guarded(a, &w))
                        break;
                    if (w < 0x1000000ULL)
                        continue;
                    mldr_describe_addr((uintptr_t)w, ws, sizeof(ws));
                    if (strstr(ws, "<unknown>") == NULL)
                        TRAPLOG("[darling-mldr]   stack[%d] 0x%llx %s\n",
                                i, (unsigned long long)w, ws);
                }
            }
            crash_debug_handler(signo, info, uctx);
            return;
        }
    }

    unsigned int linux_nr = (unsigned int)mc->mc_rax;
    long a1 = (long)mc->mc_rdi;
    long a2 = (long)mc->mc_rsi;
    long a3 = (long)mc->mc_rdx;
    long a4 = (long)mc->mc_r10;
    long a5 = (long)mc->mc_r8;
    long a6 = (long)mc->mc_r9;

    long ret = dispatch_linux_syscall(linux_nr, a1, a2, a3, a4, a5, a6, mc, h);

    /* Linux raw-syscall ABI: rax = retval; negative rax IS -errno already
     * (dispatch_linux_syscall's own contract) — no carry-flag encoding,
     * that convention belongs to the macOS BSD-syscall class only. */
    mc->mc_rax = (uint64_t)ret;
    mc->mc_rip += 2; /* skip the ud2 the CPU never actually executed */
    mldr_dupdiag_emulated();
    if (h1 != NULL) { h1->rip_out = (uintptr_t)mc->mc_rip; h1->rax_out = (unsigned long)mc->mc_rax; }
    if (mldr_trap_log_enabled && mldr_trap_log_handlers)
        mldr_tlog("SIGILL LEAVE", (long)mc->mc_rax, (long)linux_nr);
}

/* ── SIGTRAP handler (Control #76: instrumented stub 0x64d020 entry) ─────── */

/*
 * purpose:  Catch the 0xCC planted at the Chrome framework stub 0x64d020
 *           entry (a one-byte file patch of the overlay image, NOT an
 *           MLDR_TRAP_AT plant) and report the live caller: at stub entry
 *           nothing has been pushed yet, so [rsp] is the caller's return
 *           address. Then emulate the overwritten `pushq %rbp` and resume,
 *           so every entry is reported, not just the first.
 *
 * input:    signo — SIGTRAP; info — siginfo_t; uctx — ucontext_t*
 * output:   (none — modifies *uctx in place when resuming)
 * sideEffects: prints one `stub-entry` block per hit (site, [rsp] raw +
 *              resolved, 8 stack words raw hex); advances rip past the int3
 *              with the push emulated; re-raises as the default action for
 *              any int3 that is not our site.
 */
static int _mldr_stub_entry_hits = 0;

static void
sigtrap_handler(int signo, siginfo_t *info, void *uctx_void)
{
    ucontext_t *uctx = (ucontext_t *)uctx_void;
    mcontext_t *mc = &uctx->uc_mcontext;
    /* FreeBSD delivers int3 with rip PAST the 1-byte instruction. */
    uintptr_t site = (uintptr_t)mc->mc_rip - 1;
    const uint8_t *at = (const uint8_t *)site;
    char descr[256];

    (void)info;
    mldr_describe_addr(site, descr, sizeof(descr));

    /* Control #148 step 26: this handler being reached means mldr's own
     * SIGTRAP disposition won at delivery time. */
    TRAPLOG(
        "[darling-mldr] SIGTRAP-AUDIT-DELIVER: mldr sigtrap_handler reached,"
        " site=%s\n", descr);

    if (at[0] == 0xcc && strstr(descr, "+0x64d020") != NULL) {
        uint64_t ret = 0;
        int ret_ok = mldr_dump_read_guarded((uintptr_t)mc->mc_rsp, &ret);
        char caller[256];
        int hit;

        _mldr_stub_entry_hits++;
        hit = _mldr_stub_entry_hits;
        if (ret_ok)
            mldr_describe_addr((uintptr_t)ret, caller, sizeof(caller));
        else
            snprintf(caller, sizeof(caller), "<unreadable>");
        TRAPLOG(
            "[darling-mldr] stub-entry: int3 hit #%d at %s (site=0x%llx)"
            " rsp=0x%llx [rsp]=0x%llx %s\n",
            hit, descr, (unsigned long long)site,
            (unsigned long long)mc->mc_rsp,
            (unsigned long long)ret, caller);
        {
            int i;
            for (i = 0; i < 8; i++) {
                uint64_t w = 0;
                int ok = mldr_dump_read_guarded(
                    (uintptr_t)mc->mc_rsp + (uintptr_t)(8 * i), &w);
                TRAPLOG(
                    "[darling-mldr] stub-entry: stack[%d]=0x%016llx%s\n",
                    i, (unsigned long long)w, ok ? "" : " (unreadable)");
            }
        }
        /* Emulate the overwritten `pushq %rbp` (original first byte 0x55)
         * and resume past the int3, so the next entry traps again. */
        {
            uintptr_t nsp = (uintptr_t)mc->mc_rsp - 8;
            uint64_t probe = 0;
            if (mldr_dump_read_guarded(nsp, &probe)) {
                *(volatile uint64_t *)nsp = (uint64_t)mc->mc_rbp;
                mc->mc_rsp = nsp;
                mc->mc_rip = site + 1;
                return;
            }
            TRAPLOG(
                "[darling-mldr] stub-entry: stack below rsp unreadable,"
                " dying honestly\n");
        }
    }
    /* Not our site (or cannot resume): honest death. */
    {
        /* Control #147 step 25: report the trap honestly before dying — the
         * old silent re-raise hid which int3 this was. `site` = rip-1 (the
         * int3 address), so at[0] is the trap opcode (0xcc for int3) and the
         * byte before it is the last byte of the preceding instruction. */
        uint64_t prev = 0;
        int prev_ok = mldr_dump_read_guarded((uintptr_t)(site - 1), &prev);
        TRAPLOG(
            "[darling-mldr] sigtrap NOT-OUR-SITE: rip=0x%016llx si_code=%d"
            " si_addr=0x%016llx byte[rip-1]=0x%02x byte[rip-2]=0x%02x%s"
            " site=%s\n",
            (unsigned long long)mc->mc_rip, (int)info->si_code,
            (unsigned long long)(uintptr_t)info->si_addr,
            (unsigned)at[0], (unsigned)(prev & 0xff),
            prev_ok ? "" : "(unreadable)", descr);
        {
            int cnt = 0;
            struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &cnt);
            if (!v) {
                TRAPLOG("[darling-mldr] vmmap: kinfo_getvmmap failed\n");
            } else {
                const uintptr_t addrs[] = { 0x226605, 0x225bd1, 0x22dbec, site };
                for (size_t ai = 0; ai < sizeof(addrs)/sizeof(addrs[0]); ai++) {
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
        /* Control #148 step 27: this is the native-default death of a
         * SIGTRAP mldr did not claim — print the DEATH line (disposition,
         * slot, current handler) BEFORE the re-raise, then die honestly. */
        {
            void *cur = mldr_sat_sigtrap_disposition();
            char hb[96];
            const char *hdesc;
            if (cur != NULL) {
                mldr_describe_addr((uintptr_t)cur, hb, sizeof(hb));
                hdesc = hb;
            } else {
                hdesc = "none";
            }
            TRAPLOG(
                "[darling-mldr] SIGTRAP-AUDIT-DEATH: disposition=native-default"
                " slot=5 handler=%s site=%s\n",
                hdesc, descr);
        }
        struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
        sigaction(signo, &sa_dfl, NULL);
        raise(signo);
    }
}
#endif /* __x86_64__ */

/* ── public API ────────────────────────────────────────────────────────────── */

/*
 * purpose:  Install macOS syscall interception via SIGSYS.  Must be called
 *           after darlingserver checkin and before start_thread().
 * input:    none
 * output:   none
 * sideEffects:
 *   - Allocates and activates an alternate signal stack.
 *   - Installs SIGSYS handler with SA_SIGINFO | SA_ONSTACK | SA_RESTART.
 */
/* ── SIGBUS/SIGSEGV debug handler ─────────────────────────────────────────── */

#include <execinfo.h>

#if defined(__x86_64__)

/* vmmap grounds for the fatal path: the frame walk names frames via
 * mldr_describe_addr, which answers "<unknown>" without vmmap grounds, so
 * foreign frames of a dying chain stayed unnamed. Resolve each address to
 * module+offset+perms the same way the SIGTRAP audit does. */
static void
mldr_vmmap_resolve_addrs(const uintptr_t *addrs, size_t naddrs)
{
    int cnt = 0;
    struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &cnt);

    if (!v) {
        TRAPLOG("[darling-mldr] vmmap: kinfo_getvmmap failed\n");
        return;
    }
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

/* START_CRASH_REENTRY_GUARD */
/* Contract: at most one fatal dump per thread. A fatal signal that interrupts
 * another fatal dump (or a re-delivery that follows one) must not print a
 * second full FATAL: the first trace is the one worth keeping, and a dump taken
 * while mldr is itself in a trap handler corrupts the delivery state it
 * interrupts. Slot = tid & 63 (no TLS: guest threads rewrite fsbase); the claim
 * is one atomic exchange, no locks or stdio in the handler. */
static volatile long mldr_crash_taken[64];  /* the tid that holds the claim, or 0 */

static int
mldr_crash_claim(void)
{
    long tid = 0;
    freebsd_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
    long held = 0;
    if (__atomic_compare_exchange_n(&mldr_crash_taken[(int)(tid & 63)], &held, tid, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return 1;
    return held != tid;  /* another thread of the slot is not a duplicate */
}

static void
mldr_crash_release(void)
{
    long tid = 0;
    freebsd_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
    long mine = tid;
    __atomic_compare_exchange_n(&mldr_crash_taken[(int)(tid & 63)], &mine, 0, 0,
                                __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}
/* END_CRASH_REENTRY_GUARD */

/* START_FAULT_SITE_ONCE */
/* A handler that returns is called again by the next fault at the same instruction, and
 * some programs fault and recover as a matter of course. What the guest takes is dumped
 * once per signal and instruction.
 * output: 0 on the first call for the pair; after that the number of the repeat; -1 when
 * the pair is new and the table is full. */
#define MLDR_FAULT_SITES 256
static struct {
    volatile uintptr_t key;
    volatile unsigned long repeats;
} mldr_fault_sites[MLDR_FAULT_SITES];

static long
mldr_fault_repeat(int signo, uintptr_t rip)
{
    uintptr_t key = (rip << 8) | (uintptr_t)signo;

    for (int i = 0; i < MLDR_FAULT_SITES; i++) {
        uintptr_t seen = 0;
        if (__atomic_compare_exchange_n(&mldr_fault_sites[i].key, &seen, key, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return 0;
        if (seen == key)
            return (long)__atomic_add_fetch(&mldr_fault_sites[i].repeats, 1, __ATOMIC_RELAXED);
    }
    return -1;
}
/* END_FAULT_SITE_ONCE */

/* START_ALTSTACK_UCTX_CHAIN */
/* Contract: name a crash address for the saved-ucontext chain dump.
 * input:  addr; out/outsz.
 * output: out = "<image>+0x<off>" from the guest image registry when the
 *         address is a guest image or mldr itself, else "<module>+0x<off>"
 *         from kinfo_getvmmap for host modules, else the registry's
 *         "<unknown>" answer, always NUL-terminated.
 * Why the vmmap fallback: the chain's saved rip can sit in host delivery
 * code (libthr) which the guest registry does not know, and an unnamed frame
 * is exactly what the r4h analysis could not get past. */
static void
mldr_crash_resolve_addr(uintptr_t addr, char *out, size_t outsz)
{
    mldr_describe_addr(addr, out, outsz);
    if (strstr(out, "<unknown>") == NULL)
        return;

    int cnt = 0;
    struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &cnt);

    if (v == NULL)
        return;
    for (int i = 0; i < cnt; i++) {
        uintptr_t s = (uintptr_t)v[i].kve_start;
        uintptr_t e = (uintptr_t)v[i].kve_end;

        if (addr < s || addr >= e)
            continue;
        if (v[i].kve_path[0] != '\0')
            snprintf(out, outsz, "%s+0x%lx", mldr_basename(v[i].kve_path),
                     (unsigned long)(addr - s + v[i].kve_offset));
        else
            snprintf(out, outsz, "anon+0x%lx", (unsigned long)(addr - s));
        break;
    }
    free(v);
}

/* Contract: print the saved-ucontext chain of a fatal signal, but only when
 * the fatal rsp is in the thread's native alternate signal stack.
 * input:  label; uctx of the fatal signal.
 * output: nothing outside the altstack case; otherwise mldr_dump_uctx_chain's
 *         `saved ucontext #N: ...` lines for the remaining altstack.
 * Why the rsp gate: outside the altstack the ordinary rsp/rbp windows already
 * cover the interrupted stack, and the stack frames there are not mldr's. */
static void
mldr_crash_altstack_uctx(const char *label, ucontext_t *uctx)
{
    struct mldr_sigstk_hdr *h = mldr_cur_hdr();
    uintptr_t rsp = (uintptr_t)uctx->uc_mcontext.mc_rsp;

    if (h == NULL || rsp < h->base || rsp >= h->base + h->size)
        return;
    mldr_dump_uctx_chain(label, rsp, h->base, h->size, mldr_crash_resolve_addr);
}
/* END_ALTSTACK_UCTX_CHAIN */

/* START_CRASH_CHAIN */
/* output: 1 when the signal goes to the guest's handler and the process lives on. */
static int
mldr_crash_guest_takes(int signo)
{
    return (signo == SIGSEGV || signo == SIGBUS || signo == SIGABRT || signo == SIGILL) &&
        !mldr_stack_switch_failed && mldr_sat_guest_handles(signo);
}

/* The word of a report line. FATAL: the signal kills the process now. GUEST: a guest
 * handler gets it and may recover. A handler which gives the signal its default action
 * sends it again with that disposition recorded, so the death is reported as FATAL. */
static const char *
mldr_crash_word(int signo)
{
    return mldr_crash_guest_takes(signo) ? "GUEST" : "FATAL";
}

/* Chain to the guest's recorded disposition (handler), if any.
 * output: 1 when the context now leads to the guest handler. */
static int
mldr_crash_hand_over(int signo, siginfo_t *info, void *uctx_void)
{
    if (mldr_crash_guest_takes(signo) &&
        mldr_sat_chain_fatal(signo, info, uctx_void)) {
        /* START_CRASH_HANDOVER */
        /* Whatever the handler does next, returning or leaving by siglongjmp, the
         * thread's next fatal signal is a new one, not a duplicate. */
        mldr_crash_release();
        return 1;
        /* END_CRASH_HANDOVER */
    }
    return 0;
}
/* END_CRASH_CHAIN */

/* Re-raise as default action so the process terminates with correct signal */
static void
mldr_crash_die(int signo)
{
    struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
    sigaction(signo, &sa_dfl, NULL);
    raise(signo);
}

/* START_CRASH_NESTED_DEATH */
/* A fatal signal inside the dump of another one: the parent still has to see a death by signal, not an exit status.
 * Raw calls, as the thread's TLS base may be the guest's here. */
static void
mldr_die_by_signal(int signo)
{
    struct sigaction sa_dfl = { .sa_handler = SIG_DFL };
    sigset_t set;
    long tid = 0;

    sigemptyset(&set);
    sigaddset(&set, signo);
    freebsd_raw_syscall(SYS_sigaction, signo, (long)&sa_dfl, 0, 0, 0, 0);
    freebsd_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0);
    freebsd_raw_syscall(SYS_thr_kill, tid, signo, 0, 0, 0, 0);
    freebsd_raw_syscall(SYS_sigprocmask, SIG_UNBLOCK, (long)&set, 0, 0, 0, 0);
    _exit(128 + signo); /* for a signal whose default action does not end the process */
}
/* END_CRASH_NESTED_DEATH */

static void
crash_debug_handler(int signo, siginfo_t *info, void *uctx_void)
{
    ucontext_t *uctx = (ucontext_t *)uctx_void;
    mcontext_t *mc   = &uctx->uc_mcontext;

    /* START_GUEST_COPY_RECOVERY */
    /* A fault on the guest copy instruction becomes EFAULT for the calling trap;
     * the guest's own handler never sees it, and nothing else is printed. */
    if ((signo == SIGSEGV || signo == SIGBUS) && mldr_guest_copy_recover(uctx))
        return;
    /* END_GUEST_COPY_RECOVERY */

    /* START_SENT_IGNORED */
    /* XNU discards a sent signal which is ignored: nothing has failed and nothing is to
     * be reported. The abort() that follows a lost signal stack is mldr's own. */
    if (mldr_signal_was_sent(info) && !mldr_stack_switch_failed &&
        mldr_sat_guest_disposition(signo) == (void *)SIG_IGN)
        return;
    /* END_SENT_IGNORED */

    if (!mldr_crash_claim()) {
        /* START_DUPLICATE_FATAL */
        /* The process ends here, and the report before this one may have given the
         * signal to the guest: this line says FATAL. The number has no leading zero,
         * readers compare it as text. */
        char mk[] = "[darling-mldr] FATAL signal     duplicate fatal suppressed\n";
        char *d = mk + sizeof("[darling-mldr] FATAL signal ") - 1;
        int sn = signo > 999 ? 999 : (signo < 0 ? 0 : signo);
        if (sn >= 100)
            *d++ = (char)('0' + sn / 100);
        if (sn >= 10)
            *d++ = (char)('0' + (sn / 10) % 10);
        *d = (char)('0' + sn % 10);
        freebsd_raw_syscall(SYS_write, 2, (long)mk, (long)(sizeof(mk) - 1), 0, 0, 0);
        mldr_die_by_signal(signo);
        /* END_DUPLICATE_FATAL */
    }
    /* START_CRASH_REPEAT */
    if (!mldr_stack_switch_failed) {
        long again = mldr_fault_repeat(signo, (uintptr_t)mc->mc_rip);
        /* dumped already: a repeat at this instruction, or the death that follows it.
         * With the table full, only what the guest takes goes without a dump. */
        if (again > 0 || (again < 0 && mldr_sat_guest_handles(signo))) {
            /* 1, 2, 4, 8, ..., and always for the one that kills */
            if (again < 0 || (again & (again - 1)) == 0 || !mldr_crash_guest_takes(signo))
                TRAPLOG("[darling-mldr] %s signal %d, no new dump: rip=%p addr=%p count=%ld\n",
                        mldr_crash_word(signo), signo, (void *)(uintptr_t)mc->mc_rip,
                        info->si_addr, again);
            if (!mldr_crash_hand_over(signo, info, uctx_void))
                mldr_crash_die(signo);
            return;
        }
    }
    /* END_CRASH_REPEAT */
    {
        char mk[] = "[darling-mldr] CRASH-HANDLER-ENTER signal=000\n";
        int sn = signo > 999 ? 999 : (signo < 0 ? 0 : signo);
        mk[sizeof(mk) - 3] = '0' + sn % 10;
        mk[sizeof(mk) - 4] = '0' + (sn / 10) % 10;
        mk[sizeof(mk) - 5] = '0' + sn / 100;
        freebsd_raw_syscall(SYS_write, 2, (long)mk, (long)(sizeof(mk) - 1), 0, 0, 0);
    }

    TRAPLOG(
        "[darling-mldr] %s signal %d (code=%d) at addr=%p\n"
        /* survive-window slice: name the sender — si_pid is the killer for
         * SI_QUEUE/SI_USER signals, si_value carries the queued payload. */
        "  si_pid=%d si_uid=%d si_value=0x%lx sival_ptr=%p\n"
        "  rip=0x%016llx  rax=0x%016llx  rbx=0x%016llx\n"
        "  rcx=0x%016llx  rdx=0x%016llx  rsi=0x%016llx\n"
        "  rdi=0x%016llx  rbp=0x%016llx  rsp=0x%016llx\n"
        "  r8 =0x%016llx  r9 =0x%016llx  r10=0x%016llx\n"
        "  r11=0x%016llx  r12=0x%016llx  r13=0x%016llx\n"
        "  r14=0x%016llx  r15=0x%016llx\n",
        mldr_crash_word(signo), signo, info->si_code, info->si_addr,
        (int)info->si_pid, (int)info->si_uid,
        (unsigned long)info->si_value.sival_int, info->si_value.sival_ptr,
        (unsigned long long)mc->mc_rip,
        (unsigned long long)mc->mc_rax, (unsigned long long)mc->mc_rbx,
        (unsigned long long)mc->mc_rcx, (unsigned long long)mc->mc_rdx,
        (unsigned long long)mc->mc_rsi, (unsigned long long)mc->mc_rdi,
        (unsigned long long)mc->mc_rbp, (unsigned long long)mc->mc_rsp,
        (unsigned long long)mc->mc_r8,  (unsigned long long)mc->mc_r9,
        (unsigned long long)mc->mc_r10, (unsigned long long)mc->mc_r11,
        (unsigned long long)mc->mc_r12, (unsigned long long)mc->mc_r13,
        (unsigned long long)mc->mc_r14, (unsigned long long)mc->mc_r15);

    /* START_ALTSTACK_UCTX_CHAIN_SEGV */
    /* Saved-context chain of the delivery stack: a SIGSEGV taken while the
     * thread already runs on the altstack has a nested sigframe above rsp
     * whose ucontext records whatever context was interrupted, including
     * the one that jumped to data. */
    if (signo == SIGSEGV)
        mldr_crash_altstack_uctx("fatal", uctx);
    /* END_ALTSTACK_UCTX_CHAIN_SEGV */

    /* START_HOST_BT_NULL_DELIVERY */
    /* Contract: a SIGSEGV with rip=0 and si_addr=0 taken while the fatal rsp
     * is on the altstack is the nested signal-delivery jump to null. The crash
     * rbp (mc_rbp) is a wrecked guest value, so the ordinary rbp walk names no
     * caller; the saved guest ucontext that mldr_dump_uctx_chain just printed
     * carries the valid delivery rsp/rbp. Dump 16 words from that rsp and walk
     * that rbp, resolving through the same dyld image registry. Other fatals
     * (nonzero rip/addr, SIGILL ud2, SIGBUS) do not enter. */
    if (signo == SIGSEGV && mc->mc_rip == 0 && info->si_addr == NULL) {
        struct mldr_sigstk_hdr *hbt = mldr_cur_hdr();
        uintptr_t rspbt = (uintptr_t)mc->mc_rsp;

        if (hbt != NULL && rspbt >= hbt->base &&
            rspbt < hbt->base + hbt->size)
            mldr_dump_host_bt(rspbt, hbt->base, hbt->size,
                              mldr_crash_resolve_addr);
    }
    /* END_HOST_BT_NULL_DELIVERY */

    /* SIGBUS-OBJ-DUMP: a BUS_OBJERR on an indirect call through a garbage
     * pointer leaves registers that name nothing by themselves, so dump 64 bytes
     * at each of the four registers the call could dereference (rax/rbx/rdi/rsi).
     * Every word is read with mldr_dump_read_guarded (mincore + permission
     * probe, same source as the vmmap attribution), so a bad pointer is reported
     * unreadable instead of faulting inside the handler. One line per register
     * keeps the marker greppable and the object bytes visible. */
    if (signo == SIGBUS) {
        struct { const char *name; unsigned long long val; } objregs[4];
        objregs[0].name = "rax"; objregs[0].val = (unsigned long long)mc->mc_rax;
        objregs[1].name = "rbx"; objregs[1].val = (unsigned long long)mc->mc_rbx;
        objregs[2].name = "rdi"; objregs[2].val = (unsigned long long)mc->mc_rdi;
        objregs[3].name = "rsi"; objregs[3].val = (unsigned long long)mc->mc_rsi;
        char rsite[256];
        mldr_describe_addr((uintptr_t)mc->mc_rip, rsite, sizeof(rsite));
        TRAPLOG("[darling-mldr] SIGBUS-OBJ-DUMP: rip=0x%llx at %s\n",
            (unsigned long long)mc->mc_rip, rsite);
        for (int r = 0; r < 4; r++) {
            uintptr_t base = (uintptr_t)objregs[r].val;
            uint64_t w[8];
            int ok[8];
            for (int i = 0; i < 8; i++)
                ok[i] = mldr_dump_read_guarded(base + (uintptr_t)(8 * i), &w[i]);
            char oreg[256];
            mldr_describe_addr(base, oreg, sizeof(oreg));
            TRAPLOG("[darling-mldr] SIGBUS-OBJ-DUMP: %s=0x%llx %s\n"
                "  %016llx %016llx %016llx %016llx\n"
                "  %016llx %016llx %016llx %016llx (ok=%d%d%d%d%d%d%d%d)\n",
                objregs[r].name, objregs[r].val, oreg,
                (unsigned long long)w[0], (unsigned long long)w[1],
                (unsigned long long)w[2], (unsigned long long)w[3],
                (unsigned long long)w[4], (unsigned long long)w[5],
                (unsigned long long)w[6], (unsigned long long)w[7],
                ok[0], ok[1], ok[2], ok[3], ok[4], ok[5], ok[6], ok[7]);
        }

        /* SIGBUS-OBJ-HOSTMAP: the guest image map answers "<unknown>" for rsi
         * while the guarded dump above reads it fine — one address space, so
         * the host map of this process names the region a leaked host pointer
         * would live in. Attribute the vtable word (rax) and the object (rsi)
         * via kinfo_getvmmap, the same source the vmmap resolve below uses,
         * plus the first 32 bytes at rsi over the same guarded-read channel. */
        {
            int hcnt = 0;
            struct kinfo_vmentry *hv = kinfo_getvmmap(getpid(), &hcnt);
            if (hv == NULL) {
                TRAPLOG("[darling-mldr] SIGBUS-OBJ-HOSTMAP: kinfo_getvmmap failed\n");
            } else {
                for (int r = 0; r < 4; r++) {
                    uintptr_t ha;
                    int found = 0;
                    if (r != 0 && r != 3)
                        continue; /* rax = vtable word, rsi = object */
                    ha = (uintptr_t)objregs[r].val;
                    for (int i = 0; i < hcnt; i++) {
                        if (ha < (uintptr_t)hv[i].kve_start ||
                            ha >= (uintptr_t)hv[i].kve_end)
                            continue;
                        TRAPLOG("[darling-mldr] SIGBUS-OBJ-HOSTMAP: %s=0x%llx host=%llx-%llx %c%c%c %s off=0x%llx\n",
                            objregs[r].name, objregs[r].val,
                            (unsigned long long)hv[i].kve_start,
                            (unsigned long long)hv[i].kve_end,
                            (hv[i].kve_protection & KVME_PROT_READ) ? 'r' : '-',
                            (hv[i].kve_protection & KVME_PROT_WRITE) ? 'w' : '-',
                            (hv[i].kve_protection & KVME_PROT_EXEC) ? 'x' : '-',
                            hv[i].kve_path[0] ? hv[i].kve_path : "anon",
                            (unsigned long long)hv[i].kve_offset);
                        found = 1;
                        break;
                    }
                    if (!found)
                        TRAPLOG("[darling-mldr] SIGBUS-OBJ-HOSTMAP: %s=0x%llx not found in %d entries\n",
                            objregs[r].name, objregs[r].val, hcnt);
                    if (r == 3) {
                        uint64_t hw[4];
                        int hok[4];
                        for (int i = 0; i < 4; i++)
                            hok[i] = mldr_dump_read_guarded(
                                (uintptr_t)objregs[r].val + (uintptr_t)(8 * i),
                                &hw[i]);
                        TRAPLOG("[darling-mldr] SIGBUS-OBJ-HOSTMAP: rsi[0..31]"
                            " %016llx %016llx %016llx %016llx (ok=%d%d%d%d)\n",
                            (unsigned long long)hw[0], (unsigned long long)hw[1],
                            (unsigned long long)hw[2], (unsigned long long)hw[3],
                            hok[0], hok[1], hok[2], hok[3]);
                    }
                }
                free(hv);
            }
        }
    }

    /* Guest frame-pointer walk (guarded reads, cannot fault). Bounded
     * collection of the walked return addresses for the vmmap resolve
     * below. */
    uintptr_t fpret[16];
    int nfret = 0;
    {
        char site[256];
        uintptr_t fp = (uintptr_t)mc->mc_rbp;
        mldr_describe_addr((uintptr_t)mc->mc_rip, site, sizeof(site));
        TRAPLOG(
            "[darling-mldr] fatal stack: signal=%d rip=0x%llx addr=%p\n"
            "[darling-mldr]   at %s rip=0x%llx\n",
            signo, (unsigned long long)mc->mc_rip, info->si_addr, site,
            (unsigned long long)mc->mc_rip);
        for (int i = 0; i < 24 && fp != 0 && (fp & 7) == 0; i++) {
            uint64_t nfp = 0, ret = 0;
            if (!mldr_dump_read_guarded(fp, &nfp) ||
                !mldr_dump_read_guarded(fp + 8, &ret) || ret == 0)
                break;
            if (nfret < 16)
                fpret[nfret++] = (uintptr_t)ret;
            mldr_describe_addr((uintptr_t)ret, site, sizeof(site));
            TRAPLOG("[darling-mldr]   at %s rip=0x%llx\n", site,
                (unsigned long long)ret);
            /* START_HOST_BT_RES_FRAMES */
            /* Contract: dump-only resolution of each raw fatal-stack return
             * address through the same dyld/vmmap grounds the saved-ucontext
             * chain uses (mldr_crash_resolve_addr): the describe-only walk
             * above leaves foreign/guest-dyld frames "<unknown>". Emits
             * `HOST-BT-RES: #N rip=0x.. <sym+off|module|anon>`; changes no
             * signal, resume or altstack-trigger behaviour, and the existing
             * `at` lines / other fatals are untouched. */
            {
                char res[256];
                mldr_crash_resolve_addr((uintptr_t)ret, res, sizeof(res));
                TRAPLOG("[darling-mldr] HOST-BT-RES: #%d rip=0x%016llx %s\n",
                        i, (unsigned long long)ret, res);
            }
            /* END_HOST_BT_RES_FRAMES */
            if (nfp <= fp)
                break;
            fp = (uintptr_t)nfp;
        }
    }

    /* vmmap resolve of rip / fault address / every walked return: the SIGTRAP
     * audit resolves its whole chain to module+offset+perms, while the FATAL
     * path printed only mldr_describe_addr names, so foreign frames stayed
     * "<unknown>" and the dying chain could not be matched to modules. */
    {
        uintptr_t addrs[2 + 16];
        size_t naddrs = 0;

        addrs[naddrs++] = (uintptr_t)mc->mc_rip;
        addrs[naddrs++] = (uintptr_t)info->si_addr;
        for (int ri = 0; ri < nfret; ri++)
            addrs[naddrs++] = fpret[ri];
        mldr_vmmap_resolve_addrs(addrs, naddrs);
    }

    /* START_SIGSTK_ANON_OWNER */
    /* Contract: name this thread's sigstk header and the dthread that owns
     * the anonymous vm region holding rip, from the fatal context alone.
     * input:  mc (fatal mcontext: rip, fsbase), the pid's vm map, and the
     *         guest pthread list reached as fsbase -> tsd[PTHREAD_SELF] ->
     *         tl_plist (dthreads.h; sig == address validates each entry).
     * output: `sigstk-hdr:` magic/base/size/trap_guest_rsp/g_sp, or `none`;
     *         one `dthread[i]` line per listed thread (stack, guard,
     *         mapping, marked OWNER-<where> when it covers rip); then
     *         `anon-owner:` naming that thread, or `none` when no stack or
     *         mapping covers rip.
     * why: r59 died executing an anon rw-p page that no log line could name;
     *       the dthread stacks are the only owner list mldr itself holds.
     * Every read is mldr_dump_read_guarded: a bad pointer prints unreadable
     * instead of faulting inside the crash handler. Diagnostics only. */
    {
        struct mldr_sigstk_hdr *h = mldr_cur_hdr();
        if (h)
            TRAPLOG("[darling-mldr] sigstk-hdr: magic=0x%llx base=0x%llx"
                " size=0x%llx trap_guest_rsp=0x%llx g_sp=0x%llx\n",
                (unsigned long long)h->magic,
                (unsigned long long)h->base,
                (unsigned long long)h->size,
                (unsigned long long)h->trap_guest_rsp,
                (unsigned long long)h->g_sp);
        else
            TRAPLOG("[darling-mldr] sigstk-hdr: none\n");

        uintptr_t rip = (uintptr_t)mc->mc_rip;
        uintptr_t rs = 0, rend = 0;
        int vcnt = 0;
        struct kinfo_vmentry *v = kinfo_getvmmap(getpid(), &vcnt);
        if (v) {
            for (int i = 0; i < vcnt; i++) {
                if (rip >= (uintptr_t)v[i].kve_start &&
                    rip < (uintptr_t)v[i].kve_end) {
                    rs = (uintptr_t)v[i].kve_start;
                    rend = (uintptr_t)v[i].kve_end;
                    break;
                }
            }
            free(v);
        }

        dthread_t seen[32];
        int nseen = 0;
        uint64_t self = 0;
        dthread_t cur = NULL;
        if ((uintptr_t)mc->mc_fsbase &&
            mldr_dump_read_guarded((uintptr_t)mc->mc_fsbase, &self))
            cur = (dthread_t)(uintptr_t)self;
        if (cur) {
            dthread_t t = cur;
            while (t && nseen < 32) {            /* forward */
                uint64_t sig = 0, nxt = 0;
                if (!mldr_dump_read_guarded((uintptr_t)t, &sig) ||
                    sig != (uint64_t)(uintptr_t)t)
                    break;
                seen[nseen++] = t;
                if (!mldr_dump_read_guarded((uintptr_t)t +
                        offsetof(struct _dthread, tl_plist.tqe_next), &nxt))
                    break;
                t = (dthread_t)(uintptr_t)nxt;
            }
            t = cur;
            while (t && nseen < 32) {            /* backward */
                uint64_t prv = 0, sig = 0;
                if (!mldr_dump_read_guarded((uintptr_t)t +
                        offsetof(struct _dthread, tl_plist.tqe_prev), &prv))
                    break;
                dthread_t p = (dthread_t)(prv -
                    offsetof(struct _dthread, tl_plist.tqe_next));
                if (!p || !mldr_dump_read_guarded((uintptr_t)p, &sig) ||
                    sig != (uint64_t)(uintptr_t)p)
                    break;
                seen[nseen++] = p;
                t = p;
            }
        }

        static const size_t doff[5] = {
            offsetof(struct _dthread, stackaddr),
            offsetof(struct _dthread, stackbottom),
            offsetof(struct _dthread, freeaddr),
            offsetof(struct _dthread, freesize),
            offsetof(struct _dthread, guardsize),
        };
        int owner = -1;
        const char *where = "none";
        uint64_t of[5] = {0, 0, 0, 0, 0};
        for (int i = 0; i < nseen; i++) {
            uint64_t f[5] = {0, 0, 0, 0, 0};
            for (int k = 0; k < 5; k++)
                (void)mldr_dump_read_guarded((uintptr_t)seen[i] + doff[k],
                                             &f[k]);
            const char *w = (f[0] > f[1] && rip >= f[1] && rip < f[0])
                ? "stack"
                : (f[3] && rip >= f[2] && rip < f[2] + f[3]) ? "mapping" : NULL;
            TRAPLOG("[darling-mldr]   dthread[%d]=0x%llx stack=0x%llx-0x%llx"
                " guard=0x%llx free=0x%llx+0x%llx%s%s\n",
                i, (unsigned long long)(uintptr_t)seen[i],
                (unsigned long long)f[1], (unsigned long long)f[0],
                (unsigned long long)f[4],
                (unsigned long long)f[2], (unsigned long long)f[3],
                w ? " OWNER-" : "", w ? w : "");
            if (w && owner < 0) {
                owner = i;
                where = w;
                memcpy(of, f, sizeof(of));
            }
        }
        if (owner >= 0)
            TRAPLOG("[darling-mldr] anon-owner: rip=0x%llx region=0x%llx-0x%llx"
                " dthread[%d]=0x%llx where=%s stack=0x%llx-0x%llx guard=0x%llx"
                " free=0x%llx+0x%llx\n",
                (unsigned long long)rip,
                (unsigned long long)rs, (unsigned long long)rend,
                owner, (unsigned long long)(uintptr_t)seen[owner], where,
                (unsigned long long)of[1], (unsigned long long)of[0],
                (unsigned long long)of[4],
                (unsigned long long)of[2], (unsigned long long)of[3]);
        else
            TRAPLOG("[darling-mldr] anon-owner: none rip=0x%llx"
                " region=0x%llx-0x%llx dthreads=%d\n",
                (unsigned long long)rip,
                (unsigned long long)rs, (unsigned long long)rend, nseen);
    }
    /* END_SIGSTK_ANON_OWNER */

    /* START_SEGV_SITE_PROBE */
    /* SEGV-SITE-PROBE: the r4g71 report pairs a faulting rip inside mldr's own
     * text (mldr+0x2065e, the GETLK writeback) with fault addr 0x28, while the
     * instruction at that rip reads a stack local (movzwl -0x2c(%rbp)) and
     * rbp/rsp in the same dump are plausible. Both cannot be true of one
     * instruction, so the pair itself is the suspect: either the rip is not
     * where the fault happened, or the addr is not what the instruction
     * touched. This prints the bytes at rip (is it really that instruction?),
     * the word at rbp-0x2c the disassembly names (is the stack local
     * readable?), and the same for rsp — all through the guarded reader, so a
     * bad rbp reports unreadable instead of faulting inside the handler. */
    if (signo == SIGSEGV) {
        uint64_t ins[2] = { 0, 0 };
        int iok0 = mldr_dump_read_guarded((uintptr_t)mc->mc_rip, &ins[0]);
        int iok1 = mldr_dump_read_guarded((uintptr_t)mc->mc_rip + 8, &ins[1]);
        uint64_t sl = 0, sl2 = 0;
        int slok = mldr_dump_read_guarded((uintptr_t)(mc->mc_rbp - 0x2c), &sl);
        int sl2ok = mldr_dump_read_guarded((uintptr_t)(mc->mc_rbp - 0x2c + 8),
                                           &sl2);
        uint64_t rs = 0;
        int rsok = mldr_dump_read_guarded((uintptr_t)mc->mc_rsp, &rs);
        char rips[256], rps[256], fps[256];
        mldr_describe_addr((uintptr_t)mc->mc_rip, rips, sizeof(rips));
        mldr_describe_addr((uintptr_t)mc->mc_rsp, rps, sizeof(rps));
        mldr_describe_addr((uintptr_t)mc->mc_rbp, fps, sizeof(fps));
        TRAPLOG(
            "[darling-mldr] SEGV-SITE-PROBE: rip=0x%llx %s ok=%d%d"
            " ins=%016llx %016llx\n"
            "  rbp=0x%llx %s rsp=0x%llx %s\n"
            "  [rbp-0x2c]=0x%016llx ok=%d  [rbp-0x24]=0x%016llx ok=%d"
            "  [rsp]=0x%016llx ok=%d\n",
            (unsigned long long)mc->mc_rip, rips, iok0, iok1,
            (unsigned long long)ins[0], (unsigned long long)ins[1],
            (unsigned long long)mc->mc_rbp, fps,
            (unsigned long long)mc->mc_rsp, rps,
            (unsigned long long)sl, slok, (unsigned long long)sl2, sl2ok,
            (unsigned long long)rs, rsok);
    }
    /* END_SEGV_SITE_PROBE */

    /* DIAG (Chrome dyld-init crash hunt): backtrace_symbols on the live stack
     * identifies WHICH library the bad-jump frame lives in. */
    {
        void *frames[32];
        int n = backtrace(frames, 32);
        TRAPLOG("  backtrace (%d frames):\n", n);
        /* backtrace_symbols_fd, not backtrace_symbols: no malloc in the crash handler */
        backtrace_symbols_fd(frames, n, STDERR_FILENO);
    }

    /* DEBUG: dump the GUEST stack at rsp (backtrace(3) on FreeBSD only walks
     * the host signal frame, not the guest code).
     *
     * The walk is delegated to crash_dump.c because it must not be able to
     * fault: this handler runs BEFORE the re-raise below, so a fault inside
     * the dump replaces the real crash — and its signal — with a crash inside
     * the diagnostic. That is exactly what the unguarded loop this replaced
     * did; see crash_dump.c's header for the log that shows it. The dead
     * `__mldr_stack_map_base` clamp that used to sit here went with it: that
     * symbol was weak, undefined in every file in the tree, and therefore
     * always 0, so the clamp it guarded never ran and the walk started at the
     * raw rsp of a context already known to be wrecked. Defining it was not
     * an option — nothing in mldr knows what the "guest stack mapping base"
     * would be, so any value would have been invented — and the guard answers
     * the same question honestly, per word. */
    mldr_dump_guarded_stack("guest stack dump at rsp",
                            (uintptr_t)mc->mc_rsp, MLDR_STACK_DUMP_WORDS);

    /* START_CALLER_STACK_WINDOW */
    /* Contract: the crash handler prints a SECOND guarded window starting at
     * rbp, walking UP into the caller frames of the interrupted code.
     * input:  mc->mc_rbp of the fatal ucontext, MLDR_CALLER_DUMP_WORDS words.
     * output: `guest caller stack dump at rbp=0xADDR:` header plus one
     *         `[gstack+NNN] 0xVVVV...` line per word (or `(unreadable)`),
     *         the same shape decode-crash.py already parses.
     * Why: the rsp window above has to cross the whole host signal-delivery
     * region before it reaches the interrupted code, and in the measured
     * rip=0x400000000 crash (rbp-rsp=0x450, CFT-SEGV-CALLER-FRAMES.md) the
     * old 80-word window ended below rbp, so the caller chain was never
     * captured. Starting at rbp puts the window on the far side of the
     * delivery region regardless of how deep rsp sits. Instrumentation for
     * the crash-log reader, not a diagnosis: it changes no behavior outside
     * the crash path. */
    mldr_dump_guarded_stack("guest caller stack dump at rbp",
                            (uintptr_t)mc->mc_rbp, MLDR_CALLER_DUMP_WORDS);
    /* END_CALLER_STACK_WINDOW */

    if (mldr_crash_hand_over(signo, info, uctx_void))
        return;

    mldr_crash_die(signo);
}
#endif /* __x86_64__ */

/* The trap handlers publish the guest rsp of the trap in the thread's stack header for the
 * guest sigaltstack emulation. Restored on exit, so nesting works.
 * The header is taken from uc_stack, which sendsig() fills with the signal stack of the thread:
 * every system call of the guest comes this way, and asking sigaltstack(2) would add one to it. */
#define MLDR_TRAP_WRAPPER(name)                                                      \
static void                                                                          \
name(int signo, siginfo_t *info, void *uctx_void)                                    \
{                                                                                    \
    struct mldr_sigstk_hdr *h = mldr_hdr_of(&((ucontext_t *)uctx_void)->uc_stack);   \
    uintptr_t prev = h ? h->trap_guest_rsp : 0;                                      \
    if (h) h->trap_guest_rsp = MLDR_UCTX_RSP(uctx_void);                             \
    name##_inner(signo, info, uctx_void, h);                                         \
    if (h) h->trap_guest_rsp = prev;                                                 \
}
#if defined(__x86_64__)
#define MLDR_UCTX_RSP(u) ((uintptr_t)((ucontext_t *)(u))->uc_mcontext.mc_rsp)
#else
#define MLDR_UCTX_RSP(u) ((uintptr_t)0)
#endif
MLDR_TRAP_WRAPPER(sigsys_handler)
/* sigill_handler: the MLDR_TRAP_WRAPPER shape plus the per-thread depth of the duplicate diagnostics. */
static void
sigill_handler(int signo, siginfo_t *info, void *uctx_void)
{
    struct mldr_sigstk_hdr *h = mldr_hdr_of(&((ucontext_t *)uctx_void)->uc_stack);
    uintptr_t prev = h ? h->trap_guest_rsp : 0;
    int slot = -1;
    if (h) h->trap_guest_rsp = MLDR_UCTX_RSP(uctx_void);
    if (mldr_dupdiag_enabled()) {
        slot = mldr_dupdiag_slot();
        __atomic_add_fetch(&mldr_sigill_depth[slot], 1, __ATOMIC_RELAXED);
    }
    sigill_handler_inner(signo, info, uctx_void, h);
#if defined(__x86_64__)
    if (h && h->trap_redirect) {
        ((ucontext_t *)uctx_void)->uc_mcontext.mc_rip = (register_t)h->trap_redirect;
        h->trap_redirect = 0;
    }
#endif
    if (slot >= 0)
        __atomic_sub_fetch(&mldr_sigill_depth[slot], 1, __ATOMIC_RELAXED);
    if (h) h->trap_guest_rsp = prev;
}

/*
 * purpose:  Give the calling thread its own alternate signal stack, so the
 *           SA_ONSTACK handlers installed by setup_macos_syscall_trap() have
 *           somewhere valid to run on threads other than the initial one.
 *
 *           Without this, a thread created inside the guest (libdispatch
 *           worker, pthread) has no alternate stack at all, so SA_ONSTACK
 *           silently degrades to "use the interrupted thread's own stack".
 *           Guest thread stacks are sized by the guest for guest code, not for
 *           an extra host signal frame plus a syscall-translation handler, and
 *           delivering the signal then faults inside the kernel's frame setup —
 *           surfacing as a SIGSEGV in libthr's handle_signal, with the guest
 *           call that trapped nowhere in the backtrace. Observed live on 185:
 *           `defaults` reached Foundation's initializer, libdispatch spun up
 *           its first worker thread, that thread hit a ud2 raw-syscall
 *           trampoline, and the process died in handle_signal — which also
 *           explains why the failure moved around under truss and why purely
 *           single-threaded tests (hello-foundation) never saw it.
 *
 *           mmap rather than a __thread buffer on purpose: mldr rewrites
 *           fsbase for guest threads (see arch_prctl/LINUX_ARCH_SET_FS), so
 *           host thread-local storage is not dependably addressable from a
 *           guest thread — the very context this has to work in.
 * input:    none.
 * output:   0 on success, -1 on failure (already reported to stderr): a system call trap on this thread
 *           would then crash in signal delivery, so it must run no guest code.
 * sideEffects: maps MLDR_SIGSTK_TOTAL bytes, which mldr_release_thread_signal_stack()
 *           gives back when the thread ends, and registers the signal stack in them.
 */
int
mldr_setup_thread_signal_stack(void)
{
    size_t total = MLDR_SIGSTK_TOTAL;
    char *region = mmap(NULL, total, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANON, -1, 0);

    if (region == MAP_FAILED) {
        fprintf(stderr,
            "[darling-mldr] WARNING: could not map an alternate signal stack"
            " for this thread: %s\n", strerror(errno));
        if (mldr_trap_log_enabled)
            mldr_tlog("altstack FAIL(mmap)", 0, errno);
        return -1;
    }
    mprotect(region, MLDR_SIGSTK_PAGE, PROT_NONE);   /* guard page below */

    struct mldr_sigstk_hdr *h = (struct mldr_sigstk_hdr *)(region + MLDR_SIGSTK_PAGE);
    h->magic = MLDR_SIGSTK_MAGIC;
    h->base = (uintptr_t)(region + 2 * MLDR_SIGSTK_PAGE);
    h->size = SIGSYS_ALTSTACK_SIZE;
    h->trap_guest_rsp = 0;
    h->g_sp = 0; h->g_size = 0; h->g_flags = LINUX_SS_DISABLE;
    h->spill_pos = 0;
    h->spill_top = MLDR_SPILL_NONE;
    h->spill_serial = 0;

    stack_t altss = {
        .ss_sp    = (void *)h->base,
        .ss_size  = SIGSYS_ALTSTACK_SIZE,
        .ss_flags = 0,
    };

    if (sigaltstack(&altss, NULL) < 0) {
        fprintf(stderr,
            "[darling-mldr] WARNING: sigaltstack() failed for this thread:"
            " %s\n", strerror(errno));
        if (mldr_trap_log_enabled)
            mldr_tlog("altstack FAIL(sigaltstack)", 0, errno);
        munmap(region, total);
        return -1;
    }
    mldr_sigstk_note(0, (uintptr_t)region);

    if (mldr_trap_log_enabled)
        mldr_tlog("altstack OK", (long)h->base, 0);
    return 0;
}

void
setup_macos_syscall_trap(void)
{
    /* exit-caller logging slice: capture the gate before any thread exists */
    {
        mldr_trap_log_enabled = darling_env_switch("DARLING_TRAP_LOG");
    }
    /* survive-window slice: handler-side sub-gate; DARLING_TRAP_LOG_HANDLERS=0
     * silences only the in-handler write(2) markers. */
    {
        mldr_trap_log_handlers = darling_env_value_on_by_default(getenv("DARLING_TRAP_LOG_HANDLERS"));
    }

    /* Alternate stack: prevents the handler from clobbering the Mach-O stack */
    if (mldr_setup_thread_signal_stack() != 0) {
        fprintf(stderr, "[darling-mldr] FATAL: no signal stack for the first thread\n");
        exit(1);
    }

    /* execve keeps the signal mask, and a posix_spawn child arrives with whatever mask the
     * spawning guest set (often everything blocked). A blocked SIGILL/SIGSYS/SIGSEGV/SIGBUS
     * turns our ud2/SIGSYS traps into an immediate kill, so unblock them ourselves instead
     * of relying on what was inherited. */
    {
        sigset_t trapset, oldset;
        sigemptyset(&trapset);
        sigaddset(&trapset, SIGILL);
        sigaddset(&trapset, SIGSYS);
        sigaddset(&trapset, SIGSEGV);
        sigaddset(&trapset, SIGBUS);
        /* The guest's sigexc_setup2 meant to unblock the real-time signals 65/66 (thread_suspend, S2C) but its 8-byte
         * mask cannot name them (1ull << 64 is bit 0, SIGHUP): a process that inherits them blocked would never see a
         * suspend signal. Unblock them here, where the mask is native. */
        sigaddset(&trapset, 65);
        sigaddset(&trapset, 66);
        if (sigprocmask(SIG_UNBLOCK, &trapset, &oldset) == 0) {
            int was = sigismember(&oldset, SIGILL) || sigismember(&oldset, SIGSYS)
                || sigismember(&oldset, SIGSEGV) || sigismember(&oldset, SIGBUS);
            if (was && mldr_trap_log_enabled)
                fprintf(stderr, "[darling-mldr] inherited mask blocked trap signals"
                    " (ill=%d sys=%d segv=%d bus=%d); unblocked\n",
                    sigismember(&oldset, SIGILL), sigismember(&oldset, SIGSYS),
                    sigismember(&oldset, SIGSEGV), sigismember(&oldset, SIGBUS));
        }
    }

    /* START_TRAP_HANDLERS_NATIVE
     * The two trap handlers are registered with the kernel itself: libthr's sigaction() runs its own handler first,
     * which sets the mask with a system call, one more for every system call of the guest. It never defers a trap,
     * and no thread of mldr is cancelled through it. */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sigsys_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;

    long r = freebsd_raw_syscall(SYS_sigaction, SIGSYS, (long)&sa, 0, 0, 0, 0);
    if (r < 0) {
        fprintf(stderr,
            "[darling-mldr] FATAL: sigaction(SIGSYS) failed: %s\n",
            strerror((int)-r));
    } else if (mldr_trap_log_enabled) {
        fprintf(stderr,
            "[darling-mldr] macOS BSD syscall trap installed (SIGSYS/"
#if defined(__x86_64__)
            "x86-64"
#elif defined(__aarch64__)
            "aarch64"
#else
            "unknown-arch"
#endif
            ")\n");
    }

#if defined(__x86_64__)
    /* Install SIGILL handler for #198's patched raw-Linux-syscall
     * trampolines (see mldr_patch_linux_raw_syscalls / sigill_handler) */
    struct sigaction sa_ill;
    memset(&sa_ill, 0, sizeof(sa_ill));
    sa_ill.sa_sigaction = sigill_handler;
    sigemptyset(&sa_ill.sa_mask);
    sa_ill.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    r = freebsd_raw_syscall(SYS_sigaction, SIGILL, (long)&sa_ill, 0, 0, 0, 0);
    if (r < 0) {
        fprintf(stderr,
            "[darling-mldr] FATAL: sigaction(SIGILL) failed: %s\n",
            strerror((int)-r));
    }
    /* END_TRAP_HANDLERS_NATIVE */

    /* Control #76: SIGTRAP for the 0xCC planted at the Chrome framework
     * stub 0x64d020 entry (file patch, reported + resumed per hit). */
    struct sigaction sa_trap;
    memset(&sa_trap, 0, sizeof(sa_trap));
    sa_trap.sa_sigaction = sigtrap_handler;
    sigemptyset(&sa_trap.sa_mask);
    sa_trap.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    if (sigaction(SIGTRAP, &sa_trap, NULL) < 0) {
        fprintf(stderr,
            "[darling-mldr] FATAL: sigaction(SIGTRAP) failed: %s\n",
            strerror(errno));
    }

    /* Install SIGBUS/SIGSEGV debug handler to diagnose dyld startup crashes */
    struct sigaction sa_crash;
    memset(&sa_crash, 0, sizeof(sa_crash));
    sa_crash.sa_sigaction = crash_debug_handler;
    sigemptyset(&sa_crash.sa_mask);
    sa_crash.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGBUS,  &sa_crash, NULL);
    sigaction(SIGSEGV, &sa_crash, NULL);
    sigaction(SIGABRT, &sa_crash, NULL);
#endif
}

#endif /* DARLING_FREEBSD */
