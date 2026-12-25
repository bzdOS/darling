/*
 * Linux x86-64 system calls of the guest libsystem_kernel: numbers and the handlers that need
 * more than a number swap. The case labels are in dispatch_linux_syscall_host_errno; this file
 * is included right above it.
 *
 * Every handler returns the result, or -errno with a HOST errno (the dispatcher translates it
 * once). A call that sleeps goes straight to the kernel, as poll, epoll_wait and futex do: a
 * guest signal is delivered on top of the trap handler while the call sleeps, and the call then
 * fails with EINTR. The time left is not written back to a select/pselect6/ppoll timeout.
 */

#pragma once

#include <limits.h>
#include <stdbool.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/specialfd.h>
#include <sys/time.h>
#include <sys/ucred.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/user.h>

#include "linux_siginfo.h"

#define LINUX_SYS_readv              19
#define LINUX_SYS_writev             20
#define LINUX_SYS_select             23
#define LINUX_SYS_mincore            27
#define LINUX_SYS_madvise            28
#define LINUX_SYS_nanosleep          35
#define LINUX_SYS_getitimer          36
#define LINUX_SYS_setitimer          38
#define LINUX_SYS_getsockname        51
#define LINUX_SYS_getpeername        52
#define LINUX_SYS_truncate           76
#define LINUX_SYS_chdir              80
#define LINUX_SYS_fchdir             81
#define LINUX_SYS_chmod              90
#define LINUX_SYS_fchmod             91
#define LINUX_SYS_chown              92
#define LINUX_SYS_fchown             93
#define LINUX_SYS_umask              95
#define LINUX_SYS_getrusage          98
#define LINUX_SYS_setpgid           109
#define LINUX_SYS_getpgrp           111
#define LINUX_SYS_getpgid           121
#define LINUX_SYS_getsid            124
#define LINUX_SYS_rt_sigpending     127
#define LINUX_SYS_rt_sigtimedwait   128
#define LINUX_SYS_rt_sigsuspend     130
#define LINUX_SYS_mknod             133
#define LINUX_SYS_getpriority       140
#define LINUX_SYS_setpriority       141
#define LINUX_SYS_mlock             149
#define LINUX_SYS_munlock           150
#define LINUX_SYS_sync              162
#define LINUX_SYS_lsetxattr         189
#define LINUX_SYS_fsetxattr         190
#define LINUX_SYS_fgetxattr         193
#define LINUX_SYS_listxattr         194
#define LINUX_SYS_llistxattr        195
#define LINUX_SYS_flistxattr        196
#define LINUX_SYS_removexattr       197
#define LINUX_SYS_lremovexattr      198
#define LINUX_SYS_fremovexattr      199
#define LINUX_SYS_clock_nanosleep   230
#define LINUX_SYS_utimes            235
#define LINUX_SYS_waitid            247
#define LINUX_SYS_inotify_init      253
#define LINUX_SYS_inotify_add_watch 254
#define LINUX_SYS_inotify_rm_watch  255
#define LINUX_SYS_linkat            265
#define LINUX_SYS_pselect6          270
#define LINUX_SYS_ppoll             271
#define LINUX_SYS_utimensat         280
#define LINUX_SYS_eventfd2          290
#define LINUX_SYS_inotify_init1     294

/* START_GUEST_SIGSET */
#include "guest_copy.h"

static void
mldr_sigset_to_host(uint64_t bits, sigset_t *host)
{
    sigemptyset(host);
    for (int n = 1; n <= 64; n++) {
        int h = mldr_linux_signo_to_freebsd(n);
        if (h > 0 && (bits & (1ULL << (n - 1))) != 0)
            sigaddset(host, h);
    }
}

static uint64_t
mldr_sigset_to_guest(const sigset_t *host)
{
    uint64_t bits = 0;

    for (int n = 1; n <= 64; n++) {
        int h = mldr_linux_signo_to_freebsd(n);
        if (h > 0 && sigismember(host, h))
            bits |= 1ULL << (n - 1);
    }
    return bits;
}

/* The mask of a waiting call (pselect6, ppoll, rt_sigsuspend): the guest's signals, plus what the
 * thread already blocks among the host signals the 8-byte guest mask cannot name. SIGILL and
 * SIGSYS carry the system call traps and stay unblocked, as in rt_sigprocmask. */
