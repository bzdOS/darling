#!/usr/bin/env python3
"""Generate linux-syscall-coverage.xml: which Linux x86_64 syscalls mldr handles.

Usage: linux-syscall-coverage.py [--src FILE] [--logs DIR] [--out FILE]
       linux-syscall-coverage.py --check [--src FILE] [--guest DIR]
Handled numbers come from the dispatch switch in freebsd_syscall_trap.c;
enosys-seen from "unhandled Linux syscall N" lines in logs; chrome="yes"
when such a line is in a log whose name contains "chrome".

--check compares the switch with the numbers the guest library can issue (every
__NR_<name> used under darling/src/libsystem_kernel, outside comments and
branches the x86_64 build drops) and fails on a number that is neither
dispatched nor listed in NOT_HANDLED with a reason. It reads the sources only;
callers of __linux_syscall() outside that directory are not seen.
"""
import argparse, collections, glob, os, re, sys
from xml.sax.saxutils import quoteattr

NAMES = """read write open close stat fstat lstat poll lseek mmap mprotect munmap brk rt_sigaction
rt_sigprocmask rt_sigreturn ioctl pread64 pwrite64 readv writev access pipe select sched_yield mremap
msync mincore madvise shmget shmat shmctl dup dup2 pause nanosleep getitimer alarm setitimer getpid
sendfile socket connect accept sendto recvfrom sendmsg recvmsg shutdown bind listen getsockname
getpeername socketpair setsockopt getsockopt clone fork vfork execve exit wait4 kill uname semget
semop semctl shmdt msgget msgsnd msgrcv msgctl fcntl flock fsync fdatasync truncate ftruncate
getdents getcwd chdir fchdir rename mkdir rmdir creat link unlink symlink readlink chmod fchmod chown
fchown lchown umask gettimeofday getrlimit getrusage sysinfo times ptrace getuid syslog getgid setuid
setgid geteuid getegid setpgid getppid getpgrp setsid setreuid setregid getgroups setgroups setresuid
getresuid setresgid getresgid getpgid setfsuid setfsgid getsid capget capset rt_sigpending
rt_sigtimedwait rt_sigqueueinfo rt_sigsuspend sigaltstack utime mknod uselib personality ustat statfs
fstatfs sysfs getpriority setpriority sched_setparam sched_getparam sched_setscheduler
sched_getscheduler sched_get_priority_max sched_get_priority_min sched_rr_get_interval mlock munlock
mlockall munlockall vhangup modify_ldt pivot_root _sysctl prctl arch_prctl adjtimex setrlimit chroot
sync acct settimeofday mount umount2 swapon swapoff reboot sethostname setdomainname iopl ioperm
create_module init_module delete_module get_kernel_syms query_module quotactl nfsservctl getpmsg
putpmsg afs_syscall tuxcall security gettid readahead setxattr lsetxattr fsetxattr getxattr lgetxattr
fgetxattr listxattr llistxattr flistxattr removexattr lremovexattr fremovexattr tkill time futex
sched_setaffinity sched_getaffinity set_thread_area io_setup io_destroy io_getevents io_submit
io_cancel get_thread_area lookup_dcookie epoll_create epoll_ctl_old epoll_wait_old remap_file_pages
getdents64 set_tid_address restart_syscall semtimedop fadvise64 timer_create timer_settime
timer_gettime timer_getoverrun timer_delete clock_settime clock_gettime clock_getres clock_nanosleep
exit_group epoll_wait epoll_ctl tgkill utimes vserver mbind set_mempolicy get_mempolicy mq_open
mq_unlink mq_timedsend mq_timedreceive mq_notify mq_getsetattr kexec_load waitid add_key request_key
keyctl ioprio_set ioprio_get inotify_init inotify_add_watch inotify_rm_watch migrate_pages openat
mkdirat mknodat fchownat futimesat newfstatat unlinkat renameat linkat symlinkat readlinkat fchmodat
faccessat pselect6 ppoll unshare set_robust_list get_robust_list splice tee sync_file_range vmsplice
move_pages utimensat epoll_pwait signalfd timerfd_create eventfd fallocate timerfd_settime
timerfd_gettime accept4 signalfd4 eventfd2 epoll_create1 dup3 pipe2 inotify_init1 preadv pwritev
rt_tgsigqueueinfo perf_event_open recvmmsg fanotify_init fanotify_mark prlimit64 name_to_handle_at
open_by_handle_at clock_adjtime syncfs sendmmsg setns getcpu process_vm_readv process_vm_writev kcmp
finit_module sched_setattr sched_getattr renameat2 seccomp getrandom memfd_create kexec_file_load bpf
execveat userfaultfd membarrier mlock2 copy_file_range preadv2 pwritev2 pkey_mprotect pkey_alloc
pkey_free statx io_pgetevents rseq""".split()
TABLE = {i: n for i, n in enumerate(NAMES)}
# 335..423 are unassigned on x86_64; 424+ are the common numbering.
for i, n in enumerate("""pidfd_send_signal io_uring_setup io_uring_enter io_uring_register open_tree
move_mount fsopen fsconfig fsmount fspick pidfd_open clone3 close_range openat2 pidfd_getfd faccessat2
process_madvise epoll_pwait2 mount_setattr quotactl_fd landlock_create_ruleset landlock_add_rule
landlock_restrict_self memfd_secret process_mrelease futex_waitv set_mempolicy_home_node cachestat
fchmodat2 map_shadow_stack futex_wake futex_wait futex_requeue""".split()):
    TABLE[424 + i] = n

