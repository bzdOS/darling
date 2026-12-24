/* proc-info-probe.c - proc_pidinfo and sysctl(KERN_PROC, KERN_PROCARGS2) answer about oneself and about another guest
 * process, and the host's processes stay invisible.
 *
 *   self    every proc_pidinfo flavor returns the number of bytes it wrote and describes this process
 *   child   the same for an exec'd child, its arguments included
 *   spawn   once posix_spawn() has returned, the child is the new program and never its parent's again
 *   list    KERN_PROC ALL/UID/PGRP name both, never pid 1 of the host nor the host process above the guest
 *   zombie  an exited child stays listed until it is waited for, then nothing answers for it
 *
 * Output: PIPROBE-F lines for checks which failed, then  PROBE-OK proc-info-probe ...  or  PROBE-FAIL ...  */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <mach/vm_prot.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/proc_info.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* the SDK keeps these to Apple's own programs */
#define PIDUNIQ       17
#define PIDREGIONPATH 31

struct uniq_info {
	uint8_t p_uuid[16];
	uint64_t p_uniqueid, p_puniqueid;
	uint32_t p_rest[6];
};

#define SECOND_NAME "probe-second"
#define MARKER "two words"

static int checks, failed;
static char first[64];

#define CHECK(what, cond) check((cond) != 0, what, __LINE__)

static void check(int ok, const char *what, int line)
{
	int err = errno;

	checks++;
	if (ok)
		return;
	if (!failed++)
		strlcpy(first, what, sizeof(first));
	printf("PIPROBE-F %s line=%d errno=%d\n", what, line, err);
	fflush(stdout);
}

static void on_hang(int sig)
{
	static const char line[] = "PROBE-FAIL timeout proc-info-probe hang\n";

	(void)sig;
	write(1, line, sizeof(line) - 1);
	_exit(1);
}

static void *second_thread(void *arg)
{
	pthread_setname_np(SECOND_NAME);
	write(*(int *)arg, "x", 1);
	for (;;)
		sleep(60);
	return NULL;
}

static void start_second_thread(void)
{
	static int ready[2];
	pthread_t thread;
	char c;

	if (pipe(ready) != 0 || pthread_create(&thread, NULL, second_thread, &ready[1]) != 0)
		return;
	read(ready[0], &c, 1);
}

static int same_file(const char *a, const char *b)
{
	struct stat x, y;

	return a[0] && stat(a, &x) == 0 && stat(b, &y) == 0 && x.st_ino == y.st_ino && x.st_dev == y.st_dev;
}

static const char *base_name(const char *path)
{
	const char *slash = strrchr(path, '/');

	return slash ? slash + 1 : path;
}

/* START_PIDINFO */
struct subject {
	pid_t pid, parent;
	uint64_t code; /* an address in its text */
	int pipe_fd, socket_fd, file_fd;
};

static void check_pidinfo(const struct subject *s, const char *exe, struct uniq_info *uniq)
{
	const char *name = base_name(exe);
	time_t now = time(NULL);

	struct proc_bsdinfo bsd = { 0 };
	CHECK("bsdinfo-size", proc_pidinfo(s->pid, PROC_PIDTBSDINFO, 0, &bsd, sizeof(bsd)) == sizeof(bsd));
	CHECK("bsdinfo-pid", bsd.pbi_pid == (uint32_t)s->pid);
	CHECK("bsdinfo-ppid", bsd.pbi_ppid == (uint32_t)s->parent);
	CHECK("bsdinfo-uid", bsd.pbi_uid == getuid() && bsd.pbi_ruid == getuid());
	CHECK("bsdinfo-lp64", bsd.pbi_flags & PROC_FLAG_LP64);
	CHECK("bsdinfo-comm", strncmp(bsd.pbi_comm, name, MAXCOMLEN - 1) == 0);
	CHECK("bsdinfo-start", (time_t)bsd.pbi_start_tvsec <= now + 5 && (time_t)bsd.pbi_start_tvsec >= now - 600);

	struct proc_bsdshortinfo brief = { 0 };
	CHECK("shortbsdinfo-size",
		proc_pidinfo(s->pid, PROC_PIDT_SHORTBSDINFO, 0, &brief, sizeof(brief)) == sizeof(brief));
	CHECK("shortbsdinfo-pid", brief.pbsi_pid == (uint32_t)s->pid && brief.pbsi_ppid == (uint32_t)s->parent);

	struct proc_taskinfo task = { 0 };
	CHECK("taskinfo-size", proc_pidinfo(s->pid, PROC_PIDTASKINFO, 0, &task, sizeof(task)) == sizeof(task));
	CHECK("taskinfo-threads", task.pti_threadnum >= 2);
	CHECK("taskinfo-memory", task.pti_resident_size > 0 && task.pti_virtual_size >= task.pti_resident_size);

	struct proc_taskallinfo all = { 0 };
	CHECK("taskallinfo-size", proc_pidinfo(s->pid, PROC_PIDTASKALLINFO, 0, &all, sizeof(all)) == sizeof(all));
	CHECK("taskallinfo-values", all.pbsd.pbi_pid == (uint32_t)s->pid && all.ptinfo.pti_threadnum >= 2);

	CHECK("uniq-size", proc_pidinfo(s->pid, PIDUNIQ, 0, uniq, sizeof(*uniq)) == sizeof(*uniq));
	CHECK("uniq-values", uniq->p_uniqueid != 0 && uniq->p_puniqueid != 0);

	char pname[128] = "";
	CHECK("name", proc_name(s->pid, pname, sizeof(pname)) > 0 && strncmp(pname, name, MAXCOMLEN - 1) == 0);
}