static void
mldr_guest_wait_mask(uint64_t bits, sigset_t *mask)
{
    sigset_t cur, named;

    mldr_sigset_to_host(bits, mask);
    mldr_sigset_to_host(~(uint64_t)0, &named);
    sigemptyset(&cur);
    if (freebsd_raw_syscall(SYS_sigprocmask, SIG_BLOCK, 0, (long)&cur, 0, 0, 0) == 0) {
        for (int n = 1; n <= 126; n++) {
            if (!sigismember(&named, n) && sigismember(&cur, n))
                sigaddset(mask, n);
        }
    }
    sigdelset(mask, SIGILL);
    sigdelset(mask, SIGSYS);
}
/* END_GUEST_SIGSET */

/* START_WAIT_CALLS */
/* select(2): Linux carries microseconds over into seconds, FreeBSD rejects them. */
static long
linux_select(long nfds, long rd, long wr, long ex, const struct timeval *utv)
{
    struct timeval tv;

    if (utv != NULL) {
        tv = *utv;
        if (tv.tv_sec < 0 || tv.tv_usec < 0)
            return -EINVAL;
        if (__builtin_add_overflow(tv.tv_sec, tv.tv_usec / 1000000, &tv.tv_sec))
            tv.tv_sec = INT64_MAX;
        tv.tv_usec %= 1000000;
    }
    return freebsd_raw_syscall(SYS_select, nfds, rd, wr, ex, utv != NULL ? (long)&tv : 0, 0);
}

/* pselect6(2) passes the mask as { const sigset *ss; size_t ss_len }. */
static long
linux_pselect6(long nfds, long rd, long wr, long ex, long ts, const uint64_t *data)
{
    const uint64_t *ss = NULL;
    sigset_t mask;
    uint64_t pair[2], bits;

    if (data != NULL) {
        if (mldr_copyin(pair, data, sizeof(pair)) != 0)
            return -EFAULT;
        ss = (const uint64_t *)(uintptr_t)pair[0];
        if (ss != NULL) {
            if (pair[1] != sizeof(bits))
                return -EINVAL;
            if (mldr_copyin(&bits, ss, sizeof(bits)) != 0)
                return -EFAULT;
            mldr_guest_wait_mask(bits, &mask);
        }
    }
    return freebsd_raw_syscall(SYS_pselect, nfds, rd, wr, ex, ts, ss != NULL ? (long)&mask : 0);
}

static long
linux_ppoll(long fds, long nfds, long ts, const uint64_t *set, size_t size)
{
    sigset_t mask;
    uint64_t bits;

    if (set != NULL) {
        if (size != sizeof(bits))
            return -EINVAL;
        if (mldr_copyin(&bits, set, sizeof(bits)) != 0)
            return -EFAULT;
        mldr_guest_wait_mask(bits, &mask);
    }
    return freebsd_raw_syscall(SYS_ppoll, fds, nfds, ts, set != NULL ? (long)&mask : 0, 0, 0);
}

static long
linux_clock_nanosleep(long clockid, long flags, long req, long rem)
{
    long host = mldr_clockid_linux_to_freebsd(clockid);
    long r;

    if (host < 0)
        return -EINVAL;
    r = freebsd_raw_syscall(SYS_clock_nanosleep, host, flags, req, rem, 0, 0);
    /* FreeBSD returns the error of clock_nanosleep as a positive value, carry flag clear. */
    return r > 0 ? -r : r;
}

static long
linux_rt_sigsuspend(const uint64_t *set, size_t size)
{
    sigset_t mask;
    uint64_t bits;

    if (size != sizeof(bits))
        return -EINVAL;
    if (set == NULL)
        return -EFAULT;
    if (mldr_copyin(&bits, set, sizeof(bits)) != 0)
        return -EFAULT;
    mldr_guest_wait_mask(bits, &mask);

    /* The self-wake of a cancel does not end sigsuspend(2), which sleeps again until a signal is taken. With the
     * cancel signal held it either shows as armed here or stays pending until the sleep lets it in. */
    sigset_t cancel, before;
    struct mldr_sigstk_hdr *h = mldr_cur_hdr();
    long r = -EINTR;

    sigemptyset(&cancel);
    sigaddset(&cancel, MLDR_CANCEL_SIGNAL);
    (void)freebsd_raw_syscall(SYS_sigprocmask, SIG_BLOCK, (long)&cancel, (long)&before, 0, 0, 0);
    if (h == NULL || !h->cancel_armed) {
        sigdelset(&mask, MLDR_CANCEL_SIGNAL);
        r = freebsd_raw_syscall(SYS_sigsuspend, (long)&mask, 0, 0, 0, 0, 0);
    }
    (void)freebsd_raw_syscall(SYS_sigprocmask, SIG_SETMASK, (long)&before, 0, 0, 0, 0);
    return r;
}

