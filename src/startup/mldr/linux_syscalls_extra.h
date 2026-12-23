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
#include <sys/uio.h>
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
/* Non-zero if the 8 bytes at p can be read. sigprocmask copies 16 bytes in before it rejects
 * how = 0, so it answers without side effects. */
static int
mldr_readable8(const void *p)
{
    uintptr_t a = (uintptr_t)p;

    if ((a & 0xfff) > 0xff0 && (a & 0xfff) <= 0xff8)
        a = (a & ~(uintptr_t)0xfff) + 0xff0;
    return freebsd_raw_syscall(SYS_sigprocmask, 0, (long)a, 0, 0, 0, 0) != -EFAULT;
}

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

    if (data != NULL) {
        if (!mldr_readable8(data) || !mldr_readable8(data + 1))
            return -EFAULT;
        ss = (const uint64_t *)(uintptr_t)data[0];
        if (ss != NULL) {
            if (data[1] != sizeof(*ss))
                return -EINVAL;
            if (!mldr_readable8(ss))
                return -EFAULT;
            mldr_guest_wait_mask(*ss, &mask);
        }
    }
    return freebsd_raw_syscall(SYS_pselect, nfds, rd, wr, ex, ts, ss != NULL ? (long)&mask : 0);
}

static long
linux_ppoll(long fds, long nfds, long ts, const uint64_t *set, size_t size)
{
    sigset_t mask;

    if (set != NULL) {
        if (size != sizeof(*set))
            return -EINVAL;
        mldr_guest_wait_mask(*set, &mask);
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

    if (size != sizeof(*set))
        return -EINVAL;
    if (set == NULL)
        return -EFAULT;
    mldr_guest_wait_mask(*set, &mask);
    return freebsd_raw_syscall(SYS_sigsuspend, (long)&mask, 0, 0, 0, 0, 0);
}

static long
linux_rt_sigtimedwait(const uint64_t *set, struct linux_siginfo_compat *info, long timeout,
                      size_t size)
{
    sigset_t host;
    siginfo_t si;
    long r;
    int guest;

    if (size != sizeof(*set))
        return -EINVAL;
    if (set == NULL)
        return -EFAULT;
    mldr_sigset_to_host(*set, &host);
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
        mldr_siginfo_freebsd_to_linux(&si, guest, info);
        /* The converter picks the payload by host signal numbers; SIGCHLD differs. */
        if (r == SIGCHLD) {
            info->_sifields._sigchld.si_pid = si.si_pid;
            info->_sifields._sigchld.si_uid = si.si_uid;
            info->_sifields._sigchld.si_status = si.si_status;
        }
    }
    return guest;
}

static long
linux_rt_sigpending(uint64_t *set, size_t size)
{
    sigset_t host;
    uint64_t bits;
    long r;

    if (size > sizeof(*set))
        return -EINVAL;
    if (set == NULL)
        return -EFAULT;
    sigemptyset(&host);
    r = freebsd_raw_syscall(SYS_sigpending, (long)&host, 0, 0, 0, 0, 0);
    if (r < 0)
        return r;
    bits = mldr_sigset_to_guest(&host);
    memcpy(set, &bits, size);
    return 0;
}

/* Linux waitid(2) on wait6(2). Linux options: WNOHANG 1, WSTOPPED 2, WEXITED 4, WCONTINUED 8,
 * WNOWAIT 0x1000000. */
static long
linux_waitid(int idtype, long id, struct linux_siginfo_compat *info, long options)
{
    int host = 0, type;
    siginfo_t si;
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
        memset(info, 0, sizeof(*info));
        if (r > 0) {
            int status = si.si_status;
            int sig;

            if (si.si_code == CLD_EXITED)
                status &= 0xff;
            else if ((sig = bsdos_signo_host_to_guest(status)) > 0)
                status = sig;
            info->si_signo = bsdos_signo_host_to_guest(SIGCHLD);
            info->si_code = si.si_code;
            info->_sifields._sigchld.si_pid = si.si_pid;
            info->_sifields._sigchld.si_uid = si.si_uid;
            info->_sifields._sigchld.si_status = status;
        }
    }
    return 0;
}
/* END_WAIT_CALLS */

/* START_FD_CALLS */
/* Same redirection as write(2): see the eventfd registry. */
static long
linux_writev(long fd, long iov, long cnt)
{
    int peer = mldr_eventfd_peer((int)fd);

    return freebsd_raw_syscall(SYS_writev, peer >= 0 ? peer : fd, iov, cnt, 0, 0, 0);
}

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

/* getsockname(2) / getpeername(2), host number in nr. */
static long
linux_getname(long nr, long fd, void *uaddr, int *ulen)
{
    union {
        struct sockaddr_storage ss;
        unsigned char b[sizeof(struct sockaddr_storage) + 1];
    } k;
    socklen_t klen = sizeof(k.ss);
    long r;
    int cap;

    if (ulen == NULL)
        return -EFAULT;
    cap = *ulen;
    if (cap < 0)
        return -EINVAL;
    memset(&k, 0, sizeof(k));
    r = freebsd_raw_syscall(nr, fd, (long)&k, (long)&klen, 0, 0, 0);
    if (r < 0)
        return r;
    if (klen > sizeof(k.ss))
        klen = sizeof(k.ss);
    klen = mldr_sockaddr_freebsd_to_linux(k.b, klen);
    if (cap != 0) {
        if (uaddr == NULL)
            return -EFAULT;
        memcpy(uaddr, k.b, (socklen_t)cap < klen ? (socklen_t)cap : klen);
    }
    *ulen = (int)klen;
    return 0;
}
/* END_FD_CALLS */

/* START_MEMORY_PROCESS_CALLS */
/* Linux defines only the "resident" bit of a mincore byte and wants an aligned address. */
static long
linux_mincore(long addr, size_t len, unsigned char *vec)
{
    long r;

    if ((addr & 4095) != 0)
        return -EINVAL;
    r = freebsd_raw_syscall(SYS_mincore, addr, (long)len, (long)vec, 0, 0, 0);
    if (r == 0) {
        for (size_t i = 0; i < (len + 4095) / 4096; i++)
            vec[i] &= 1;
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
        memcpy(buf, target, length);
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
        for (int i = 0; i < 2; i++) {
            ts[i] = uts[i];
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
        return freebsd_raw_syscall(SYS_futimens, dfd, times, 0, 0, 0, 0);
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
        long n = (unsigned char)list[off];

        if (off + 1 + n > got)
            return -ERANGE;
        memmove(list + off, list + off + 1, (size_t)n);
        list[off + n] = '\0';
        off += n + 1;
    }
    return got;
}
/* END_XATTR_CALLS */