static void check_threads(const struct subject *s)
{
	uint64_t handles[64];
	int bytes = proc_pidinfo(s->pid, PROC_PIDLISTTHREADS, 0, handles, sizeof(handles));
	int answered = 0, named = 0;

	CHECK("listthreads", bytes >= 2 * (int)sizeof(handles[0]) && bytes % sizeof(handles[0]) == 0);
	for (int i = 0; i < bytes / (int)sizeof(handles[0]); i++) {
		struct proc_threadinfo thread = { 0 };
		if (proc_pidinfo(s->pid, PROC_PIDTHREADINFO, handles[i], &thread, sizeof(thread)) != sizeof(thread))
			continue;
		answered++;
		named += strcmp(thread.pth_name, SECOND_NAME) == 0;
	}
	CHECK("threadinfo", answered >= 2);
	CHECK("threadinfo-name", named == 1);
}

static void check_fds(const struct subject *s)
{
	int room = proc_pidinfo(s->pid, PROC_PIDLISTFDS, 0, NULL, 0);
	int found = 0;

	CHECK("listfds-size", room > 0 && room % sizeof(struct proc_fdinfo) == 0);
	if (room <= 0)
		return;
	struct proc_fdinfo *fds = calloc(1, room);
	int bytes = proc_pidinfo(s->pid, PROC_PIDLISTFDS, 0, fds, room);
	for (int i = 0; i < bytes / (int)sizeof(*fds); i++) {
		if (fds[i].proc_fd == s->pipe_fd && fds[i].proc_fdtype == PROX_FDTYPE_PIPE)
			found |= 1;
		if (fds[i].proc_fd == s->socket_fd && fds[i].proc_fdtype == PROX_FDTYPE_SOCKET)
			found |= 2;
		if (fds[i].proc_fd == s->file_fd && fds[i].proc_fdtype == PROX_FDTYPE_VNODE)
			found |= 4;
	}
	CHECK("listfds-pipe", found & 1);
	CHECK("listfds-socket", found & 2);
	CHECK("listfds-file", found & 4);
	free(fds);
}

static void check_regions(const struct subject *s, const char *exe)
{
	struct proc_regioninfo region = { 0 };
	CHECK("regioninfo-size",
		proc_pidinfo(s->pid, PROC_PIDREGIONINFO, s->code, &region, sizeof(region)) == sizeof(region));
	CHECK("regioninfo-range", region.pri_address <= s->code && s->code < region.pri_address + region.pri_size);
	CHECK("regioninfo-exec", region.pri_protection & VM_PROT_EXECUTE);

	struct proc_regionwithpathinfo *with_path = calloc(1, sizeof(*with_path));
	CHECK("regionpathinfo-size",
		proc_pidinfo(s->pid, PROC_PIDREGIONPATHINFO, s->code, with_path, sizeof(*with_path)) == sizeof(*with_path));
	CHECK("regionpathinfo-path", same_file(with_path->prp_vip.vip_path, exe));
	free(with_path);

	struct {
		uint64_t address, length;
		char path[MAXPATHLEN];
	} by_path = { 0 };
	CHECK("regionpath-size",
		proc_pidinfo(s->pid, PIDREGIONPATH, s->code, &by_path, sizeof(by_path)) == sizeof(by_path));

	char path[MAXPATHLEN] = "";
	CHECK("regionfilename", proc_regionfilename(s->pid, s->code, path, sizeof(path)) > 0 && same_file(path, exe));
}
/* END_PIDINFO */