static long
linux_rt_sigtimedwait(const uint64_t *set, struct linux_siginfo_compat *info, long timeout,
                      size_t size)
{
    sigset_t host;
    siginfo_t si;
    struct linux_siginfo_compat li;
    uint64_t bits;
    long r;
    int guest;

    if (size != sizeof(bits))
        return -EINVAL;
    if (set == NULL)
        return -EFAULT;
    if (mldr_copyin(&bits, set, sizeof(bits)) != 0)
        return -EFAULT;
    mldr_sigset_to_host(bits, &host);
    sigdelset(&host, SIGILL);
    sigdelset(&host, SIGSYS);
    memset(&si, 0, sizeof(si));
    r = freebsd_raw_syscall(SYS_sigtimedwait, (long)&host, (long)&si, timeout, 0, 0, 0);
    if (r < 0)
        return r;
    guest = bsdos_signo_host_to_guest((int)r);
    if (guest < 0)
        guest = (int)r;
    if (info != NULL) {
        mldr_siginfo_freebsd_to_linux(&si, guest, &li);
        if (mldr_copyout(info, &li, sizeof(li)) != 0)
            return -EFAULT;
    }
    return guest;
}

static long
linux_rt_sigpending(uint64_t *set, size_t size)
{
    sigset_t host;
    uint64_t bits;
    long r;

    if (size > sizeof(bits))
        return -EINVAL;
    if (set == NULL)
        return -EFAULT;
    sigemptyset(&host);
    r = freebsd_raw_syscall(SYS_sigpending, (long)&host, 0, 0, 0, 0, 0);
    if (r < 0)
        return r;
    bits = mldr_sigset_to_guest(&host);
    if (mldr_copyout(set, &bits, size) != 0)
        return -EFAULT;
    return 0;
}

/* Linux waitid(2) on wait6(2). Linux options: WNOHANG 1, WSTOPPED 2, WEXITED 4, WCONTINUED 8,
 * WNOWAIT 0x1000000. */
static long
linux_waitid(int idtype, long id, struct linux_siginfo_compat *info, long options)
{
    int host = 0, type;
    siginfo_t si;
    struct linux_siginfo_compat li;
    long r;

    if ((options & ~(long)(1 | 2 | 4 | 8 | 0x1000000)) != 0 || (options & (2 | 4 | 8)) == 0)
        return -EINVAL;
    if (options & 1)
        host |= WNOHANG;
    if (options & 2)
        host |= WSTOPPED | WTRAPPED;
    if (options & 4)
        host |= WEXITED;
    if (options & 8)
        host |= WCONTINUED;
    if (options & 0x1000000)
        host |= WNOWAIT;
    switch (idtype) {
    case 0:
        type = P_ALL;
        break;
    case 1:
        if (id <= 0)
            return -EINVAL;
        type = P_PID;
        break;
    case 2: /* id 0 is the caller's group on both */
        if (id < 0)
            return -EINVAL;
        type = P_PGID;
        break;
    default:
        return -EINVAL;
    }
    memset(&si, 0, sizeof(si));
    r = freebsd_raw_syscall(SYS_wait6, type, id, 0, host, 0, (long)&si);
    if (r < 0)
        return r;
    if (info != NULL) {
        memset(&li, 0, sizeof(li));
        if (r > 0)
            mldr_siginfo_freebsd_to_linux(&si, bsdos_signo_host_to_guest(SIGCHLD), &li);
        if (mldr_copyout(info, &li, sizeof(li)) != 0)
            return -EFAULT;
    }
    return 0;
}
/* END_WAIT_CALLS */

/* START_FD_CALLS */
/* eventfd2(2): FreeBSD's native eventfd, with its own flag values. */
static long
linux_eventfd2(long initval, long flags)
{
    struct specialfd_eventfd args;

    if ((flags & ~(long)(1 | 0x800 | 0x80000)) != 0)
        return -EINVAL;
    args.initval = (unsigned int)initval;
    args.flags = ((flags & 1) ? EFD_SEMAPHORE : 0)
        | ((flags & 0x800) ? EFD_NONBLOCK : 0)
        | ((flags & 0x80000) ? EFD_CLOEXEC : 0);
    return freebsd_raw_syscall(SYS___specialfd, SPECIALFD_EVENTFD, (long)&args, sizeof(args),
                               0, 0, 0);
}

static long
linux_inotify_init1(long flags)
{
    struct specialfd_inotify args;

    if ((flags & ~(long)(0x800 | 0x80000)) != 0)
        return -EINVAL;
    args.flags = ((flags & 0x800) ? IN_NONBLOCK : 0) | ((flags & 0x80000) ? IN_CLOEXEC : 0);
    return freebsd_raw_syscall(SYS___specialfd, SPECIALFD_INOTIFY, (long)&args, sizeof(args),
                               0, 0, 0);
}