# Numbers the guest can issue and mldr answers with ENOSYS, each with the reason.
NOT_HANDLED = {
    25: "mremap: FreeBSD has none; the one caller, vm_map realloc, reports KERN_FAILURE",
    64: "semget: the guest SysV semaphore wrappers are broken themselves",
    65: "semop: see semget",
    66: "semctl: see semget",
    103: "syslog: kernel log ring, no FreeBSD counterpart",
    135: "personality: posix_spawn DISABLE_ASLR only, result ignored",
    161: "chroot: privileged, and the wrapper passes the unexpanded guest path",
    170: "sethostname: changes host configuration",
    171: "setdomainname: changes host configuration",
    289: "signalfd4: no FreeBSD counterpart",
    300: "fanotify_init: no FreeBSD counterpart",
    301: "fanotify_mark: no FreeBSD counterpart",
    303: "name_to_handle_at: handles are not Linux-compatible and need privilege",
    304: "open_by_handle_at: see name_to_handle_at",
}

def handled(src):
    t = open(src, errors="replace").read()
    # Numbers may be defined in a header that sits next to the switch.
    text = t
    for inc in re.findall(r'^#include\s+"([^"]+)"', t, re.M):
        path = os.path.join(os.path.dirname(src), inc)
        if os.path.isfile(path):
            text += open(path, errors="replace").read()
    defs = {m.group(1): int(m.group(2)) for m in
            re.finditer(r"#define\s+LINUX_SYS_(\w+)\s+(\d+)", text)}
    a = t.index("dispatch_linux_syscall_host_errno(unsigned")
    b = t.index("\ndispatch_linux_syscall(unsigned", a)
    body = t[a:b]
    nrs = set()
    for m in re.finditer(r"^\s{4}case\s+(LINUX_SYS_\w+|\d+)\s*:", body, re.M):
        v = m.group(1)
        nrs.add(int(v) if v.isdigit() else defs.get(v[10:]))
    nrs.discard(None)
    return nrs, defs

def condition(expr, table):
    """True or False when the x86_64 guest build settles an #if expression, else None."""
    if "(" in re.sub(r"defined\s*\(\s*\w+\s*\)", "", expr) or expr.endswith("\\"):
        return None
    def atom(a):
        a = a.strip()
        bare = a.lstrip("! ")
        m = re.fullmatch(r"defined\s*(?:\(\s*(\w+)\s*\)|\s(\w+))", bare)
        v = None
        if bare in ("0", "1"):
            v = bare == "1"
        elif m:
            x = m.group(1) or m.group(2)
            if x.startswith("__NR_"):
                v = x[5:] in table
            elif x == "__x86_64__":
                v = True
            elif x in ("__i386__", "__arm__", "__arm64__", "__aarch64__"):
                v = False
        return None if v is None else v != (a[:len(a) - len(bare)].count("!") % 2 == 1)
    alts = []
    for alt in expr.split("||"):
        terms = [atom(t) for t in alt.split("&&")]
        alts.append(False if False in terms else None if None in terms else True)
    return True if True in alts else None if None in alts else False

def live_lines(text, table):
    """(number, line) of the lines the x86_64 build may compile, comments removed."""
    text = re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: "\n" * m.group().count("\n"), text, flags=re.S)
    stack = []  # [enclosing block is live, this block is live, an earlier branch was surely taken]
    for ln, line in enumerate(text.split("\n"), 1):
        d = re.match(r"\s*#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)", line)
        if not d:
            if not stack or stack[-1][1]:
                yield ln, line
            continue
        kind, expr = d.group(1), d.group(2).strip()
        if kind in ("ifdef", "ifndef"):
            expr = ("!" if kind == "ifndef" else "") + f"defined({expr})"
        if kind == "endif":
            if stack:
                stack.pop()
        elif kind.startswith("if"):
            up, v = not stack or stack[-1][1], condition(expr, table)
            stack.append([up, up and v is not False, v is True])
        elif stack:
            up, _, taken = stack[-1]
            v = None if kind == "else" else condition(expr, table)
            stack[-1][1] = up and not taken and v is not False
            stack[-1][2] = taken or v is True