/* START_SYSCTL */
/* bytes of the answer about one process; 0 when there is none */
static size_t kinfo_of(pid_t pid, struct kinfo_proc *out)
{
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
	size_t size = sizeof(*out);

	memset(out, 0, sizeof(*out));
	return sysctl(mib, 4, out, &size, NULL, 0) == 0 ? size : 0;
}

static void check_kinfo(const struct subject *s, const char *exe)
{
	struct kinfo_proc kp;

	CHECK("kinfo-size", kinfo_of(s->pid, &kp) == sizeof(kp));
	CHECK("kinfo-pid", kp.kp_proc.p_pid == s->pid && kp.kp_eproc.e_ppid == s->parent);
	CHECK("kinfo-flags", kp.kp_proc.p_flag & P_LP64);
	CHECK("kinfo-state", kp.kp_proc.p_stat != 0 && kp.kp_proc.p_stat != SZOMB);
	CHECK("kinfo-uid", kp.kp_eproc.e_ucred.cr_uid == getuid() && kp.kp_eproc.e_pcred.p_ruid == getuid());
	CHECK("kinfo-comm", strncmp(kp.kp_proc.p_comm, base_name(exe), MAXCOMLEN - 1) == 0);
	CHECK("kinfo-start", kp.kp_proc.p_starttime.tv_sec > 0);
}

/* is each of the wanted pids in the listing and none of the unwanted ones */
static void check_list(const char *what_name, int what, int arg, const pid_t *wanted, int nwanted,
	const pid_t *unwanted, int nunwanted)
{
	int mib[4] = { CTL_KERN, KERN_PROC, what, arg };
	u_int len = what == KERN_PROC_ALL ? 3 : 4;
	size_t size = 0;
	struct kinfo_proc *list = NULL;
	int count = 0, found = 0, leaked = 0;

	if (sysctl(mib, len, NULL, &size, NULL, 0) == 0 && size > 0) {
		list = malloc(size);
		if (sysctl(mib, len, list, &size, NULL, 0) == 0)
			count = size / sizeof(*list);
	}
	for (int i = 0; i < count; i++) {
		for (int j = 0; j < nwanted; j++)
			found += list[i].kp_proc.p_pid == wanted[j];
		for (int j = 0; j < nunwanted; j++)
			leaked += list[i].kp_proc.p_pid == unwanted[j];
	}
	printf("PIPROBE-T list %s count=%d\n", what_name, count);
	CHECK(what_name, found == nwanted);
	CHECK(what_name, count > 0 && leaked == 0);
	free(list);
}

static void check_args(pid_t pid, const char *exe, int argc, char **argv)
{
	int mib[3] = { CTL_KERN, KERN_PROCARGS2, pid };
	size_t size = 0;

	CHECK("procargs-size", sysctl(mib, 3, NULL, &size, NULL, 0) == 0 && size > sizeof(int));
	if (size <= sizeof(int))
		return;
	char *buffer = calloc(1, size + 1);
	CHECK("procargs-read", sysctl(mib, 3, buffer, &size, NULL, 0) == 0);

	int got = 0, matched = 0;
	memcpy(&got, buffer, sizeof(got));
	CHECK("procargs-argc", got == argc);

	char *at = buffer + sizeof(int), *end = buffer + size;
	CHECK("procargs-exec", at < end && same_file(at, exe));
	at += strlen(at);
	while (at < end && !*at)
		at++;
	for (int i = 0; i < argc && at < end; i++) {
		matched += strcmp(at, argv[i]) == 0;
		at += strlen(at) + 1;
	}
	CHECK("procargs-argv", matched == argc);
	free(buffer);
}

