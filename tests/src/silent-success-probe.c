/* silent-success-probe: calls which must not answer success without doing what was asked.
 * File commands and the async flag, thread priority calls, audit session, I/O policy, login name,
 * mapping flags and a signal number XNU refuses.
 * INTERFACE: no arguments. One line per case, SILENT-SUCCESS <case> ok|FAIL, then PROBE-OK or
 * PROBE-FAIL silent-success-probe; exit 0 or 1. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#define NAME "silent-success-probe"

/* what the SDK keeps private */
struct iopolicy_param
{
	int scope;
	int type;
	int policy;
};
#define IOPOL_GET 1
#define IOPOL_SET 2
#define TYPE_HFS_CASE 1
#define CTL_SET_QOS 0x10
#define CTL_OVERRIDE_START 0x40
#define CTL_MAX_PARALLELISM 0x800
#define PARALLELISM_PHYSICAL 0x1

extern int __iopolicysys(int, struct iopolicy_param *);
extern int __bsdthread_ctl(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
extern int __getlogin(char *, unsigned int);
extern int setlogin(const char *);
extern int __sigaction(int, const void *, void *);
extern int pthread_qos_max_parallelism(qos_class_t, unsigned long);
extern int audit_session_join(mach_port_t);

static int failures;

static void check(const char *name, int ok)
{
	printf("SILENT-SUCCESS %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	if (!ok)
		failures++;
}

static int fails(long result, int error)
{
	return result == -1 && errno == error;
}

/* A page the program may not touch with the given access: the calls must answer EFAULT, not crash. */
static void *closed_page(int prot)
{
	void *page = mmap(NULL, 4096, prot, MAP_ANON | MAP_PRIVATE, -1, 0);

	return page == MAP_FAILED ? NULL : page;
}

/* The case runs in a child: a crash or a changed user id stays there. */
static void in_child(const char *name, void (*body)(void))
{
	int status = 0, before = failures;
	pid_t child;

	fflush(stdout);
	child = fork();
	if (child == 0) {
		body();
		_exit(failures == before ? 0 : 1);
	}
	if (child < 0 || waitpid(child, &status, 0) != child)
		check(name, 0);
	else if (!WIFEXITED(status))
		check(name, 0);
	else if (WEXITSTATUS(status) != 0)
		failures++;
}

static void file_commands(void)
{
	char path[] = "/tmp/silent-success.XXXXXX";
	int fd = mkstemp(path), ends[2], closed;
	fchecklv_t lv;

	memset(&lv, 0, sizeof(lv));
	if (fd < 0 || pipe(ends) != 0 || fcntl(fd, F_SETFL, O_APPEND | O_NONBLOCK) != 0) {
		check("file-setup", 0);
		return;
	}
	closed = dup(fd);
	close(closed);

	check("nocache-file", fcntl(fd, F_NOCACHE, 1) == 0 && fcntl(fd, F_NOCACHE, 0) == 0);
	check("nocache-keeps-status-flags", (fcntl(fd, F_GETFL) & (O_APPEND | O_NONBLOCK)) == (O_APPEND | O_NONBLOCK));
	check("rdahead-file", fcntl(fd, F_RDAHEAD, 0) == 0);
	check("nocache-pipe-ebadf", fails(fcntl(ends[0], F_NOCACHE, 1), EBADF));
	check("barrierfsync-file", fcntl(fd, F_BARRIERFSYNC) == 0);
	check("fullfsync-pipe-ebadf", fails(fcntl(ends[1], F_FULLFSYNC), EBADF));
	check("checklv-file", fcntl(fd, F_CHECK_LV, &lv) == 0);
	check("checklv-efault", fails(fcntl(fd, F_CHECK_LV, closed_page(PROT_NONE)), EFAULT));
	check("checklv-pipe-ebadf", fails(fcntl(ends[0], F_CHECK_LV, &lv), EBADF));
	check("checklv-closed-ebadf", fails(fcntl(closed, F_CHECK_LV, &lv), EBADF));

	close(fd);
	unlink(path);
	close(ends[0]);
	close(ends[1]);
}

static void async_flag(void)
{
	int ends[2], fd, on = 1, off = 0;

	if (pipe(ends) != 0) {
		check("async-setup", 0);
		return;
	}
	check("setfl-async-read-back", fcntl(ends[0], F_SETFL, O_ASYNC) == 0 && (fcntl(ends[0], F_GETFL) & O_ASYNC) != 0);
	check("setfl-async-cleared", fcntl(ends[0], F_SETFL, 0) == 0 && (fcntl(ends[0], F_GETFL) & O_ASYNC) == 0);
	check("fioasync-on", ioctl(ends[0], FIOASYNC, &on) == 0 && (fcntl(ends[0], F_GETFL) & O_ASYNC) != 0);
	check("fioasync-off", ioctl(ends[0], FIOASYNC, &off) == 0 && (fcntl(ends[0], F_GETFL) & O_ASYNC) == 0);
	fd = open("/dev/null", O_RDONLY | O_ASYNC);
	check("open-async-read-back", fd >= 0 && (fcntl(fd, F_GETFL) & O_ASYNC) != 0);
	if (fd >= 0)
		close(fd);
	close(ends[0]);
	close(ends[1]);
}

static int cpu_count(const char *name)
{
	int count = 0;
	size_t size = sizeof(count);

	return sysctlbyname(name, &count, &size, NULL, 0) == 0 ? count : -1;
}

static void thread_calls(void)
{
	pthread_override_t override;

	check("max-parallelism-logical", cpu_count("hw.logicalcpu") >= 1
		&& pthread_qos_max_parallelism(QOS_CLASS_DEFAULT, 0) == cpu_count("hw.logicalcpu"));
	check("max-parallelism-physical",
		pthread_qos_max_parallelism(QOS_CLASS_DEFAULT, PARALLELISM_PHYSICAL) == cpu_count("hw.physicalcpu"));
	check("max-parallelism-no-class", fails(__bsdthread_ctl(CTL_MAX_PARALLELISM, 0, 0, 0), EINVAL));
	check("unknown-command", fails(__bsdthread_ctl(0x2000, 0, 0, 0), EINVAL));
	check("set-qos-unsupported", fails(__bsdthread_ctl(CTL_SET_QOS, 0, 0, 0), ENOTSUP));
	check("override-without-class", fails(__bsdthread_ctl(CTL_OVERRIDE_START, mach_thread_self(), 0, 0), EINVAL));
	check("set-self-class", pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0) == 0);
	override = pthread_override_qos_class_start_np(pthread_self(), QOS_CLASS_USER_INITIATED, 0);
	check("override-start-end", override != NULL && pthread_override_qos_class_end_np(override) == 0);
}

static int policy_of(int scope, int type)
{
	/* a GET which writes nothing leaves the mark */
	struct iopolicy_param param = { scope, type, 0x5a };

	return __iopolicysys(IOPOL_GET, &param) == 0 ? param.policy : -1;
}

static int set_policy(int scope, int type, int policy)
{
	struct iopolicy_param param = { scope, type, policy };

	return __iopolicysys(IOPOL_SET, &param);
}

static void *other_thread(void *out)
{
	*(int *)out = policy_of(IOPOL_SCOPE_THREAD, IOPOL_TYPE_DISK);
	return NULL;
}

static void io_policy_of_child(void)
{
	check("iopolicy-fork-keeps-process", policy_of(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_DISK) == IOPOL_THROTTLE);
	check("iopolicy-fork-new-thread", policy_of(IOPOL_SCOPE_THREAD, IOPOL_TYPE_DISK) == IOPOL_DEFAULT);
}

static void io_policy(void)
{
	pthread_t thread;
	int seen = -1;

	check("iopolicy-initial", policy_of(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_DISK) == IOPOL_DEFAULT
		&& policy_of(IOPOL_SCOPE_DARWIN_BG, IOPOL_TYPE_DISK) == IOPOL_UTILITY
		&& policy_of(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES) == IOPOL_MATERIALIZE_DATALESS_FILES_OFF);
	check("iopolicy-thread-and-process", set_policy(IOPOL_SCOPE_THREAD, IOPOL_TYPE_DISK, IOPOL_UTILITY) == 0
		&& set_policy(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_DISK, IOPOL_THROTTLE) == 0
		&& policy_of(IOPOL_SCOPE_THREAD, IOPOL_TYPE_DISK) == IOPOL_UTILITY
		&& policy_of(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_DISK) == IOPOL_THROTTLE);
	check("iopolicy-thread-own", pthread_create(&thread, NULL, other_thread, &seen) == 0
		&& pthread_join(thread, NULL) == 0 && seen == IOPOL_DEFAULT);
	in_child("iopolicy-child", io_policy_of_child);
	check("iopolicy-important-is-default", set_policy(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_DISK, IOPOL_IMPORTANT) == 0
		&& policy_of(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_DISK) == IOPOL_DEFAULT);
	check("iopolicy-atime", set_policy(IOPOL_SCOPE_THREAD, IOPOL_TYPE_VFS_ATIME_UPDATES, IOPOL_ATIME_UPDATES_OFF) == 0
		&& policy_of(IOPOL_SCOPE_THREAD, IOPOL_TYPE_VFS_ATIME_UPDATES) == IOPOL_ATIME_UPDATES_OFF
		&& policy_of(IOPOL_SCOPE_THREAD, IOPOL_TYPE_DISK) == IOPOL_UTILITY);
	check("iopolicy-bad-type", fails(set_policy(IOPOL_SCOPE_PROCESS, 9, 0), EINVAL));
	check("iopolicy-bad-scope", fails(set_policy(IOPOL_SCOPE_THREAD, TYPE_HFS_CASE, 0), EINVAL));
	check("iopolicy-bad-value", fails(set_policy(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_DISK, 6), EINVAL));
	check("iopolicy-bad-command", fails(__iopolicysys(3, &(struct iopolicy_param){ 0, 0, 0 }), EINVAL));
	check("iopolicy-entitled", fails(set_policy(IOPOL_SCOPE_PROCESS, IOPOL_TYPE_VFS_IGNORE_PERMISSIONS, 1), EPERM));
	check("iopolicy-get-efault", fails(__iopolicysys(IOPOL_GET, closed_page(PROT_NONE)), EFAULT));
	/* a page of zeros asks for the process disk policy: read, but not written back */
	check("iopolicy-readonly-efault", fails(__iopolicysys(IOPOL_GET, closed_page(PROT_READ)), EFAULT));
	check("iopolicy-libc", setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_STANDARD) == 0
		&& getiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS) == IOPOL_STANDARD);
}

