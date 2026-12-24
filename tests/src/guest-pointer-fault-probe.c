/* guest-pointer-fault-probe.c - bad guest pointers return EFAULT, not a loader crash.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-pointer-fault-probe.c
 * PURPOSE: emulated calls in the loader must copy through guest_copy with a fault-recovery point.
 *   An unmapped, cross-boundary or read-only non-NULL pointer must return EFAULT. The guest's own
 *   SIGSEGV handler must not be invoked for such a fault, while a genuine guest fault still reaches it.
 * INTERFACE: no arguments. Every case runs in its own fork; a case exits 0 when its expectation holds.
 *   Prints PROBE-CASE lines and one final PROBE-OK / PROBE-FAIL verdict line, exit 0 or 1.
 * END_AI_HEADER
 */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "guest-pointer-fault-probe"
#define LINUX_SYS_read           0
#define LINUX_SYS_bind          49
#define LINUX_SYS_fcntl         72
#define LINUX_SYS_sysinfo       99
#define LINUX_SYS_prctl        157
#define LINUX_SYS_timerfd_create 283
#define LINUX_SYS_timerfd_settime 286

#define DARLING_PR_MOUNTS    0x444d4e54
#define DARLING_MOUNTS_PATH  1
#define LINUX_F_GETLK        5
#define LINUX_F_RDLCK        0
#define LINUX_F_UNLCK        2

struct linux_sysinfo {
	unsigned long uptime;
	unsigned long loads[3];
	unsigned long totalram, freeram, sharedram, bufferram;
	unsigned long totalswap, freeswap;
	unsigned short procs;
	unsigned short pad;
	unsigned long totalhigh, freehigh;
	unsigned int mem_unit;
	char _f[20 - 2 * sizeof(long) - sizeof(int)];
};
/* no length byte in front of the family */
struct linux_sockaddr_in {
	uint16_t family, port;
	unsigned char addr[4], zero[8];
};
struct linux_flock {
	short l_type, l_whence;
	long l_start, l_len;
	int l_pid;
	short _pad;
};
struct linux_itimerspec {
	struct timespec it_interval, it_value;
};

/* The loader translates only the raw call of libsystem_kernel. A syscall instruction of this file would go to the host
 * kernel under the number of another system. */
static int (*raw_call)(int nr, long a1, long a2, long a3, long a4, long a5, long a6);
static long last_result;

static long linux_call(int nr, long a1, long a2, long a3, long a4, long a5, long a6)
{
	last_result = raw_call(nr, a1, a2, a3, a4, a5, a6);
	return last_result;
}

static char *pages;
static long page_size;
static char *rw_page, *none_page, *ro_page;

static void guest_segv_handler(int signo)
{
	(void)signo;
	_exit(77);
}

static int bad_sysinfo(void)
{
	return linux_call(LINUX_SYS_sysinfo, (long)(none_page + 8), 0, 0, 0, 0, 0) == -EFAULT;
}

static int good_sysinfo(void)
{
	struct linux_sysinfo si;

	memset(&si, 0, sizeof(si));
	if (linux_call(LINUX_SYS_sysinfo, (long)&si, 0, 0, 0, 0, 0) != 0)
		return 0;
	return si.mem_unit == 1 && si.totalram > 0;
}

static int crossing_sysinfo(void)
{
	return linux_call(LINUX_SYS_sysinfo, (long)(rw_page + page_size - 16), 0, 0, 0, 0, 0) == -EFAULT;
}

static int readonly_sysinfo(void)
{
	return linux_call(LINUX_SYS_sysinfo, (long)(ro_page + 8), 0, 0, 0, 0, 0) == -EFAULT;
}

static int null_sysinfo(void)
{
	return linux_call(LINUX_SYS_sysinfo, 0, 0, 0, 0, 0, 0) == -EFAULT;
}

static int bad_bind(void)
{
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	long r;

	if (fd < 0)
		return 0;
	r = linux_call(LINUX_SYS_bind, fd, (long)(none_page + 8), sizeof(struct linux_sockaddr_in), 0, 0, 0);
	close(fd);
	return r == -EFAULT;
}

static int crossing_bind(void)
{
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	long r;

	if (fd < 0)
		return 0;
	r = linux_call(LINUX_SYS_bind, fd, (long)(rw_page + page_size - 8),
	    sizeof(struct linux_sockaddr_in), 0, 0, 0);
	close(fd);
	return r == -EFAULT;
}

static int good_bind(void)
{
	struct linux_sockaddr_in sin = { AF_INET, 0, { 127, 0, 0, 1 }, { 0 } };
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	long r;

	if (fd < 0)
		return 0;
	r = linux_call(LINUX_SYS_bind, fd, (long)&sin, sizeof(sin), 0, 0, 0);
	close(fd);
	return r == 0;
}

static int scratch_file(void)
{
	char path[] = "/tmp/guest-pointer-fault.XXXXXX";
	int fd = mkstemp(path);

	if (fd >= 0)
		unlink(path);
	return fd;
}

static int bad_fcntl(void)
{
	int fd = scratch_file();

	return fd >= 0 && linux_call(LINUX_SYS_fcntl, fd, LINUX_F_GETLK, (long)(none_page + 8), 0, 0, 0) == -EFAULT;
}

static int good_fcntl(void)
{
	struct linux_flock fl;
	int fd = scratch_file();

	if (fd < 0)
		return 0;
	memset(&fl, 0, sizeof(fl));
	fl.l_type = LINUX_F_RDLCK;
	return linux_call(LINUX_SYS_fcntl, fd, LINUX_F_GETLK, (long)&fl, 0, 0, 0) == 0 && fl.l_type == LINUX_F_UNLCK;
}

