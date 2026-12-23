/*
 * freebsd_raw_syscall.h - the one inline FreeBSD system call of mldr.
 *
 * purpose:  Execute a FreeBSD system call with up to six arguments without going through libc: the callers run inside
 *           the guest's syscall trap, between fork and exec, or in a signal handler.
 * contract: returns the kernel's value (>= 0) or -errno. The caller's variables keep their values across the call.
 *
 * The kernel does not give the argument registers back: on amd64 it returns with r8, r9 and r10 cleared and with its
 * second return value in rdx, on aarch64 that value is in x1. Such a register is an output of the asm as well as an
 * input. Listed only as an input it makes the compiler use the cleared register as the caller's variable: a test of
 * a pointer argument after the call then reads NULL.
 * guard:    build-freebsd/xlate-table-check.c
 */
#ifndef MLDR_FREEBSD_RAW_SYSCALL_H
#define MLDR_FREEBSD_RAW_SYSCALL_H

static inline __attribute__((unused)) long
freebsd_raw_syscall(long nr, long a1, long a2, long a3, long a4, long a5, long a6)
{
#if defined(__x86_64__)
    /* carry set on error, rax = errno */
    register long r10 __asm__("r10") = a4;
    register long r8  __asm__("r8")  = a5;
    register long r9  __asm__("r9")  = a6;
    long ret = nr;
    __asm__ volatile (
        "syscall\n\t"
        "jnc 1f\n\t"
        "neg %0\n\t"
        "1:"
        : "+a"(ret), "+d"(a3), "+r"(r10), "+r"(r8), "+r"(r9)
        : "D"(a1), "S"(a2)
        : "rcx", "r11", "cc", "memory"
    );
    return ret;
#elif defined(__aarch64__)
    /* x8 = number, x0..x5 = arguments; carry set on error, x0 = errno */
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
        : "+r"(_a1), "+r"(_a2)
        : "r"(_nr), "r"(_a3), "r"(_a4), "r"(_a5), "r"(_a6)
        : "cc", "memory"
    );
    return _a1;
#else
    #error freebsd_raw_syscall.h: unsupported architecture
#endif
}

#endif
