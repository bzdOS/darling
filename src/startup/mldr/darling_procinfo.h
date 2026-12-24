/*
 * proc_pidinfo and KERN_PROC for the guest, which has no /proc. A private prctl option answers from kern.proc.* of the
 * host in Darwin's layouts:
 *
 *     prctl(DARLING_PR_PROC, what, pid, arg, buffer, size)    returns the bytes written, or -errno
 *
 * what is a proc_pidinfo flavor or one of DARLING_PROC_*. Whether a pid belongs to the guest is not decided here: the
 * guest library asks darlingserver about every pid. The user and group ids are the guest's and it fills them as well.
 * An older loader answers EINVAL to the unknown option.
 *
 * Included by freebsd_syscall_trap.c, runs in its trap handler: raw system calls only, large tables are mapped.
 */
#ifndef MLDR_DARLING_PROCINFO_H
#define MLDR_DARLING_PROCINFO_H

#include "loader.h"
#include <sys/param.h>
#include <sys/proc.h> /* S* process states, P_* flags */
#include <stdbool.h>

/* START_MLDR_DARLING_PROC */
#define DARLING_PR_PROC    0x44505243 /* "DPRC", the guest library has the same values */

#define DARLING_PROC_PROBE 0      /* 0 from a loader which has this option */
#define DARLING_PROC_KINFO 0x100  /* Darwin struct kinfo_proc of pid */
#define DARLING_PROC_PIDS  0x101  /* struct mldr_proc_id of every process of this user */
#define DARLING_PROC_ARGS  0x102  /* struct mldr_proc_args of pid and the strings behind it */
#define DARLING_PROC_PEERPID 0x103 /* int32 pid at the other end of the local socket arg, for LOCAL_PEERPID */
#define DARLING_PROC_SIGWATCH 0x104 /* a queue counting the sends of guest signal arg to this process: its descriptor */
#define DARLING_PROC_SIGCOUNT 0x105 /* int32 sends since the last call, of the queue arg */
#define DARLING_PROC_EXEC_DONE 0x106 /* returns when the exec pid is in is over */

/* proc_pidinfo flavors, Darwin's numbers */
#define DARWIN_PROC_PIDLISTFDS                1
#define DARWIN_PROC_PIDTASKALLINFO            2
#define DARWIN_PROC_PIDTBSDINFO               3
#define DARWIN_PROC_PIDTASKINFO               4
#define DARWIN_PROC_PIDTHREADINFO             5
#define DARWIN_PROC_PIDLISTTHREADS            6
#define DARWIN_PROC_PIDREGIONINFO             7
#define DARWIN_PROC_PIDREGIONPATHINFO         8
#define DARWIN_PROC_PIDT_SHORTBSDINFO        13
#define DARWIN_PROC_PIDUNIQIDENTIFIERINFO    17
#define DARWIN_PROC_PIDREGIONPATH            31

struct mldr_proc_id {
    int32_t pid, ppid, pgid, sid, zombie;
};

struct mldr_proc_args {
    int32_t argc;
    int32_t host_path; /* the executable path which follows is the host's */
    /* executable path, NUL, one more NUL, then argc strings */
};

struct mldr_darwin_proc_bsdinfo {
    uint32_t pbi_flags, pbi_status, pbi_xstatus, pbi_pid, pbi_ppid;
    uint32_t pbi_uid, pbi_gid, pbi_ruid, pbi_rgid, pbi_svuid, pbi_svgid, rfu_1;
    char     pbi_comm[16];
    char     pbi_name[32];
    uint32_t pbi_nfiles, pbi_pgid, pbi_pjobc, e_tdev, e_tpgid;
    int32_t  pbi_nice;
    uint64_t pbi_start_tvsec, pbi_start_tvusec;
};
_Static_assert(sizeof(struct mldr_darwin_proc_bsdinfo) == 136, "Darwin proc_bsdinfo layout");

struct mldr_darwin_proc_bsdshortinfo {
    uint32_t pbsi_pid, pbsi_ppid, pbsi_pgid, pbsi_status;
    char     pbsi_comm[16];
    uint32_t pbsi_flags, pbsi_uid, pbsi_gid, pbsi_ruid, pbsi_rgid, pbsi_svuid, pbsi_svgid, pbsi_rfu;
};
_Static_assert(sizeof(struct mldr_darwin_proc_bsdshortinfo) == 64, "Darwin proc_bsdshortinfo layout");

struct mldr_darwin_proc_taskinfo {
    uint64_t pti_virtual_size, pti_resident_size, pti_total_user, pti_total_system;
    uint64_t pti_threads_user, pti_threads_system;
    int32_t  pti_policy, pti_faults, pti_pageins, pti_cow_faults, pti_messages_sent, pti_messages_received;
    int32_t  pti_syscalls_mach, pti_syscalls_unix, pti_csw, pti_threadnum, pti_numrunning, pti_priority;
};
_Static_assert(sizeof(struct mldr_darwin_proc_taskinfo) == 96, "Darwin proc_taskinfo layout");

struct mldr_darwin_proc_taskallinfo {
    struct mldr_darwin_proc_bsdinfo  pbsd;
    struct mldr_darwin_proc_taskinfo ptinfo;
};
_Static_assert(sizeof(struct mldr_darwin_proc_taskallinfo) == 232, "Darwin proc_taskallinfo layout");

struct mldr_darwin_proc_threadinfo {
    uint64_t pth_user_time, pth_system_time;
    int32_t  pth_cpu_usage, pth_policy, pth_run_state, pth_flags, pth_sleep_time;
    int32_t  pth_curpri, pth_priority, pth_maxpriority;
    char     pth_name[64];
};
_Static_assert(sizeof(struct mldr_darwin_proc_threadinfo) == 112, "Darwin proc_threadinfo layout");