/* FreeBSD { u8 len; u8 family; ... } -> Linux { u16 family; ... }; returns the Linux length. */
static socklen_t
mldr_sockaddr_freebsd_to_linux(unsigned char *sa, socklen_t len)
{
    unsigned family;

    if (len < 2)
        return len;
    family = sa[1];
    if (family == AF_INET6)
        family = 10;
    if (family == AF_UNIX) {
        size_t n = strnlen((const char *)sa + 2, len - 2);
        len = n != 0 ? (socklen_t)(2 + n + 1) : 2;
    }
    sa[0] = (unsigned char)family;
    sa[1] = 0;
    return len;
}

/* START_SOCKET_CALLS */
union mldr_host_sockaddr {
    struct sockaddr_storage ss;
    unsigned char b[sizeof(struct sockaddr_storage) + 1];
};

/* A host address into a guest buffer as Linux does it: converted in a buffer of our own, no more than the caller
 * asked for is written, the full length is reported. */
static int
mldr_sockaddr_to_guest(union mldr_host_sockaddr *k, socklen_t klen, void *uaddr, int *ulen)
{
    socklen_t cap;

    if (mldr_copyin(&cap, ulen, sizeof(cap)) != 0)
        return -EFAULT;
    if (klen > sizeof(k->ss))
        klen = sizeof(k->ss);
    klen = mldr_sockaddr_freebsd_to_linux(k->b, klen);
    if (cap > klen)
        cap = klen;
    if (cap != 0 && uaddr != NULL)
        if (mldr_copyout(uaddr, k->b, cap) != 0)
            return -EFAULT;
    cap = klen;
    return mldr_copyout(ulen, &cap, sizeof(cap));
}

/* what Linux asks of an address buffer, checked before the host call takes a connection or a datagram */
static long
mldr_sockaddr_check(const void *uaddr, const int *ulen)
{
    int cap;

    if (ulen == NULL)
        return -EFAULT;
    if (mldr_copyin(&cap, ulen, sizeof(cap)) != 0)
        return -EFAULT;
    if (cap < 0)
        return -EINVAL;
    if (cap != 0 && uaddr == NULL)
        return -EFAULT;
    return 0;
}

/* getsockname(2) / getpeername(2), host number in nr. */
static long
linux_getname(long nr, long fd, void *uaddr, int *ulen)
{
    union mldr_host_sockaddr k;
    socklen_t klen = sizeof(k.ss);
    long r = mldr_sockaddr_check(uaddr, ulen);

    if (r < 0)
        return r;
    memset(&k, 0, sizeof(k));
    r = freebsd_raw_syscall(nr, fd, (long)&k, (long)&klen, 0, 0, 0);
    if (r < 0)
        return r;
    return mldr_sockaddr_to_guest(&k, klen, uaddr, ulen);
}

static long
linux_accept(long fd, void *uaddr, int *ulen)
{
    union mldr_host_sockaddr k;
    socklen_t klen = sizeof(k.ss);
    long r;

    /* without an address Linux does not look at the length */
    if (uaddr == NULL)
        return freebsd_raw_syscall(SYS_accept, fd, 0, 0, 0, 0, 0);
    r = mldr_sockaddr_check(uaddr, ulen);
    if (r < 0)
        return r;
    memset(&k, 0, sizeof(k));
    r = freebsd_raw_syscall(SYS_accept, fd, (long)&k, (long)&klen, 0, 0, 0);
    if (r < 0)
        return r;
    if (mldr_sockaddr_to_guest(&k, klen, uaddr, ulen) != 0) {
        close((int)r);
        return -EFAULT;
    }
    return r;
}

static long
linux_recvfrom(long fd, long buf, long len, long flags, void *uaddr, int *ulen)
{
    union mldr_host_sockaddr k;
    socklen_t klen = sizeof(k.ss);
    long r;

    flags = mldr_linux_msg_flags_to_bsd((int)flags);
    if (uaddr == NULL)
        return freebsd_raw_syscall(SYS_recvfrom, fd, buf, len, flags, 0, 0);
    r = mldr_sockaddr_check(uaddr, ulen);
    if (r < 0)
        return r;
    memset(&k, 0, sizeof(k));
    r = freebsd_raw_syscall(SYS_recvfrom, fd, buf, len, flags, (long)&k, (long)&klen);
    if (r < 0)
        return r;
    if (mldr_sockaddr_to_guest(&k, klen, uaddr, ulen) != 0)
        return -EFAULT;
    return r;
}