static int bad_mounts(void)
{
	return linux_call(LINUX_SYS_prctl, DARLING_PR_MOUNTS, DARLING_MOUNTS_PATH,
	    (long)"/", (long)(none_page + 8), 0, 0) == -EFAULT;
}

static int readonly_mounts(void)
{
	return linux_call(LINUX_SYS_prctl, DARLING_PR_MOUNTS, DARLING_MOUNTS_PATH,
	    (long)"/", (long)(ro_page + 8), 0, 0) == -EFAULT;
}

static int good_mounts(void)
{
	/* Darwin's statfs64 is 2168 bytes, the file system type is at 72 */
	char entry[4096];

	memset(entry, 0, sizeof(entry));
	return linux_call(LINUX_SYS_prctl, DARLING_PR_MOUNTS, DARLING_MOUNTS_PATH,
	    (long)"/", (long)entry, 0, 0) == 0 && entry[72] != 0;
}

/* expired by the time it is read: the read of a timer that has not fired would wait */
static int expired_timer(void)
{
	struct linux_itimerspec its;
	int fd = (int)linux_call(LINUX_SYS_timerfd_create, 1 /* CLOCK_MONOTONIC */, 0, 0, 0, 0, 0);

	if (fd < 0)
		return -1;
	memset(&its, 0, sizeof(its));
	its.it_value.tv_nsec = 1;
	if (linux_call(LINUX_SYS_timerfd_settime, fd, 0, (long)&its, 0, 0, 0) != 0)
		return -1;
	usleep(2000);
	return fd;
}

static int bad_timerfd_read(void)
{
	int fd = expired_timer();

	return fd >= 0 && linux_call(LINUX_SYS_read, fd, (long)(none_page + 8), 8, 0, 0, 0) == -EFAULT;
}

static int good_timerfd_read(void)
{
	uint64_t count = 0;
	int fd = expired_timer();

	return fd >= 0 && linux_call(LINUX_SYS_read, fd, (long)&count, sizeof(count), 0, 0, 0) == 8 && count >= 1;
}

static int handler_not_called(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = guest_segv_handler;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGSEGV, &sa, NULL) != 0)
		return 0;
	return linux_call(LINUX_SYS_sysinfo, (long)(none_page + 8), 0, 0, 0, 0, 0) == -EFAULT;
}

static int handler_on_real_fault(void)
{
	struct sigaction sa;
	volatile int sink;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = guest_segv_handler;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGSEGV, &sa, NULL) != 0)
		return 0;
	sink = *(volatile int *)(none_page + 8);
	(void)sink;
	return 0;
}

struct case_entry {
	const char *name;
	int (*fn)(void);
	int expect;
};

static const struct case_entry cases[] = {
	{ "sysinfo-bad", bad_sysinfo, 0 },
	{ "sysinfo-good", good_sysinfo, 0 },
	{ "sysinfo-crossing", crossing_sysinfo, 0 },
	{ "sysinfo-readonly", readonly_sysinfo, 0 },
	{ "sysinfo-null", null_sysinfo, 0 },
	{ "bind-bad", bad_bind, 0 },
	{ "bind-crossing", crossing_bind, 0 },
	{ "bind-good", good_bind, 0 },
	{ "fcntl-bad", bad_fcntl, 0 },
	{ "fcntl-good", good_fcntl, 0 },
	{ "mounts-bad", bad_mounts, 0 },
	{ "mounts-readonly", readonly_mounts, 0 },
	{ "mounts-good", good_mounts, 0 },
	{ "timerfd-bad", bad_timerfd_read, 0 },
	{ "timerfd-good", good_timerfd_read, 0 },
	{ "guest-handler-not-called", handler_not_called, 0 },
	{ "guest-handler-on-real-fault", handler_on_real_fault, 77 },
};

int main(void)
{
	int bad = 0;
	size_t i, n = sizeof(cases) / sizeof(cases[0]);

	setbuf(stdout, NULL);
	*(void **)&raw_call = dlsym(RTLD_DEFAULT, "__linux_syscall");
	if (raw_call == NULL) {
		printf("PROBE-FAIL %s libsystem_kernel has no raw call\n", NAME);
		return 1;
	}
	page_size = getpagesize();
	pages = mmap(NULL, (size_t)page_size * 3, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (pages == MAP_FAILED) {
		printf("PROBE-FAIL %s mmap\n", NAME);
		return 1;
	}
	rw_page = pages;
	none_page = pages + page_size;
	ro_page = pages + 2 * page_size;
	if (mprotect(none_page, (size_t)page_size, PROT_NONE) != 0 ||
	    mprotect(ro_page, (size_t)page_size, PROT_READ) != 0) {
		printf("PROBE-FAIL %s mprotect\n", NAME);
		return 1;
	}

	for (i = 0; i < n; i++) {
		pid_t pid = fork();
		int status = 0;

		if (pid < 0) {
			printf("PROBE-CASE %s fork-fail\n", cases[i].name);
			bad++;
			continue;
		}
		if (pid == 0) {
			int ok = cases[i].fn();

			if (!ok)
				printf("PROBE-CASE %s last call returned %ld\n", cases[i].name, last_result);
			_exit(ok ? 0 : 1);
		}
		if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != cases[i].expect) {
			printf("PROBE-CASE %s FAIL status=0x%x expect=%d\n",
			    cases[i].name, status, cases[i].expect);
			bad++;
		} else {
			printf("PROBE-CASE %s OK\n", cases[i].name);
		}
	}

	munmap(pages, (size_t)page_size * 3);
	if (bad)
		printf("PROBE-FAIL %s failures=%d of %zu\n", NAME, bad, n);
	else
		printf("PROBE-OK %s cases=%zu\n", NAME, n);
	return bad != 0;
}