struct mldr_darwin_proc_uniqidentifierinfo {
    uint8_t  p_uuid[16];
    uint64_t p_uniqueid, p_puniqueid;
    int32_t  p_idversion;
    uint32_t p_reserve2;
    uint64_t p_reserve3, p_reserve4;
};
_Static_assert(sizeof(struct mldr_darwin_proc_uniqidentifierinfo) == 56, "Darwin proc_uniqidentifierinfo layout");

struct mldr_darwin_proc_regioninfo {
    uint32_t pri_protection, pri_max_protection, pri_inheritance, pri_flags;
    uint64_t pri_offset;
    uint32_t pri_behavior, pri_user_wired_count, pri_user_tag, pri_pages_resident;
    uint32_t pri_pages_shared_now_private, pri_pages_swapped_out, pri_pages_dirtied, pri_ref_count;
    uint32_t pri_shadow_depth, pri_share_mode, pri_private_pages_resident, pri_shared_pages_resident;
    uint32_t pri_obj_id, pri_depth;
    uint64_t pri_address, pri_size;
};
_Static_assert(sizeof(struct mldr_darwin_proc_regioninfo) == 96, "Darwin proc_regioninfo layout");

struct mldr_darwin_vinfo_stat {
    uint32_t vst_dev;
    uint16_t vst_mode, vst_nlink;
    uint64_t vst_ino;
    uint32_t vst_uid, vst_gid;
    int64_t  vst_times[8]; /* access, modification, change, birth: seconds and nanoseconds */
    int64_t  vst_size, vst_blocks;
    int32_t  vst_blksize;
    uint32_t vst_flags, vst_gen, vst_rdev;
    int64_t  vst_qspare[2];
};
_Static_assert(sizeof(struct mldr_darwin_vinfo_stat) == 136, "Darwin vinfo_stat layout");

struct mldr_darwin_proc_regionwithpathinfo {
    struct mldr_darwin_proc_regioninfo prp_prinfo;
    struct mldr_darwin_vinfo_stat      vi_stat;
    int32_t vi_type, vi_pad, vi_fsid[2];
    char    vip_path[1024];
};
_Static_assert(sizeof(struct mldr_darwin_proc_regionwithpathinfo) == 1272, "Darwin proc_regionwithpathinfo layout");

struct mldr_darwin_proc_regionpath {
    uint64_t prpo_addr, prpo_regionlength;
    char     prpo_path[1024];
};
_Static_assert(sizeof(struct mldr_darwin_proc_regionpath) == 1040, "Darwin proc_regionpath layout");

struct mldr_darwin_proc_fdinfo {
    int32_t  proc_fd;
    uint32_t proc_fdtype;
};

/* struct kinfo_proc: extern_proc, then eproc. The guest library asserts the same offsets against its headers. */
struct mldr_darwin_kinfo_proc {
    int64_t  p_starttime_sec;
    int32_t  p_starttime_usec, p_starttime_pad;
    uint8_t  p_skip0[16];
    int32_t  p_flag;
    int8_t   p_stat;
    uint8_t  p_skip1[3];
    int32_t  p_pid, p_oppid;
    uint8_t  p_skip2[192];
    uint8_t  p_priority, p_usrpri;
    int8_t   p_nice;
    char     p_comm[17];
    uint8_t  p_skip3[36];
    uint8_t  e_skip0[96];
    uint32_t p_ruid, p_svuid, p_rgid, p_svgid;
    uint8_t  e_skip1[12];          /* up to e_ucred.cr_uid, past cr_ref */
    uint32_t cr_uid;
    int16_t  cr_ngroups, cr_pad;
    uint32_t cr_groups[16];
    uint8_t  e_skip2[68];
    int32_t  e_ppid, e_pgid;
    int16_t  e_jobc, e_pad;
    uint32_t e_tdev;
    int32_t  e_tpgid;
    uint8_t  e_skip3[32];
    int32_t  e_flag;
    uint8_t  e_skip4[32];
};
_Static_assert(sizeof(struct mldr_darwin_kinfo_proc) == 648, "Darwin kinfo_proc size");
_Static_assert(offsetof(struct mldr_darwin_kinfo_proc, p_flag) == 32, "p_flag");
_Static_assert(offsetof(struct mldr_darwin_kinfo_proc, p_pid) == 40, "p_pid");
_Static_assert(offsetof(struct mldr_darwin_kinfo_proc, p_comm) == 243, "p_comm");
_Static_assert(offsetof(struct mldr_darwin_kinfo_proc, p_ruid) == 392, "p_ruid");
_Static_assert(offsetof(struct mldr_darwin_kinfo_proc, cr_uid) == 420, "cr_uid");
_Static_assert(offsetof(struct mldr_darwin_kinfo_proc, e_ppid) == 560, "e_ppid");
_Static_assert(offsetof(struct mldr_darwin_kinfo_proc, e_tdev) == 572, "e_tdev");
_Static_assert(offsetof(struct mldr_darwin_kinfo_proc, e_flag) == 612, "e_flag");

#define DARWIN_P_CONTROLT   0x00000002
#define DARWIN_P_TRACED     0x00000800
#define DARWIN_EPROC_CTTY      0x01
#define DARWIN_EPROC_SLEADER   0x02
#define DARWIN_PROC_FLAG_TRACED    0x02
#define DARWIN_PROC_FLAG_SLEADER   0x20
#define DARWIN_PROC_FLAG_CTTY      0x40
#define DARWIN_PROC_FLAG_CONTROLT  0x80

bool __mldr_fd_is_private(int fd); /* mldr.c */

/* a table of kern.proc.<what>.<id>, mapped */
struct mldr_proc_table {
    char  *data;
    size_t size, len;
};

static long
mldr_proc_sysctl(int what, int id, void *old, size_t *len)
{
    int mib[4] = { CTL_KERN, KERN_PROC, what, id };
    return freebsd_raw_syscall(SYS___sysctl, (long)mib, 4, (long)old, (long)len, 0, 0);
}