/* Linux socket option numbers into the host's. The levels of the guest wrappers that are not listed (a BSD level
 * 0xffff from macOS side callers) pass as they are; an unlisted option of a listed level is refused, because the
 * same number names another option on the host (Linux TCP_KEEPIDLE is FreeBSD TCP_NOPUSH). */
static long
mldr_sockopt_to_host(long *level, long *opt)
{
    static const struct { int level, linux_opt, host_opt; } table[] = {
        { 1, 1, SO_DEBUG }, { 1, 2, SO_REUSEADDR }, { 1, 3, SO_TYPE }, { 1, 4, SO_ERROR },
        { 1, 5, SO_DONTROUTE }, { 1, 6, SO_BROADCAST }, { 1, 7, SO_SNDBUF }, { 1, 8, SO_RCVBUF },
        { 1, 9, SO_KEEPALIVE }, { 1, 10, SO_OOBINLINE }, { 1, 13, SO_LINGER }, { 1, 15, SO_REUSEPORT },
        { 1, 18, SO_RCVLOWAT }, { 1, 19, SO_SNDLOWAT }, { 1, 20, SO_RCVTIMEO }, { 1, 21, SO_SNDTIMEO },
        { 1, 29, SO_TIMESTAMP }, { 1, 30, SO_ACCEPTCONN },
        /* START_NOSIGPIPE_OPTION */
        /* 1022 is a private guest ABI option; the host owns SO_NOSIGPIPE on the socket,
         * including accept inheritance, dup/fork sharing and getsockopt. */
        { 1, 1022, SO_NOSIGPIPE },
        /* END_NOSIGPIPE_OPTION */
        /* START_UDP_OPTIONS */
        /* 1023 is private like 1022: Linux has no option of IP_DONTFRAG's meaning */
        { IPPROTO_IP, 1023, IP_DONTFRAG }, { IPPROTO_IP, 13, IP_RECVTOS },
        { IPPROTO_IPV6, 62, IPV6_DONTFRAG }, { IPPROTO_IPV6, 66, IPV6_RECVTCLASS },
        { IPPROTO_IPV6, 67, IPV6_TCLASS },
        /* END_UDP_OPTIONS */
        { IPPROTO_IP, 1, IP_TOS }, { IPPROTO_IP, 2, IP_TTL }, { IPPROTO_IP, 3, IP_HDRINCL },
        { IPPROTO_IP, 4, IP_OPTIONS }, { IPPROTO_IP, 6, IP_RECVOPTS }, { IPPROTO_IP, 7, IP_RETOPTS },
        { IPPROTO_IP, 12, IP_RECVTTL }, { IPPROTO_IP, 32, IP_MULTICAST_IF }, { IPPROTO_IP, 33, IP_MULTICAST_TTL },
        { IPPROTO_IP, 34, IP_MULTICAST_LOOP }, { IPPROTO_IP, 35, IP_ADD_MEMBERSHIP },
        { IPPROTO_IP, 36, IP_DROP_MEMBERSHIP },
        { IPPROTO_TCP, 1, TCP_NODELAY }, { IPPROTO_TCP, 2, TCP_MAXSEG }, { IPPROTO_TCP, 3, TCP_NOPUSH },
        { IPPROTO_TCP, 4, TCP_KEEPIDLE }, { IPPROTO_TCP, 5, TCP_KEEPINTVL }, { IPPROTO_TCP, 6, TCP_KEEPCNT },
        { IPPROTO_IPV6, 16, IPV6_UNICAST_HOPS }, { IPPROTO_IPV6, 17, IPV6_MULTICAST_IF },
        { IPPROTO_IPV6, 18, IPV6_MULTICAST_HOPS }, { IPPROTO_IPV6, 19, IPV6_MULTICAST_LOOP },
        { IPPROTO_IPV6, 20, IPV6_JOIN_GROUP }, { IPPROTO_IPV6, 21, IPV6_LEAVE_GROUP },
        { IPPROTO_IPV6, 26, IPV6_V6ONLY },
        /* the RFC 2292 options; the host headers name them for the kernel only */
        { IPPROTO_IPV6, 2, 19 /* IPV6_2292PKTINFO */ }, { IPPROTO_IPV6, 3, 22 /* IPV6_2292HOPOPTS */ },
        { IPPROTO_IPV6, 4, 23 /* IPV6_2292DSTOPTS */ }, { IPPROTO_IPV6, 5, 24 /* IPV6_2292RTHDR */ },
        { IPPROTO_IPV6, 8, 20 /* IPV6_2292HOPLIMIT */ }, { IPPROTO_IPV6, 9, 21 /* IPV6_2292NEXTHOP */ },
    };
    size_t i;

    if (*level != 1 && *level != IPPROTO_IP && *level != IPPROTO_TCP && *level != IPPROTO_IPV6)
        return 0;
    for (i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (table[i].level == *level && table[i].linux_opt == *opt) {
            if (*level == 1)
                *level = SOL_SOCKET;
            *opt = table[i].host_opt;
            return 0;
        }
    }
    return -ENOPROTOOPT;
}