static void login_of_child(void)
{
	char name[64];

	memset(name, 'x', sizeof(name));
	check("login-fork-keeps-name", __getlogin(name, sizeof(name)) == 0 && strcmp(name, "probe-login") == 0);
}

static void login_as_root(void)
{
	char name[64], longname[300];

	setuid(0);
	if (geteuid() != 0) {
		check("login-root-setup", 0);
		return;
	}
	check("setlogin-root", setlogin("probe-login") == 0);
	memset(name, 'x', sizeof(name));
	check("getlogin-answers-zero", __getlogin(name, sizeof(name)) == 0 && strcmp(name, "probe-login") == 0);
	memset(name, 'x', sizeof(name));
	check("getlogin-short-buffer", __getlogin(name, 3) == 0 && memcmp(name, "pro", 3) == 0 && name[3] == 'x');
	check("getlogin-libc", getlogin() != NULL && strcmp(getlogin(), "probe-login") == 0);
	check("getlogin-r-erange", getlogin_r(name, 3) == ERANGE);
	memset(longname, 'a', sizeof(longname) - 1);
	longname[sizeof(longname) - 1] = 0;
	check("setlogin-long-name", fails(setlogin(longname), EINVAL));
	check("setlogin-efault", fails(setlogin(closed_page(PROT_NONE)), EFAULT));
	in_child("login-child", login_of_child);
}