def issued(guest):
    """{number: "file:line"} of the first use of every __NR_<name> in the guest library."""
    hdrs = os.path.join(guest, "emulation", "include", "linux_premigration", "linux-syscalls")
    with open(os.path.join(hdrs, "linux-x86_64.h")) as f:
        table = {m.group(1): int(m.group(2)) for m in
                 re.finditer(r"^#define\s+__NR_(\w+)\s+(\d+)", f.read(), re.M)}
    out = {}
    for root, dirs, files in os.walk(guest):
        # The number tables themselves are not callers.
        dirs[:] = sorted(d for d in dirs if os.path.join(root, d) != hdrs)
        for name in sorted(files):
            if not name.endswith((".c", ".h", ".S", ".s", ".cpp", ".m")):
                continue
            path = os.path.join(root, name)
            with open(path, errors="replace") as f:
                text = f.read()
            for ln, line in live_lines(text, table):
                for call in re.findall(r"\b__NR_(\w+)", line):
                    # Names absent from the x86_64 table belong to other architectures.
                    if call in table:
                        out.setdefault(table[call], f"{os.path.relpath(path, guest)}:{ln}")
    return out

def check(src, guest):
    have, _ = handled(src)
    need = issued(guest)
    missing = sorted(n for n in need if n not in have and n not in NOT_HANDLED)
    stale = sorted(n for n in NOT_HANDLED if n in have or n not in need)
    for n in missing:
        print(f"linux-syscalls: {n} {TABLE.get(n, 'unknown')} is issued at {need[n]} "
              "and mldr does not dispatch it")
    for n in stale:
        why = "is dispatched" if n in have else "is not issued by the guest"
        print(f"linux-syscalls: NOT_HANDLED lists {n} {TABLE.get(n, 'unknown')}, which {why}")
    ok = bool(need) and not missing and not stale
    print(f"LINUX-SYSCALLS {'pass' if ok else 'FAIL'} issued={len(need)} "
          f"dispatched={len(have & set(need))} not-handled={len(NOT_HANDLED)} "
          f"missing={len(missing)} stale={len(stale)}")
    return 0 if ok else 1

def seen(logdir):
    cnt = collections.Counter(); chrome = set()
    for f in sorted(glob.glob(os.path.join(logdir, "*.log"))):
        ch = "chrome" in os.path.basename(f).lower()
        try:
            for line in open(f, errors="replace"):
                m = re.search(r"unhandled Linux syscall (\d+)", line)
                if m:
                    n = int(m.group(1)); cnt[n] += 1
                    if ch: chrome.add(n)
        except OSError:
            pass
    return cnt, chrome

def main():
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=os.path.join(here, "..", "src/startup/mldr/freebsd_syscall_trap.c"))
    ap.add_argument("--logs", default="/opt/darling/build")
    ap.add_argument("--out", default=os.path.join(here, "linux-syscall-coverage.xml"))
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--guest", default=os.path.join(here, "..", "src/external/xnu/darling/src/libsystem_kernel"))
    a = ap.parse_args()
    if a.check:
        sys.exit(check(a.src, a.guest))
    h, defs = handled(a.src)
    for n, v in defs.items(): TABLE.setdefault(v, n)
    cnt, chrome = seen(a.logs)
    allnr = sorted(set(TABLE) | h | set(cnt))
    out = ['<?xml version="1.0" encoding="UTF-8"?>', "<linux-syscall-coverage arch=\"x86_64\">"]
    for n in allnr:
        name = TABLE.get(n, "unknown")
        if n in h:
            st = "handled"
            reason = "ENOSYS seen in older logs, dispatched since" if n in cnt else ""
        elif n in cnt: st, reason = "enosys-seen", "unhandled Linux syscall line in logs"
        else: st, reason = "unhandled", "not dispatched, never seen in logs"
        c = "yes" if n in chrome else ("unknown" if st == "unhandled" else "no")
        out.append(f'  <syscall nr="{n}" name={quoteattr(name)} status="{st}" '
                   f'seen-count="{cnt.get(n,0)}" chrome="{c}" reason={quoteattr(reason)}/>')
    out.append("</linux-syscall-coverage>")
    open(a.out, "w").write("\n".join(out) + "\n")
    s = collections.Counter(re.findall(r'status="([^"]+)"', "\n".join(out)))
    print(dict(s))
main()