static long
mldr_proc_map(size_t size)
{
    return freebsd_raw_syscall(SYS_mmap, 0, (long)size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
}

static void
mldr_proc_unmap(const void *p, size_t size)
{
    freebsd_raw_syscall(SYS_munmap, (long)p, (long)size, 0, 0, 0, 0);
}

static long
mldr_proc_table_get(int what, int id, struct mldr_proc_table *t)
{
    for (int attempt = 0; attempt < 4; attempt++) {
        size_t len = 0;
        long r = mldr_proc_sysctl(what, id, NULL, &len);
        if (r < 0)
            return r;
        /* the descriptor and map tables are cut short without an error, so leave room for them to grow */
        size_t size = (len * 2 + 65536) << attempt;
        long p = mldr_proc_map(size);
        if (p < 0)
            return p;
        len = size;
        r = mldr_proc_sysctl(what, id, (void *)p, &len);
        if (r >= 0) {
            t->data = (char *)p;
            t->size = size;
            t->len = len;
            return 0;
        }
        mldr_proc_unmap((void *)p, size);
        if (r != -ENOMEM)
            return r;
    }
    return -ENOMEM;
}

static long
mldr_proc_kinfo(int pid, struct kinfo_proc *kp)
{
    size_t len = sizeof(*kp);
    long r = mldr_proc_sysctl(KERN_PROC_PID, pid, kp, &len);
    if (r < 0)
        return r;
    return len < sizeof(*kp) ? -ESRCH : 0;
}

/* START_PROC_EXEC_DONE
 * purpose: DARLING_PROC_EXEC_DONE, for the parent in posix_spawn(), whose child has passed the point of no return: be
 *   done when it is the new program, as in XNU.
 * An exec of the host closes the close-on-exec descriptors, which is what the parent sees, before it puts the new
 * arguments in place, and the path and the name of a process of the guest come from its arguments. P_INEXEC goes in
 * the same locked step that brings them. The end of the process ends the wait as well.
 */
static long
mldr_proc_exec_done(int pid)
{
    const struct timespec moment = { 0, 20000 };
    struct kinfo_proc kp;

    while (mldr_proc_kinfo(pid, &kp) == 0 && (kp.ki_flag & P_INEXEC) != 0)
        freebsd_raw_syscall(SYS_nanosleep, (long)&moment, 0, 0, 0, 0, 0);
    return 0;
}
/* END_PROC_EXEC_DONE */

/*
 * An exec of the guest starts mldr as "<path of mldr>!<host path of the executable>", followed by the guest's argv. The
 * launcher and a script's first line start it as "<path of mldr>", followed by the host path, which is argv[0] too.
 * Returns the host path and points argv at the guest's arguments; NULL and the first argument when mldr is not in front.
 */
static const char *
mldr_proc_host_path(const char *args, size_t len, const char **argv)
{
    const char *next = args + strlen(args) + 1;
    const char *bang = strchr(args, '!');
    const char *mldr_end = bang != NULL ? bang : next - 1;

    *argv = args;
    /* the server starts the first process by the bare name */
    if (mldr_end - args < 4 || memcmp(mldr_end - 4, "mldr", 4) != 0 || (mldr_end - args > 4 && mldr_end[-5] != '/'))
        return NULL;
    if (bang == NULL && (next >= args + len || *next != '/'))
        return NULL;
    *argv = next;
    return bang != NULL ? bang + 1 : next;
}

extern struct load_results mldr_load_results;

/* how much of the argv[0] that is a host path mldr takes away before the guest sees it (vchroot_unexpand_interpreter) */
static size_t
mldr_proc_root_prefix(const char *path)
{
    return mldr_root_prefix(&mldr_load_results, path);
}

/*
 * ki_comm is "mldr" for every guest process, so the name comes from the arguments: the host path behind mldr, which
 * stays in front of the guest's argv whatever their length.
 */
static void
mldr_proc_name(const struct kinfo_proc *kp, char *out, size_t outsize)
{
    const size_t size = 8192;
    const char *name = kp->ki_comm;
    long p = mldr_proc_map(size);

    if (p >= 0) {
        size_t len = size - 1; /* the mapping is zeroed, so the string always ends */
        long r = mldr_proc_sysctl(KERN_PROC_ARGS, kp->ki_pid, (void *)p, &len);
        if ((r >= 0 || r == -ENOMEM) && len > 0 && *(const char *)p != '\0') {
            const char *argv;
            const char *path = mldr_proc_host_path((const char *)p, len, &argv);
            if (path == NULL)
                path = (const char *)p;
            const char *slash = strrchr(path, '/');
            name = slash != NULL && slash[1] != '\0' ? slash + 1 : path;
        }
    }
    strlcpy(out, name, outsize);
    if (p >= 0)
        mldr_proc_unmap((void *)p, size);
}

static uint32_t
mldr_proc_status(const struct kinfo_proc *kp)
{
    /* SIDL..SZOMB have Darwin's values, the waiting states beyond them are sleeping there */
    return kp->ki_stat >= SIDL && kp->ki_stat <= SZOMB ? (uint32_t)kp->ki_stat : SSLEEP;
}

static uint32_t
mldr_proc_tdev(const struct kinfo_proc *kp)
{
    return kp->ki_tdev == (uint64_t)NODEV ? UINT32_MAX : (uint32_t)kp->ki_tdev;
}

static uint32_t
mldr_proc_flags(const struct kinfo_proc *kp)
{
    uint32_t flags = 0;
    if (kp->ki_flag & P_TRACED)
        flags |= DARWIN_PROC_FLAG_TRACED;
    if (kp->ki_kiflag & KI_SLEADER)
        flags |= DARWIN_PROC_FLAG_SLEADER;
    if (kp->ki_kiflag & KI_CTTY)
        flags |= DARWIN_PROC_FLAG_CTTY;
    if (kp->ki_tdev != (uint64_t)NODEV)
        flags |= DARWIN_PROC_FLAG_CONTROLT;
    return flags;
}

static void
mldr_proc_bsdinfo(const struct kinfo_proc *kp, struct mldr_darwin_proc_bsdinfo *out)
{
    memset(out, 0, sizeof(*out));
    out->pbi_flags = mldr_proc_flags(kp);
    out->pbi_status = mldr_proc_status(kp);
    out->pbi_pid = kp->ki_pid;
    out->pbi_ppid = kp->ki_ppid;
    mldr_proc_name(kp, out->pbi_name, sizeof(out->pbi_name));
    strlcpy(out->pbi_comm, out->pbi_name, sizeof(out->pbi_comm));
    out->pbi_pgid = kp->ki_pgid;
    out->pbi_pjobc = kp->ki_jobc;
    out->e_tdev = mldr_proc_tdev(kp);
    out->e_tpgid = kp->ki_tpgid > 0 ? kp->ki_tpgid : 0;
    out->pbi_nice = kp->ki_nice;
    out->pbi_start_tvsec = kp->ki_start.tv_sec;
    out->pbi_start_tvusec = kp->ki_start.tv_usec;
}

static uint64_t
mldr_proc_nanoseconds(const struct timeval *tv)
{
    return (uint64_t)tv->tv_sec * 1000000000ull + (uint64_t)tv->tv_usec * 1000ull;
}

/* the threads of pid, one struct kinfo_proc each */
#define MLDR_PROC_EACH_THREAD(t, kp) \
    for (size_t off = 0; off + sizeof(struct kinfo_proc) <= (t).len && \
        ((kp) = (const struct kinfo_proc *)((t).data + off))->ki_structsize > 0; off += (kp)->ki_structsize)

static long
mldr_proc_taskinfo(const struct kinfo_proc *kp, struct mldr_darwin_proc_taskinfo *out)
{
    int mib[2] = { CTL_HW, HW_PAGESIZE };
    int pagesize = 0;
    size_t len = sizeof(pagesize);
    long r = freebsd_raw_syscall(SYS___sysctl, (long)mib, 2, (long)&pagesize, (long)&len, 0, 0);
    if (r < 0)
        return r;

    memset(out, 0, sizeof(*out));
    out->pti_virtual_size = kp->ki_size;
    out->pti_resident_size = (uint64_t)kp->ki_rssize * (uint64_t)pagesize;
    out->pti_total_user = out->pti_threads_user = mldr_proc_nanoseconds(&kp->ki_rusage.ru_utime);
    out->pti_total_system = out->pti_threads_system = mldr_proc_nanoseconds(&kp->ki_rusage.ru_stime);
    out->pti_policy = 1; /* POLICY_TIMESHARE */
    out->pti_faults = (int32_t)(kp->ki_rusage.ru_minflt + kp->ki_rusage.ru_majflt);
    out->pti_pageins = (int32_t)kp->ki_rusage.ru_majflt;
    out->pti_cow_faults = (int32_t)kp->ki_cow;
    out->pti_csw = (int32_t)(kp->ki_rusage.ru_nvcsw + kp->ki_rusage.ru_nivcsw);
    out->pti_threadnum = kp->ki_numthreads;
    out->pti_priority = 31 - kp->ki_nice; /* Darwin's base priority of a task */

    struct mldr_proc_table t;
    if (mldr_proc_table_get(KERN_PROC_PID | KERN_PROC_INC_THREAD, kp->ki_pid, &t) == 0) {
        const struct kinfo_proc *thread;
        MLDR_PROC_EACH_THREAD(t, thread) {
            if (thread->ki_stat == SRUN)
                out->pti_numrunning++;
        }
        mldr_proc_unmap(t.data, t.size);
    }
    return 0;
}

static void
mldr_proc_threadinfo(const struct kinfo_proc *thread, struct mldr_darwin_proc_threadinfo *out)
{
    memset(out, 0, sizeof(*out));
    out->pth_user_time = mldr_proc_nanoseconds(&thread->ki_rusage.ru_utime);
    out->pth_system_time = mldr_proc_nanoseconds(&thread->ki_rusage.ru_stime);
    out->pth_cpu_usage = (int32_t)((uint64_t)thread->ki_pctcpu * 1000 / 2048); /* FSCALE to TH_USAGE_SCALE */
    out->pth_policy = 1;
    switch (thread->ki_stat) { /* TH_STATE_* */
    case SRUN:  out->pth_run_state = 1; break;
    case SSTOP: out->pth_run_state = 2; break;
    case SLOCK: out->pth_run_state = 4; break;
    default:    out->pth_run_state = 3; break;
    }
    out->pth_sleep_time = (int32_t)thread->ki_slptime;
    out->pth_curpri = out->pth_priority = 31 - thread->ki_nice;
    out->pth_maxpriority = 63;
    /* the host splits a long name in two; a thread nobody named carries the command's */
    char name[sizeof(thread->ki_tdname) + sizeof(thread->ki_moretdname)];
    strlcpy(name, thread->ki_tdname, sizeof(name));
    strlcat(name, thread->ki_moretdname, sizeof(name));
    if (strcmp(name, thread->ki_comm) != 0)
        strlcpy(out->pth_name, name, sizeof(out->pth_name));
}

/* THREADINFO of thread arg, or with arg unused LISTTHREADS: thread handles are host thread ids */
static long
mldr_proc_threads(long what, int pid, uint64_t arg, void *buffer, long size)
{
    struct mldr_proc_table t;
    long r = mldr_proc_table_get(KERN_PROC_PID | KERN_PROC_INC_THREAD, pid, &t);
    if (r < 0)
        return r;

    const struct kinfo_proc *thread;
    uint64_t *handles = buffer;
    long count = 0, max = size / (long)sizeof(uint64_t);

    r = what == DARWIN_PROC_PIDTHREADINFO ? -ESRCH : 0;
    MLDR_PROC_EACH_THREAD(t, thread) {
        if (what == DARWIN_PROC_PIDLISTTHREADS) {
            if (count < max)
                handles[count++] = thread->ki_tid;
        } else if ((uint64_t)thread->ki_tid == arg) {
            mldr_proc_threadinfo(thread, buffer);
            r = sizeof(struct mldr_darwin_proc_threadinfo);
            break;
        }
    }
    mldr_proc_unmap(t.data, t.size);
    return what == DARWIN_PROC_PIDLISTTHREADS ? count * (long)sizeof(uint64_t) : r;
}

static uint32_t
mldr_proc_fdtype(int type)
{
    switch (type) { /* PROX_FDTYPE_* */
    case KF_TYPE_SOCKET: return 2;
    case KF_TYPE_SHM:    return 3;
    case KF_TYPE_SEM:    return 4;
    case KF_TYPE_KQUEUE: return 5;
    case KF_TYPE_PIPE:   return 6;
    default:             return 1; /* vnode */
    }
}

/* without a buffer: an upper bound of the size, with some room as Darwin gives */
static long
mldr_proc_fds(int pid, struct mldr_darwin_proc_fdinfo *out, long size)
{
    struct mldr_proc_table t;
    long r = mldr_proc_table_get(KERN_PROC_FILEDESC, pid, &t);
    if (r < 0)
        return r;

    bool self = pid == freebsd_raw_syscall(SYS_getpid, 0, 0, 0, 0, 0, 0);
    long count = 0, max = size / (long)sizeof(*out);
    const struct kinfo_file *kf;

    for (size_t off = 0; off + offsetof(struct kinfo_file, kf_path) <= t.len; off += kf->kf_structsize) {
        kf = (const struct kinfo_file *)(t.data + off);
        if (kf->kf_structsize <= 0)
            break;
        /* negative numbers are directories and the text; mldr's own descriptors are not the guest's */
        if (kf->kf_fd < 0 || (self && __mldr_fd_is_private(kf->kf_fd)))
            continue;
        if (out != NULL) {
            if (count >= max)
                break;
            out[count].proc_fd = kf->kf_fd;
            out[count].proc_fdtype = mldr_proc_fdtype(kf->kf_type);
        }
        count++;
    }
    mldr_proc_unmap(t.data, t.size);
    return (out != NULL ? count : count + 20) * (long)sizeof(*out);
}

static void
mldr_proc_regioninfo(const struct kinfo_vmentry *e, struct mldr_darwin_proc_regioninfo *out)
{
    memset(out, 0, sizeof(*out));
    out->pri_protection = e->kve_protection & (KVME_PROT_READ | KVME_PROT_WRITE | KVME_PROT_EXEC);
    out->pri_max_protection = KVME_PROT_READ | KVME_PROT_WRITE | KVME_PROT_EXEC; /* the host does not tell */
    out->pri_inheritance = 1; /* VM_INHERIT_COPY */
    out->pri_offset = e->kve_offset;
    out->pri_pages_resident = e->kve_resident;
    out->pri_private_pages_resident = e->kve_private_resident;
    out->pri_shared_pages_resident =
        e->kve_resident > e->kve_private_resident ? e->kve_resident - e->kve_private_resident : 0;
    out->pri_ref_count = e->kve_ref_count;
    out->pri_shadow_depth = e->kve_shadow_count;
    out->pri_share_mode = (e->kve_flags & KVME_FLAG_COW) ? 1 /* SM_COW */
        : e->kve_ref_count > 1 ? 4 /* SM_SHARED */ : 2 /* SM_PRIVATE */;
    out->pri_address = e->kve_start;
    out->pri_size = e->kve_end - e->kve_start;
}

/*
 * REGIONINFO and REGIONPATHINFO answer about the region at arg or the next one above it, REGIONPATH about the region
 * holding arg. Paths are the host's.
 */
static long
mldr_proc_region(long what, int pid, uint64_t arg, void *buffer)
{
    struct mldr_proc_table t;
    long r = mldr_proc_table_get(KERN_PROC_VMMAP, pid, &t);
    if (r < 0)
        return r;

    const struct kinfo_vmentry *e = NULL;
    r = -EINVAL;
    for (size_t off = 0; off + offsetof(struct kinfo_vmentry, kve_path) <= t.len; off += e->kve_structsize) {
        e = (const struct kinfo_vmentry *)(t.data + off);
        if (e->kve_structsize <= 0)
            break;
        if (e->kve_end <= arg)
            continue;

        if (what == DARWIN_PROC_PIDREGIONPATH) {
            struct mldr_darwin_proc_regionpath *out = buffer;
            if (e->kve_start > arg)
                break;
            out->prpo_addr = e->kve_start;
            out->prpo_regionlength = e->kve_end - e->kve_start;
            strlcpy(out->prpo_path, e->kve_path, sizeof(out->prpo_path));
            r = sizeof(*out);
        } else if (what == DARWIN_PROC_PIDREGIONINFO) {
            mldr_proc_regioninfo(e, buffer);
            r = sizeof(struct mldr_darwin_proc_regioninfo);
        } else {
            struct mldr_darwin_proc_regionwithpathinfo *out = buffer;
            memset(out, 0, sizeof(*out));
            mldr_proc_regioninfo(e, &out->prp_prinfo);
            if (e->kve_type == KVME_TYPE_VNODE && e->kve_path[0] != '\0') {
                out->vi_stat.vst_dev = (uint32_t)e->kve_vn_fsid;
                out->vi_stat.vst_mode = (uint16_t)(S_IFREG | (e->kve_vn_mode & ALLPERMS));
                out->vi_stat.vst_nlink = 1;
                out->vi_stat.vst_ino = e->kve_vn_fileid;
                out->vi_stat.vst_size = (int64_t)e->kve_vn_size;
                out->vi_stat.vst_rdev = (uint32_t)e->kve_vn_rdev;
                out->vi_type = 1; /* VREG */
                strlcpy(out->vip_path, e->kve_path, sizeof(out->vip_path));
            }
            r = sizeof(*out);
        }
        break;
    }
    mldr_proc_unmap(t.data, t.size);
    return r;
}

static void
mldr_proc_uniqinfo(const struct kinfo_proc *kp, struct mldr_darwin_proc_uniqidentifierinfo *out)
{
    memset(out, 0, sizeof(*out));
    /* unique as long as a pid is not reused within one microsecond */
    uint64_t start = (uint64_t)kp->ki_start.tv_sec * 1000000ull + (uint64_t)kp->ki_start.tv_usec;
    out->p_uniqueid = (start << 16) | (kp->ki_pid & 0xffff);
    out->p_idversion = (int32_t)start;

    struct kinfo_proc parent;
    if (mldr_proc_kinfo(kp->ki_ppid, &parent) == 0) {
        start = (uint64_t)parent.ki_start.tv_sec * 1000000ull + (uint64_t)parent.ki_start.tv_usec;
        out->p_puniqueid = (start << 16) | (parent.ki_pid & 0xffff);
    }
}

static void
mldr_proc_darwin_kinfo(const struct kinfo_proc *kp, struct mldr_darwin_kinfo_proc *out)
{
    memset(out, 0, sizeof(*out));
    out->p_starttime_sec = kp->ki_start.tv_sec;
    out->p_starttime_usec = (int32_t)kp->ki_start.tv_usec;
    if (kp->ki_flag & P_TRACED)
        out->p_flag |= DARWIN_P_TRACED;
    if (kp->ki_tdev != (uint64_t)NODEV)
        out->p_flag |= DARWIN_P_CONTROLT;
    out->p_stat = (int8_t)mldr_proc_status(kp);
    out->p_pid = kp->ki_pid;
    out->p_priority = out->p_usrpri = 31;
    out->p_nice = kp->ki_nice;
    mldr_proc_name(kp, out->p_comm, sizeof(out->p_comm));
    out->e_ppid = kp->ki_ppid;
    out->e_pgid = kp->ki_pgid;
    out->e_jobc = kp->ki_jobc;
    out->e_tdev = mldr_proc_tdev(kp);
    out->e_tpgid = kp->ki_tpgid > 0 ? kp->ki_tpgid : 0;
    if (kp->ki_kiflag & KI_CTTY)
        out->e_flag |= DARWIN_EPROC_CTTY;
    if (kp->ki_kiflag & KI_SLEADER)
        out->e_flag |= DARWIN_EPROC_SLEADER;
}

/* without a buffer: the number of processes of this user; with one: that many entries filled */
static long
mldr_proc_pids(struct mldr_proc_id *out, long size)
{
    struct mldr_proc_table t;
    long uid = freebsd_raw_syscall(SYS_getuid, 0, 0, 0, 0, 0, 0);
    long r = mldr_proc_table_get(KERN_PROC_RUID, (int)uid, &t);
    if (r < 0)
        return r;

    long count = 0, max = size / (long)sizeof(*out);
    const struct kinfo_proc *kp;
    MLDR_PROC_EACH_THREAD(t, kp) { /* without INC_THREAD one entry is one process */
        if (kp->ki_flag & P_SYSTEM)
            continue;
        if (out != NULL) {
            if (count >= max) {
                count = -ENOMEM;
                break;
            }
            out[count].pid = kp->ki_pid;
            out[count].ppid = kp->ki_ppid;
            out[count].pgid = kp->ki_pgid;
            out[count].sid = kp->ki_sid;
            out[count].zombie = kp->ki_stat == SZOMB;
        }
        count++;
    }
    mldr_proc_unmap(t.data, t.size);
    return count;
}

/* START_PROC_PEERPID */
/* does the process hold the socket of this protocol block? */
static bool
mldr_proc_holds_socket(int pid, uint64_t pcb)
{
    struct mldr_proc_table t;
    if (mldr_proc_table_get(KERN_PROC_FILEDESC, pid, &t) < 0)
        return false;

    bool held = false;
    const struct kinfo_file *kf;
    for (size_t off = 0; !held && off + offsetof(struct kinfo_file, kf_path) <= t.len; off += kf->kf_structsize) {
        kf = (const struct kinfo_file *)(t.data + off);
        if (kf->kf_structsize <= 0)
            break;
        held = kf->kf_type == KF_TYPE_SOCKET && kf->kf_un.kf_sock.kf_sock_pcb == pcb;
    }
    mldr_proc_unmap(t.data, t.size);
    return held;
}

/*
 * XNU answers LOCAL_PEERPID with the process which last used the socket at the other end. The host records only who
 * connected or listened on a stream, nothing for a datagram socket or for an end which changed hands. So: that process
 * if it holds the other end, else the caller if it does, else whoever of this user does. A connection which nobody has
 * accepted yet is in no process, and there the recorded one is the listener, as on XNU.
 */
static long
mldr_proc_peerpid(int fd, int32_t *out, long size)
{
    struct kinfo_file own;
    memset(&own, 0, sizeof(own));
    own.kf_structsize = sizeof(own);
    long r = freebsd_raw_syscall(SYS_fcntl, fd, F_KINFO, (long)&own, 0, 0, 0);
    if (r < 0)
        return r;
    if (own.kf_type != KF_TYPE_SOCKET || own.kf_un.kf_sock.kf_sock_domain0 != AF_UNIX)
        return -ENOPROTOOPT;
    const uint64_t peer = own.kf_un.kf_sock.kf_sock_unpconn;
    if (peer == 0)
        return -ENOTCONN;
    if (out == NULL || size < (long)sizeof(*out))
        return -EFAULT;

    struct xucred cred;
    socklen_t len = sizeof(cred);
    int recorded = 0;
    if (freebsd_raw_syscall(SYS_getsockopt, fd, SOL_LOCAL, LOCAL_PEERCRED, (long)&cred, (long)&len, 0) == 0)
        recorded = cred.cr_pid;

    int self = (int)freebsd_raw_syscall(SYS_getpid, 0, 0, 0, 0, 0, 0);
    int found = 0;
    if (recorded > 0 && mldr_proc_holds_socket(recorded, peer))
        found = recorded;
    else if (mldr_proc_holds_socket(self, peer))
        found = self;
    else {
        struct mldr_proc_table t;
        long uid = freebsd_raw_syscall(SYS_getuid, 0, 0, 0, 0, 0, 0);
        r = mldr_proc_table_get(KERN_PROC_RUID, (int)uid, &t);
        if (r < 0)
            return r;
        const struct kinfo_proc *kp;
        MLDR_PROC_EACH_THREAD(t, kp) {
            if ((kp->ki_flag & P_SYSTEM) || kp->ki_stat == SZOMB || kp->ki_pid == self)
                continue;
            if (mldr_proc_holds_socket(kp->ki_pid, peer)) {
                found = kp->ki_pid;
                break;
            }
        }
        mldr_proc_unmap(t.data, t.size);
    }
    if (found == 0)
        found = recorded;
    if (found <= 0)
        return -ENOTCONN;
    *out = found;
    return (long)sizeof(*out);
}
/* END_PROC_PEERPID */

/* START_PROC_SIGWATCH */
/*
 * The guest's EVFILT_SIGNAL is the host's: both count every send of a signal to the process, whatever its mask and
 * disposition, and change neither. A signal the host has no number for is never sent, its queue stays empty.
 */
static long
mldr_proc_sigwatch(int guest_signal)
{
    long kq = freebsd_raw_syscall(SYS_kqueue, 0, 0, 0, 0, 0, 0);
    int host_signal = bsdos_signo_guest_to_host(guest_signal);
    if (kq < 0 || host_signal <= 0)
        return kq;

    struct kevent change;
    EV_SET(&change, host_signal, EVFILT_SIGNAL, EV_ADD, 0, 0, NULL);
    long r = freebsd_raw_syscall(SYS_kevent, kq, (long)&change, 1, 0, 0, 0);
    if (r < 0) {
        (void)freebsd_raw_syscall(SYS_close, kq, 0, 0, 0, 0, 0);
        return r;
    }
    return kq;
}

static long
mldr_proc_sigcount(int kq, int32_t *out, long size)
{
    if (out == NULL || size < (long)sizeof(*out))
        return -EFAULT;

    struct kevent event;
    const struct timespec now = { 0, 0 };
    long n = freebsd_raw_syscall(SYS_kevent, kq, 0, 0, (long)&event, 1, (long)&now);
    if (n < 0)
        return n;
    *out = n == 0 ? 0 : event.data > INT32_MAX ? INT32_MAX : (int32_t)event.data;
    return (long)sizeof(*out);
}
/* END_PROC_SIGWATCH */

/* without a buffer: the size needed */
static long
mldr_proc_args(int pid, void *buffer, long size)
{
    const size_t room = ARG_MAX + 4096;
    long p = mldr_proc_map(room);
    if (p < 0)
        return p;

    char *raw = (char *)p;
    size_t len = room - 1;
    long r = mldr_proc_sysctl(KERN_PROC_ARGS, pid, raw, &len);
    if (r >= 0 || r == -ENOMEM) {
        if (len == 0) {
            r = -EINVAL; /* a zombie has none */
        } else {
            if (raw[len - 1] != '\0')
                raw[len++] = '\0';

            const char *argv;
            const char *path = mldr_proc_host_path(raw, len, &argv);
            struct mldr_proc_args head = { 0, path != NULL };

            /* START_PROC_ARGS_ARGV0 */
            /* "mldr <path>": the path is argv[0] as well, and the guest got it under its own name for it */
            const char *front = "";
            if (path == NULL)
                path = raw;
            else if (path == argv) {
                const size_t root_len = mldr_proc_root_prefix(argv);
                if (root_len > 0)
                    argv += root_len;
                else if (mldr_load_results.root_path != NULL)
                    front = SYSTEM_ROOT;
            }
            /* END_PROC_ARGS_ARGV0 */
            for (const char *s = argv; s < raw + len; s += strlen(s) + 1)
                head.argc++;

            size_t path_len = strlen(path) + 1;
            size_t front_len = strlen(front);
            size_t argv_len = (size_t)(raw + len - argv);
            r = (long)(sizeof(head) + path_len + 1 + front_len + argv_len);
            if (buffer != NULL) {
                if (size < r) {
                    r = -ENOMEM;
                } else {
                    char *to = buffer;
                    memcpy(to, &head, sizeof(head));
                    memcpy(to + sizeof(head), path, path_len);
                    to[sizeof(head) + path_len] = '\0';
                    memcpy(to + sizeof(head) + path_len + 1, front, front_len);
                    memcpy(to + sizeof(head) + path_len + 1 + front_len, argv, argv_len);
                }
            }
        }
    }
    mldr_proc_unmap(raw, room);
    return r;
}

#include "guest_copy.h"

static long
mldr_darling_proc_host(long what, int pid, uint64_t arg, void *buffer, long size)
{
    if (what == DARLING_PROC_PROBE)
        return 0;
    if (what == DARLING_PROC_PIDS)
        return mldr_proc_pids(buffer, size);
    if (what == DARLING_PROC_PEERPID) /* arg is the descriptor */
        return mldr_proc_peerpid((int)arg, buffer, size);
    if (what == DARLING_PROC_SIGWATCH) /* arg is the signal */
        return mldr_proc_sigwatch((int)arg);
    if (what == DARLING_PROC_SIGCOUNT)
        return mldr_proc_sigcount((int)arg, buffer, size);
    if (pid <= 0)
        return -ESRCH;
    if (size < 0)
        size = 0;
    if (what == DARLING_PROC_EXEC_DONE)
        return mldr_proc_exec_done(pid);
    if (what == DARLING_PROC_ARGS)
        return mldr_proc_args(pid, buffer, size);
    if (what == DARWIN_PROC_PIDLISTFDS && buffer == NULL)
        return mldr_proc_fds(pid, NULL, 0);

    long need;
    switch (what) {
    case DARWIN_PROC_PIDLISTFDS:              need = sizeof(struct mldr_darwin_proc_fdinfo); break;
    case DARWIN_PROC_PIDTASKALLINFO:          need = sizeof(struct mldr_darwin_proc_taskallinfo); break;
    case DARWIN_PROC_PIDTBSDINFO:             need = sizeof(struct mldr_darwin_proc_bsdinfo); break;
    case DARWIN_PROC_PIDTASKINFO:             need = sizeof(struct mldr_darwin_proc_taskinfo); break;
    case DARWIN_PROC_PIDTHREADINFO:           need = sizeof(struct mldr_darwin_proc_threadinfo); break;
    case DARWIN_PROC_PIDLISTTHREADS:          need = sizeof(uint64_t); break;
    case DARWIN_PROC_PIDREGIONINFO:           need = sizeof(struct mldr_darwin_proc_regioninfo); break;
    case DARWIN_PROC_PIDREGIONPATHINFO:       need = sizeof(struct mldr_darwin_proc_regionwithpathinfo); break;
    case DARWIN_PROC_PIDT_SHORTBSDINFO:       need = sizeof(struct mldr_darwin_proc_bsdshortinfo); break;
    case DARWIN_PROC_PIDUNIQIDENTIFIERINFO:   need = sizeof(struct mldr_darwin_proc_uniqidentifierinfo); break;
    case DARWIN_PROC_PIDREGIONPATH:           need = sizeof(struct mldr_darwin_proc_regionpath); break;
    case DARLING_PROC_KINFO:                  need = sizeof(struct mldr_darwin_kinfo_proc); break;
    default:                                  return -EINVAL;
    }
    if (buffer == NULL)
        return -EFAULT;
    if (size < need)
        return -ENOMEM;

    switch (what) {
    case DARWIN_PROC_PIDLISTFDS:
        return mldr_proc_fds(pid, buffer, size);
    case DARWIN_PROC_PIDTHREADINFO:
    case DARWIN_PROC_PIDLISTTHREADS:
        return mldr_proc_threads(what, pid, arg, buffer, size);
    case DARWIN_PROC_PIDREGIONINFO:
    case DARWIN_PROC_PIDREGIONPATHINFO:
    case DARWIN_PROC_PIDREGIONPATH:
        return mldr_proc_region(what, pid, arg, buffer);
    }

    struct kinfo_proc kp;
    long r = mldr_proc_kinfo(pid, &kp);
    if (r < 0)
        return r;
    /* Darwin's process info calls do not find a zombie, KERN_PROC does */
    if (kp.ki_stat == SZOMB && what != DARLING_PROC_KINFO)
        return -ESRCH;

    switch (what) {
    case DARWIN_PROC_PIDTBSDINFO:
        mldr_proc_bsdinfo(&kp, buffer);
        break;
    case DARWIN_PROC_PIDT_SHORTBSDINFO: {
        struct mldr_darwin_proc_bsdshortinfo *out = buffer;
        memset(out, 0, sizeof(*out));
        out->pbsi_pid = kp.ki_pid;
        out->pbsi_ppid = kp.ki_ppid;
        out->pbsi_pgid = kp.ki_pgid;
        out->pbsi_status = mldr_proc_status(&kp);
        out->pbsi_flags = mldr_proc_flags(&kp);
        mldr_proc_name(&kp, out->pbsi_comm, sizeof(out->pbsi_comm));
        break;
    }
    case DARWIN_PROC_PIDTASKINFO:
        r = mldr_proc_taskinfo(&kp, buffer);
        break;
    case DARWIN_PROC_PIDTASKALLINFO: {
        struct mldr_darwin_proc_taskallinfo *out = buffer;
        mldr_proc_bsdinfo(&kp, &out->pbsd);
        r = mldr_proc_taskinfo(&kp, &out->ptinfo);
        break;
    }
    case DARWIN_PROC_PIDUNIQIDENTIFIERINFO:
        mldr_proc_uniqinfo(&kp, buffer);
        break;
    case DARLING_PROC_KINFO:
        mldr_proc_darwin_kinfo(&kp, buffer);
        break;
    }
    return r < 0 ? r : need;
}

static long
mldr_darling_proc(long what, int pid, uint64_t arg, void *buffer, long size)
{
    if (buffer == NULL || size <= 0)
        return mldr_darling_proc_host(what, pid, arg, buffer, size);
    size_t room = (size_t)size > (8u << 20) ? (8u << 20) : (size_t)size;
    long map = mldr_proc_map(room);

    if (map < 0)
        return map;
    long r = mldr_darling_proc_host(what, pid, arg, (void *)map, (long)room);

    /* The host return is overloaded: a byte count for the calls that fill the buffer, a record
     * count for PIDS, a descriptor for SIGWATCH, or a negative errno. Copy the bytes the call
     * actually wrote; SIGWATCH returns its kqueue descriptor and fills no buffer. */
    size_t copy_len = 0;
    if (r > 0) {
        if (what == DARLING_PROC_PIDS) {
            /* mldr_proc_pids returns the number of records, not bytes */
            copy_len = (size_t)r * sizeof(struct mldr_proc_id);
            if (copy_len > room)
                copy_len = room;
        } else if (what != DARLING_PROC_SIGWATCH) {
            copy_len = (size_t)r;
        }
    }

    if (copy_len > 0 && copy_len <= room &&
        mldr_copyout(buffer, (const void *)map, copy_len) != 0)
        r = -EFAULT;
    mldr_proc_unmap((const void *)map, room);
    return r;
}

/* PR_SET_NAME: the name THREADINFO reports */
static long
mldr_proc_set_thread_name(const char *name)
{
    long tid = 0;
    if (freebsd_raw_syscall(SYS_thr_self, (long)&tid, 0, 0, 0, 0, 0) >= 0)
        freebsd_raw_syscall(SYS_thr_set_name, tid, (long)name, 0, 0, 0, 0);
    return 0;
}
/* END_MLDR_DARLING_PROC */

#endif