/* the option values themselves have the same layout on both sides, except the errno in SO_ERROR */
static long
linux_setsockopt(long fd, long level, long opt, long val, long len)
{
    long r = mldr_sockopt_to_host(&level, &opt);

    if (r < 0)
        return r;
    return freebsd_raw_syscall(SYS_setsockopt, fd, level, opt, val, len, 0);
}

/* Linux SO_PEERCRED from the host's LOCAL_PEERCRED. A socket that is not local is refused before the
 * call: there level 0 is IPPROTO_IP and option 1 is IP_OPTIONS. */
static long
linux_peercred(long fd, void *val, socklen_t *len)
{
    struct { int32_t pid; uint32_t uid, gid; } cred;
    union mldr_host_sockaddr name;
    struct xucred xu;
    socklen_t namelen = sizeof(name.ss), xulen = sizeof(xu), cap;
    long r;

    memset(&name, 0, sizeof(name));
    r = freebsd_raw_syscall(SYS_getsockname, fd, (long)&name, (long)&namelen, 0, 0, 0);
    if (r < 0)
        return r;
    if (name.ss.ss_family != AF_UNIX)
        return -ENOPROTOOPT;
    r = freebsd_raw_syscall(SYS_getsockopt, fd, SOL_LOCAL, LOCAL_PEERCRED, (long)&xu, (long)&xulen, 0);
    if (r < 0)
        return r;
    if (val == NULL || len == NULL)
        return -EFAULT;
    if (mldr_copyin(&cap, len, sizeof(cap)) != 0)
        return -EFAULT;
    cred.pid = xu.cr_pid;
    cred.uid = xu.cr_uid;
    cred.gid = xu.cr_groups[0];
    if (cap > sizeof(cred))
        cap = sizeof(cred);
    if (mldr_copyout(val, &cred, cap) != 0)
        return -EFAULT;
    return mldr_copyout(len, &cap, sizeof(cap));
}

static long
linux_getsockopt(long fd, long level, long opt, long val, long len)
{
    long r;

    if (level == 1 && opt == 17) /* SO_PEERCRED */
        return linux_peercred(fd, (void *)val, (socklen_t *)len);
    r = mldr_sockopt_to_host(&level, &opt);
    if (r < 0)
        return r;
    r = freebsd_raw_syscall(SYS_getsockopt, fd, level, opt, val, len, 0);
    if (r >= 0 && level == SOL_SOCKET && opt == SO_ERROR && val != 0 && len != 0) {
        socklen_t cap;
        int err;

        if (mldr_copyin(&cap, (const void *)len, sizeof(cap)) != 0)
            return -EFAULT;
        if (cap >= sizeof(err)) {
            if (mldr_copyin(&err, (const void *)val, sizeof(err)) != 0)
                return -EFAULT;
            if (err > 0) {
                err = bsdos_errno_host_to_guest(err);
                if (mldr_copyout((void *)val, &err, sizeof(err)) != 0)
                    return -EFAULT;
            }
        }
    }
    return r;
}
/* END_SOCKET_CALLS */
/* END_FD_CALLS */

/* START_MEMORY_PROCESS_CALLS */
/* Linux defines only the "resident" bit of a mincore byte and wants an aligned address. */
static long
linux_mincore(long addr, size_t len, unsigned char *vec)
{
    size_t pages = (len + 4095) / 4096, off = 0;
    unsigned char chunk[1024];
    long r;

    if ((addr & 4095) != 0)
        return -EINVAL;
    r = freebsd_raw_syscall(SYS_mincore, addr, (long)len, (long)vec, 0, 0, 0);
    if (r == 0) {
        while (off < pages) {
            size_t n = pages - off < sizeof(chunk) ? pages - off : sizeof(chunk);

            if (mldr_copyin(chunk, vec + off, n) != 0)
                return -EFAULT;
            for (size_t i = 0; i < n; i++)
                chunk[i] &= 1;
            if (mldr_copyout(vec + off, chunk, n) != 0)
                return -EFAULT;
            off += n;
        }
    }
    return r;
}

/* Advice 0..4 has the same numbers on both. FreeBSD MADV_DONTNEED keeps the contents, as the
 * Darwin advice the guest passes on does. */