static void login_as_user(void)
{
	setuid(501);
	check("setlogin-user-eperm", geteuid() == 501 && fails(setlogin("probe-login"), EPERM));
}

static void getlogin_bad_pointer(void)
{
	check("getlogin-efault", fails(__getlogin(closed_page(PROT_NONE), 8), EFAULT));
	check("getlogin-readonly-efault", fails(__getlogin(closed_page(PROT_READ), 8), EFAULT));
}

static int mmap_fails(void *address, int prot, int flags, int fd, off_t offset, int error)
{
	void *got = mmap(address, 4096, prot, flags, fd, offset);
	int saved = errno;

	if (got != MAP_FAILED) {
		if (got != address)
			munmap(got, 4096);
		return 0;
	}
	return saved == error;
}

static void mapping_flags(void)
{
	const int anon = MAP_ANON | MAP_PRIVATE;
	char path[] = "/tmp/silent-success.XXXXXX";
	int fd = mkstemp(path);
	void *held, *low;

	if (fd < 0 || ftruncate(fd, 8192) != 0) {
		check("mmap-setup", 0);
		return;
	}
	held = mmap(NULL, 4096, PROT_READ, anon, -1, 0);
	check("mmap-unknown-flag", mmap_fails(NULL, PROT_READ, anon | 0x100000, -1, 0, EINVAL));
	check("mmap-jit-shared", mmap_fails(NULL, PROT_READ, MAP_ANON | MAP_SHARED | MAP_JIT, -1, 0, EINVAL));
	check("mmap-jit-fixed", held != MAP_FAILED
		&& mmap_fails(held, PROT_READ, anon | MAP_JIT | MAP_FIXED, -1, 0, EINVAL));
	check("mmap-resilient-anon", mmap_fails(NULL, PROT_READ, anon | MAP_RESILIENT_CODESIGN, -1, 0, EINVAL));
	check("mmap-resilient-exec",
		mmap_fails(NULL, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_RESILIENT_CODESIGN, fd, 0, EPERM));
	check("mmap-unaligned-offset", mmap_fails(NULL, PROT_READ, MAP_PRIVATE, fd, 1, EINVAL));
	low = mmap(NULL, 4096, PROT_READ, anon | 0x8000 /* MAP_32BIT */, -1, 0);
	check("mmap-32bit", low == MAP_FAILED ? errno == ENOMEM : (uintptr_t)low < 0x100000000ULL);
	low = mmap(NULL, 4096, PROT_READ | PROT_WRITE, anon | MAP_JIT | MAP_NORESERVE | MAP_NOCACHE, -1, 0);
	check("mmap-hints", low != MAP_FAILED);
	close(fd);
	unlink(path);
}

int main(void)
{
	/* a signal disposition: an action of the size libsystem_kernel writes */
	uint64_t action[8];

	file_commands();
	async_flag();
	thread_calls();
	check("audit-join-no-session", fails(audit_session_join(MACH_PORT_NULL), EINVAL));
	io_policy();
	in_child("login-root", login_as_root);
	in_child("login-user", login_as_user);
	in_child("getlogin-bad-pointer", getlogin_bad_pointer);
	mapping_flags();
	check("sigaction-no-signal", fails(__sigaction(0, NULL, action), EINVAL));
	check("sigaction-kill", fails(__sigaction(SIGKILL, NULL, action), EINVAL));

	if (failures) {
		printf("PROBE-FAIL " NAME " failures=%d\n", failures);
		return 1;
	}
	printf("PROBE-OK " NAME "\n");
	return 0;
}