/* the first ancestor the guest is told nothing about: the host's */
static pid_t first_outsider(pid_t pid)
{
	struct kinfo_proc kp;

	for (int i = 0; i < 32 && pid > 1; i++) {
		if (kinfo_of(pid, &kp) != sizeof(kp))
			return pid;
		pid = kp.kp_eproc.e_ppid;
	}
	return 1;
}

static void check_invisible(pid_t pid)
{
	struct proc_bsdinfo bsd;
	struct kinfo_proc kp;
	int mib[3] = { CTL_KERN, KERN_PROCARGS2, pid };
	size_t size = 0;

	errno = 0;
	CHECK("outsider-pidinfo", proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bsd, sizeof(bsd)) == 0 && errno == ESRCH);
	CHECK("outsider-kinfo", kinfo_of(pid, &kp) == 0);
	CHECK("outsider-procargs", sysctl(mib, 3, NULL, &size, NULL, 0) != 0);
}
/* END_SYSCTL */

/* START_PIDS_LIST */
#define DARLING_PR_PROC   0x44505243
#define DARLING_PROC_PIDS 0x101
#define LINUX_SYS_prctl   157

/* matches the loader's struct mldr_proc_id / darling_proc_id layout: five int32 */
struct pids_id {
	int32_t pid, ppid, pgid, sid, zombie;
};

/* DARLING_PROC_PIDS lists every process of this uid as pids_id records. The no-buffer call only
 * counts them; a zeroed buffer larger than the count makes a short copy visible as zero records. */
static void check_pids_list(pid_t self_pid, pid_t child_pid)
{
	/* the loader translates only the raw call of libsystem_kernel, not a syscall instruction of this file */
	int (*linux_call)(int, long, long, long, long, long, long);
	*(void **)&linux_call = dlsym(RTLD_DEFAULT, "__linux_syscall");
	CHECK("pids-raw-call", linux_call != NULL);
	if (linux_call == NULL)
		return;

	long n = linux_call(LINUX_SYS_prctl, DARLING_PR_PROC, DARLING_PROC_PIDS,
	    0, 0, 0, 0);
	CHECK("pids-count", n > 0);
	if (n <= 0)
		return;

	long cap = n + 64;
	struct pids_id *ids = calloc((size_t)cap, sizeof(*ids));
	CHECK("pids-alloc", ids != NULL);
	if (ids == NULL)
		return;

	long r = linux_call(LINUX_SYS_prctl, DARLING_PR_PROC, DARLING_PROC_PIDS,
	    0, 0, (long)ids, cap * (long)sizeof(*ids));
	CHECK("pids-return", r > 0 && r <= cap);

	long got = r > 0 ? r : 0;
	int zero = 0, have_self = 0, have_child = 0;
	for (long i = 0; i < got; i++) {
		if (ids[i].pid == 0)
			zero++;
		if (ids[i].pid == self_pid)
			have_self = 1;
		if (ids[i].pid == child_pid)
			have_child = 1;
	}
	printf("PIPROBE-T pids-list count=%ld zero=%d self=%d child=%d\n",
	    got, zero, have_self, have_child);
	CHECK("pids-records-nonzero", zero == 0);
	CHECK("pids-has-self", have_self);
	CHECK("pids-has-child", have_child);
	free(ids);
}
/* END_PIDS_LIST */

/* START_SPAWNED_PATH */
static void check_spawned_path(void)
{
	char *arguments[] = { "true", NULL }, *environment[] = { NULL };
	int started = 0, stale = 0;

	for (int i = 0; i < 50; i++) {
		char path[PROC_PIDPATHINFO_MAXSIZE] = "";
		pid_t pid;

		if (posix_spawn(&pid, "/usr/bin/true", NULL, NULL, arguments, environment) != 0)
			continue;
		/* no answer is right as well, the child may have come to its end */
		stale += proc_pidpath(pid, path, sizeof(path)) > 0 && strcmp(base_name(path), "true") != 0;
		started += waitpid(pid, NULL, 0) == pid;
	}
	printf("PIPROBE-T spawned=%d stale=%d\n", started, stale);
	CHECK("spawned", started == 50);
	CHECK("spawned-path", stale == 0);
}
/* END_SPAWNED_PATH */