static long
linux_madvise(long addr, long len, long advice)
{
    if (advice == 8 /* Linux MADV_FREE */)
        advice = MADV_FREE;
    else if (advice < 0 || advice > 4)
        return -EINVAL;
    return freebsd_raw_syscall(SYS_madvise, addr, len, advice, 0, 0, 0);
}

/* The raw Linux getpriority returns 20 - nice, so that the result is never negative. */
static long
linux_getpriority(int which, int who)
{
    int nice_value;

    errno = 0;
    nice_value = getpriority(which, who);
    if (nice_value == -1 && errno != 0)
        return -errno;
    return 20 - nice_value;
}
/* END_MEMORY_PROCESS_CALLS */

/* START_FILE_CALLS */
/* mknod(2): FreeBSD's makes device nodes only, and device numbers do not carry over. */
static long
linux_mknod(long path, long mode)
{
    long type = mode & S_IFMT;
    long fd;

    if (type == S_IFIFO)
        return freebsd_raw_syscall(SYS_mkfifoat, AT_FDCWD, path, mode & 07777, 0, 0, 0);
    if (type == S_IFCHR || type == S_IFBLK)
        return -EPERM;
    if (type != 0 && type != S_IFREG)
        return -EINVAL;
    fd = freebsd_raw_syscall(SYS_openat, AT_FDCWD, path, O_CREAT | O_EXCL | O_WRONLY,
                             mode & 07777, 0, 0);
    if (fd < 0)
        return fd;
    freebsd_raw_syscall(SYS_close, fd, 0, 0, 0, 0, 0);
    return 0;
}

/*
 * purpose:  answers readlink(2) of the links Linux keeps in /proc/self for the working directory
 *           and for every descriptor. The guest library turns each relative path into an absolute
 *           one through them, so open("x"), openat(dir, "x"), F_GETPATH and getcwd() all end here;
 *           nothing is mounted on the host's /proc and the host call returned ENOENT for each.
 * input:    path - what the guest asked for; buf, size - where the target goes, not terminated and
 *           cut at size, as readlink(2) does.
 * output:   true and the call's result in *result when the path is one of these links; false for
 *           any other path, which the caller hands to the host.
 * A descriptor that is not open, or has no place in the file system, is EBADF: the guest takes the
 * error for openat() and F_GETPATH, and both owe the program that one. A directory entry the host
 * no longer knows the name of is ENOENT.
 */
static bool
linux_self_link(const char *path, char *buf, long size, long *result)
{
    static const char cwd_link[] = "/proc/self/cwd", fd_links[] = "/proc/self/fd/";
    struct kinfo_file kf;
    char cwd[PATH_MAX];
    const char *target, *digit;
    size_t length;
    long fd = 0, r;

    /* START_SELF_LINK */
    if (strcmp(path, cwd_link) == 0) {
        r = freebsd_raw_syscall(SYS___getcwd, (long)cwd, sizeof(cwd), 0, 0, 0, 0);
        target = cwd;
    } else if (strncmp(path, fd_links, sizeof(fd_links) - 1) == 0) {
        digit = path + sizeof(fd_links) - 1;
        if (*digit == '\0')
            return false;
        for (; *digit >= '0' && *digit <= '9' && fd <= INT_MAX; digit++)
            fd = fd * 10 + (*digit - '0');
        memset(&kf, 0, sizeof(kf));
        kf.kf_structsize = sizeof(kf);
        r = *digit != '\0' || fd > INT_MAX
            ? -EBADF : freebsd_raw_syscall(SYS_fcntl, fd, F_KINFO, (long)&kf, 0, 0, 0);
        if (r >= 0 && kf.kf_type != KF_TYPE_VNODE && kf.kf_type != KF_TYPE_FIFO)
            r = -EBADF;
        target = kf.kf_path;
    } else {
        return false;
    }
    if (r >= 0 && target[0] != '/')
        r = -ENOENT;
    if (r >= 0 && size <= 0)
        r = -EINVAL;
    if (r >= 0) {
        length = strlen(target);
        if (length > (size_t)size)
            length = (size_t)size;
        if (mldr_copyout(buf, target, length) != 0)
            r = -EFAULT;
        else
            r = (long)length;
    }
    *result = r;
    return true;
    /* END_SELF_LINK */
}

static long
linux_readlinkat(long dfd, long path, long buf, long size)
{
    long r;

    if (path != 0 && linux_self_link((const char *)path, (char *)buf, size, &r))
        return r;
    return freebsd_raw_syscall(SYS_readlinkat, dfd, path, buf, size, 0, 0);
}

static long
linux_linkat(long olddfd, long oldpath, long newdfd, long newpath, long flags)
{
    /* AT_SYMLINK_FOLLOW has the same value; AT_EMPTY_PATH (Linux 0x1000) is not offered. */
    if ((flags & ~(long)AT_SYMLINK_FOLLOW) != 0)
        return -EINVAL;
    return freebsd_raw_syscall(SYS_linkat, olddfd, oldpath, newdfd, newpath, flags, 0);
}

/* utimensat(2): the "now"/"omit" markers and AT_SYMLINK_NOFOLLOW differ; a NULL path means the
 * descriptor itself. */
static long
linux_utimensat(long dfd, long path, const struct timespec *uts, long flags)
{
    struct timespec ts[2];
    long times = 0;

    if ((flags & ~0x100L /* Linux AT_SYMLINK_NOFOLLOW */) != 0)
        return -EINVAL;
    if (uts != NULL) {
        if (mldr_copyin(ts, uts, sizeof(ts)) != 0)
            return -EFAULT;
        for (int i = 0; i < 2; i++) {
            if (ts[i].tv_nsec == (1L << 30) - 1)
                ts[i].tv_nsec = UTIME_NOW;
            else if (ts[i].tv_nsec == (1L << 30) - 2)
                ts[i].tv_nsec = UTIME_OMIT;
        }
        times = (long)ts;
    }
    if (path == 0) {
        if (flags != 0)
            return -EINVAL;
        long ret = freebsd_raw_syscall(SYS_futimens, dfd, times, 0, 0, 0, 0);
        /* an O_PATH descriptor (a symbolic link's), as in fchmod */
        if (ret == -EBADF)
            ret = freebsd_raw_syscall(SYS_utimensat, dfd, (long)"", times, AT_EMPTY_PATH, 0, 0);
        return ret;
    }
    return freebsd_raw_syscall(SYS_utimensat, dfd, path, times,
                               (flags & 0x100) ? AT_SYMLINK_NOFOLLOW : 0, 0, 0);
}
/* END_FILE_CALLS */

/* START_XATTR_CALLS
 * The user namespace of extattr(2), as linux_getxattr/linux_setxattr. `nr` is the host call for
 * a path, a link or a descriptor, `target` the matching first argument. */
static long
linux_setxattr_at(long get_nr, long set_nr, long target, long name, long value, long size,
                  long flags)
{
    long r;

    if (flags & 3) {
        r = freebsd_raw_syscall(get_nr, target, EXTATTR_NAMESPACE_USER, name, 0, 0, 0);
        if ((flags & 1) && r >= 0)
            return -EEXIST;
        if ((flags & 2) && r < 0)
            return r;
    }
    r = freebsd_raw_syscall(set_nr, target, EXTATTR_NAMESPACE_USER, name, value, size, 0);
    return r < 0 ? r : 0;
}

static long
linux_fgetxattr(long fd, long name, long value, long size)
{
    long need = freebsd_raw_syscall(SYS_extattr_get_fd, fd, EXTATTR_NAMESPACE_USER, name,
                                    0, 0, 0);

    if (need < 0 || size == 0)
        return need;
    if (need > size)
        return -ERANGE;
    return freebsd_raw_syscall(SYS_extattr_get_fd, fd, EXTATTR_NAMESPACE_USER, name, value,
                               size, 0);
}

/* FreeBSD lists attributes as { length byte, name }, Linux as NUL-terminated names. Both take the
 * same number of bytes, so the list is rewritten in place. */
static long
linux_listxattr(long nr, long target, char *list, size_t size)
{
    long need = freebsd_raw_syscall(nr, target, EXTATTR_NAMESPACE_USER, 0, 0, 0, 0);
    long got, off = 0;

    if (need < 0 || size == 0)
        return need;
    if ((size_t)need > size)
        return -ERANGE;
    got = freebsd_raw_syscall(nr, target, EXTATTR_NAMESPACE_USER, (long)list, (long)size, 0, 0);
    while (off < got) {
        unsigned char n;
        char name[256];
        char zero = '\0';

        if (mldr_copyin(&n, list + off, 1) != 0)
            return -EFAULT;
        if (off + 1 + n > got)
            return -ERANGE;
        if (n != 0) {
            if (mldr_copyin(name, list + off + 1, n) != 0)
                return -EFAULT;
            if (mldr_copyout(list + off, name, n) != 0)
                return -EFAULT;
        }
        if (mldr_copyout(list + off + n, &zero, 1) != 0)
            return -EFAULT;
        off += n + 1;
    }
    return got;
}
/* END_XATTR_CALLS */