int main(int argc, char **argv)
{
	char exe[MAXPATHLEN];
	uint32_t exe_size = sizeof(exe);

	signal(SIGALRM, on_hang);
	alarm(60);
	if (_NSGetExecutablePath(exe, &exe_size) != 0)
		return 1;
	start_second_thread();

	/* START_CHILD: says where its code is, then lives until the parent closes the other pipe */
	if (argc == 5 && strcmp(argv[1], "child") == 0) {
		uint64_t code = (uint64_t)(uintptr_t)&start_second_thread;
		char c;
		write(atoi(argv[3]), &code, sizeof(code));
		read(atoi(argv[4]), &c, 1);
		return 0;
	}
	/* END_CHILD */

	/* START_SETUP */
	int report[2], hold[2], sockets[2];
	int file = open(exe, O_RDONLY);
	CHECK("setup", file >= 0 && pipe(report) == 0 && pipe(hold) == 0 &&
		socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);

	char report_fd[16], hold_fd[16];
	snprintf(report_fd, sizeof(report_fd), "%d", report[1]);
	snprintf(hold_fd, sizeof(hold_fd), "%d", hold[0]);
	char *child_argv[] = { exe, "child", MARKER, report_fd, hold_fd, NULL };

	pid_t child = fork();
	if (child == 0) {
		close(report[0]);
		close(hold[1]);
		execv(exe, child_argv);
		_exit(127);
	}
	close(report[1]);

	struct subject self = { getpid(), getppid(), (uint64_t)(uintptr_t)&start_second_thread,
		hold[0], sockets[0], file };
	struct subject other = self;
	other.pid = child;
	other.parent = getpid();
	other.code = 0;
	CHECK("child-up", child > 0 && read(report[0], &other.code, sizeof(other.code)) == sizeof(other.code));
	/* END_SETUP */

	/* START_RUN */
	struct uniq_info self_uniq = { .p_uniqueid = 0 }, child_uniq = { .p_uniqueid = 0 };
	printf("PIPROBE-T self pid=%d ppid=%d\n", self.pid, self.parent);
	check_pidinfo(&self, exe, &self_uniq);
	check_threads(&self);
	check_fds(&self);
	check_regions(&self, exe);
	check_kinfo(&self, exe);
	check_args(self.pid, exe, argc, argv);

	printf("PIPROBE-T child pid=%d\n", child);
	check_pidinfo(&other, exe, &child_uniq);
	check_threads(&other);
	check_fds(&other);
	check_regions(&other, exe);
	check_kinfo(&other, exe);
	check_args(child, exe, 5, child_argv);
	CHECK("uniq-parent", child_uniq.p_puniqueid == self_uniq.p_uniqueid);
	CHECK("uniq-distinct", child_uniq.p_uniqueid != self_uniq.p_uniqueid);

	pid_t outsider = first_outsider(getpid());
	printf("PIPROBE-T outsider pid=%d\n", outsider);
	pid_t wanted[] = { self.pid, child };
	pid_t unwanted[] = { 1, outsider };
	check_list("list-all", KERN_PROC_ALL, 0, wanted, 2, unwanted, 2);
	check_list("list-uid", KERN_PROC_UID, getuid(), wanted, 2, unwanted, 2);
	check_list("list-pgrp", KERN_PROC_PGRP, getpgrp(), wanted, 2, unwanted, 2);
	check_pids_list(self.pid, child);
	check_invisible(1);
	check_invisible(outsider);
	check_spawned_path();
	/* END_RUN */

	/* START_ZOMBIE */
	struct kinfo_proc kp;
	int zombie = 0, status = 0;
	close(hold[1]);
	for (int i = 0; i < 500 && !zombie; i++) {
		zombie = kinfo_of(child, &kp) == sizeof(kp) && kp.kp_proc.p_stat == SZOMB;
		if (!zombie)
			usleep(10000);
	}
	CHECK("zombie-kinfo", zombie);
	check_list("list-zombie", KERN_PROC_ALL, 0, wanted, 2, unwanted, 2);
	CHECK("zombie-wait", waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	check_invisible(child);
	/* END_ZOMBIE */

	if (failed)
		printf("PROBE-FAIL proc-info-probe failed=%d/%d first=%s\n", failed, checks, first);
	else
		printf("PROBE-OK proc-info-probe checks=%d\n", checks);
	fflush(stdout);
	return failed != 0;
}
