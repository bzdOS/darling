/* syscall-size-width-probe.c - a size or a request is taken at the width XNU takes it.
 *
 * START_AI_HEADER
 * MODULE: tests/src/syscall-size-width-probe.c
 * PURPOSE: a length above INT_MAX is EINVAL in read, write, pread, pwrite (and their $NOCANCEL forms) and readlinkat,
 *   not its low 32 bits; getdirentries64 does not take 4 GiB for none, is EINVAL on a regular file and ENOTSUP on a
 *   pipe; an ioctl request with anything above the low 32 bits is ENOTTY; gettimeofday fills the mach time it is given,
 *   leaves out any output that is null and is EFAULT for one it cannot write, through the library and, on x86_64, by
 *   the system call instruction itself; the seconds of __semwait_signal do not wrap in 32 bits, neither past a deadline
 *   nor past 2^32. Nothing large is allocated: every long length is refused or met by a few bytes of data.
 * INTERFACE: no arguments. One line per failed check, then one verdict line, exit 0 or 3:
 *   PROBE-OK syscall-size-width: all checks
 *   PROBE-FAIL syscall-size-width: <n> of <m> checks
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "syscall-size-width"
#define FILE_PATH "/tmp/syscall-size-width-probe.file"
#define LINK_PATH "/tmp/syscall-size-width-probe.link"
#define LINK_TARGET "0123456789abcdef"
#define DIR_PATH "/tmp/syscall-size-width-probe.d"

/* 2^32 + n: a length that an int reads as n */
#define OVER_32(n) ((size_t)0x100000000ULL + (n))

extern ssize_t nocancel_read(int fd, void* buf, size_t len) __asm("_read$NOCANCEL");
extern ssize_t nocancel_write(int fd, const void* buf, size_t len) __asm("_write$NOCANCEL");
extern ssize_t nocancel_pread(int fd, void* buf, size_t len, off_t at) __asm("_pread$NOCANCEL");
extern ssize_t nocancel_pwrite(int fd, const void* buf, size_t len, off_t at) __asm("_pwrite$NOCANCEL");
extern long raw_getdirentries64(int fd, void* buf, unsigned long bufsize, long* position) __asm("___getdirentries64");
extern int raw_semwait(int cond_sem, int mutex_sem, int timeout, int relative, int64_t seconds, int32_t nanoseconds)
	__asm("___semwait_signal_nocancel");

static int checks;
static int failures;

/* START_HELPERS */
static void check(int ok, const char* what, long got) {
	checks++;
	if (ok)
		return;
	failures++;
	printf("%s: failed: %s (got %ld, errno %d)\n", NAME, what, got, errno);
	fflush(stdout);
}

static void refused(long got, int error, const char* what) {
	check(got == -1 && errno == error, what, got);
}

static off_t size_of(int fd) {
	struct stat st;
	return fstat(fd, &st) == 0 ? st.st_size : -1;
}

/* a group runs in a child of its own: one that faults does not hide the others */
static void run(const char* name, void (*group)(void)) {
	int report[2], status, counts[2] = { 0, 0 };
	pid_t pid;

	if (pipe(report) != 0) {
		check(0, "pipe", 0);
		return;
	}
	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		close(report[0]);
		checks = failures = 0;
		group();
		counts[0] = checks;
		counts[1] = failures;
		fflush(stdout);
		write(report[1], counts, sizeof(counts));
		_exit(0);
	}
	close(report[1]);
	if (pid < 0 || read(report[0], counts, sizeof(counts)) != sizeof(counts)) {
		status = 0;
		if (pid > 0)
			waitpid(pid, &status, 0);
		printf("%s: failed: group %s did not finish (signal %d)\n", NAME, name, WIFSIGNALED(status) ? WTERMSIG(status) : 0);
		checks++;
		failures++;
	} else {
		waitpid(pid, &status, 0);
		checks += counts[0];
		failures += counts[1];
	}
	close(report[0]);
}
/* END_HELPERS */

/* START_GROUP_READ */
static void group_read(void) {
	char buf[16];
	int fd = open(FILE_PATH, O_CREAT | O_TRUNC | O_RDWR, 0600);
	volatile size_t over = OVER_32(8), int_max = INT_MAX;

	check(fd >= 0 && write(fd, "01234567", 8) == 8 && lseek(fd, 0, SEEK_SET) == 0, "file to read", fd);
	errno = 0;
	refused(read(fd, buf, over), EINVAL, "read of 2^32+8");
	check(lseek(fd, 0, SEEK_CUR) == 0, "read of 2^32+8 leaves the position", lseek(fd, 0, SEEK_CUR));
	lseek(fd, 0, SEEK_SET);
	errno = 0;
	refused(nocancel_read(fd, buf, over), EINVAL, "read$NOCANCEL of 2^32+8");
	errno = 0;
	refused(pread(fd, buf, over, 0), EINVAL, "pread of 2^32+8");
	errno = 0;
	refused(nocancel_pread(fd, buf, over, 0), EINVAL, "pread$NOCANCEL of 2^32+8");
	errno = 0;
	refused(read(fd, buf, int_max + 1), EINVAL, "read of INT_MAX+1");
	lseek(fd, 0, SEEK_SET);
	long got = read(fd, buf, int_max);
	check(got == 8 && memcmp(buf, "01234567", 8) == 0, "read of INT_MAX is accepted", got);
	close(fd);
}
/* END_GROUP_READ */

/* START_GROUP_WRITE */
static void group_write(void) {
	int fd = open(FILE_PATH, O_CREAT | O_TRUNC | O_RDWR, 0600);
	volatile size_t over = OVER_32(4);

	check(fd >= 0, "file to write", fd);
	errno = 0;
	refused(write(fd, "abcd", over), EINVAL, "write of 2^32+4");
	errno = 0;
	refused(nocancel_write(fd, "abcd", over), EINVAL, "write$NOCANCEL of 2^32+4");
	errno = 0;
	refused(pwrite(fd, "abcd", over, 0), EINVAL, "pwrite of 2^32+4");
	errno = 0;
	refused(nocancel_pwrite(fd, "abcd", over, 0), EINVAL, "pwrite$NOCANCEL of 2^32+4");
	check(size_of(fd) == 0, "a refused write leaves the file empty", size_of(fd));
	close(fd);
}
/* END_GROUP_WRITE */

/* START_GROUP_DESCRIPTOR */
/* XNU looks the descriptor up before the length: one not open for the operation is EBADF whatever the length says */
static void group_descriptor(void) {
	char buf[16];
	volatile size_t over = OVER_32(4);
	int fd = open(FILE_PATH, O_CREAT | O_TRUNC | O_RDWR, 0600);
	close(fd);
	int reads = open(FILE_PATH, O_RDONLY);
	int writes = open(FILE_PATH, O_WRONLY);

	check(reads >= 0 && writes >= 0, "file opened one way only", reads);
	errno = 0;
	refused(read(-1, buf, over), EBADF, "read of 2^32+4 from no descriptor");
	errno = 0;
	refused(read(writes, buf, over), EBADF, "read of 2^32+4 from a write-only descriptor");
	errno = 0;
	refused(pread(writes, buf, over, 0), EBADF, "pread of 2^32+4 from a write-only descriptor");
	errno = 0;
	refused(write(-1, "abcd", over), EBADF, "write of 2^32+4 to no descriptor");
	errno = 0;
	refused(write(reads, "abcd", over), EBADF, "write of 2^32+4 to a read-only descriptor");
	errno = 0;
	refused(pwrite(reads, "abcd", over, 0), EBADF, "pwrite of 2^32+4 to a read-only descriptor");
	close(reads);
	close(writes);
}
/* END_GROUP_DESCRIPTOR */

/* START_GROUP_PATHS */
static void group_paths(void) {
	char buf[64];
	volatile size_t over = OVER_32(4);

	unlink(LINK_PATH);
	check(symlink(LINK_TARGET, LINK_PATH) == 0, "link to read", 0);
	memset(buf, 0, sizeof(buf));
	errno = 0;
	refused(readlinkat(AT_FDCWD, LINK_PATH, buf, over), EINVAL, "readlinkat of 2^32+4");
	check(buf[0] == 0, "a refused readlinkat writes nothing", buf[0]);
	long got = readlinkat(AT_FDCWD, LINK_PATH, buf, sizeof(buf));
	check(got == (long)strlen(LINK_TARGET), "readlinkat of the whole link", got);
	unlink(LINK_PATH);
}

static void group_dirent(void) {
	static char buf[4096];
	long position = 0;

	/* an empty directory of its own: every record it can give fits the buffer whatever length is claimed */
	mkdir(DIR_PATH, 0700);
	int fd = open(DIR_PATH, O_RDONLY);
	check(fd >= 0, "directory to read", fd);
	errno = 0;
	long got = raw_getdirentries64(fd, buf, OVER_32(0), &position);
	/* XNU also writes its flags at the end of a length this long, past this buffer: EFAULT there, never EINVAL */
	check(got > 0 || (got == -1 && errno == EFAULT), "getdirentries64 of 4 GiB is not of none", got);
	close(fd);
	rmdir(DIR_PATH);

	/* what is not a directory is EINVAL, what is no file at all ENOTSUP */
	int file = open(FILE_PATH, O_CREAT | O_TRUNC | O_RDWR, 0600), ends[2] = { -1, -1 };
	check(file >= 0 && pipe(ends) == 0, "file and pipe to read as a directory", file);
	errno = 0;
	refused(raw_getdirentries64(file, buf, sizeof(buf), &position), EINVAL, "getdirentries64 of a regular file");
	errno = 0;
	refused(raw_getdirentries64(ends[0], buf, sizeof(buf), &position), ENOTSUP, "getdirentries64 of a pipe");
	close(file);
	close(ends[0]);
	close(ends[1]);
}
/* END_GROUP_PATHS */

/* START_GROUP_IOCTL */
static void group_ioctl(void) {
	int ends[2] = { -1, -1 }, on = 1;
	/* what an int holding FIONBIO becomes on its way to an unsigned long parameter */
	volatile int narrowed = (int)FIONBIO;
	volatile unsigned long above = 0x100000000UL | FIOCLEX;

	check(pipe(ends) == 0, "pipe for ioctl", 0);
	errno = 0;
	refused(ioctl(ends[0], (unsigned long)narrowed, &on), ENOTTY, "ioctl FIONBIO sign-extended");
	check((fcntl(ends[0], F_GETFL) & O_NONBLOCK) == 0, "a refused FIONBIO changes nothing", 0);
	errno = 0;
	refused(ioctl(ends[0], above), ENOTTY, "ioctl FIOCLEX with a bit above 32");
	check((fcntl(ends[0], F_GETFD) & FD_CLOEXEC) == 0, "a refused FIOCLEX changes nothing", 0);
	long got = ioctl(ends[0], FIONBIO, &on);
	check(got == 0 && (fcntl(ends[0], F_GETFL) & O_NONBLOCK) != 0, "ioctl FIONBIO", got);
	got = ioctl(ends[0], FIOCLEX);
	check(got == 0 && (fcntl(ends[0], F_GETFD) & FD_CLOEXEC) != 0, "ioctl FIOCLEX", got);
	close(ends[0]);
	close(ends[1]);
}
/* END_GROUP_IOCTL */

/* START_GROUP_TIME */
static void group_time(void) {
	struct timeval tv = { 0, 0 };
	uint64_t mach = 0;

	uint64_t before = mach_absolute_time();
	long got = syscall(SYS_gettimeofday, &tv, NULL, &mach);
	uint64_t after = mach_absolute_time();
	check(got == 0 && tv.tv_sec > 0, "gettimeofday date", got);
	check(mach >= before && mach <= after, "gettimeofday mach time", (long)mach);

	mach = 0;
	got = syscall(SYS_gettimeofday, NULL, NULL, &mach);
	check(got == 0 && mach >= after, "gettimeofday of the mach time alone", got);
	got = syscall(SYS_gettimeofday, NULL, NULL, NULL);
	check(got == 0, "gettimeofday with nothing to fill", got);
	/* what a two-argument caller leaves as the third */
	errno = 0;
	refused(syscall(SYS_gettimeofday, &tv, NULL, (void*)1), EFAULT, "gettimeofday of an unwritable mach time");
	errno = 0;
	refused(syscall(SYS_gettimeofday, (void*)1, NULL, NULL), EFAULT, "gettimeofday of an unwritable date");
	errno = 0;
	refused(syscall(SYS_gettimeofday, NULL, (void*)1, NULL), EFAULT, "gettimeofday of an unwritable time zone");

	/* with both of the last two asked for, the mach time still arrives and is still checked */
	struct timezone zone;
	mach = 0;
	got = syscall(SYS_gettimeofday, &tv, &zone, &mach);
	check(got == 0 && mach >= after, "gettimeofday with a time zone and a mach time", (long)mach);
	errno = 0;
	refused(syscall(SYS_gettimeofday, &tv, &zone, (void*)1), EFAULT, "gettimeofday of a mach time unwritable after a time zone");
}
/* END_GROUP_TIME */

/* START_GROUP_RAW_TIME */
#if defined(__x86_64__)
/* past the C library, as a program with its own system call instructions does it: errno comes back negated */
static long raw_gettimeofday(struct timeval* tv, void* tz, uint64_t* mach)
{
	long ret = 0x2000000 | SYS_gettimeofday;
	unsigned char failed;
	__asm__ volatile("syscall\n\tsetc %1" : "+a"(ret), "=q"(failed), "+d"(mach) : "D"(tv), "S"(tz)
		: "rcx", "r8", "r9", "r10", "r11", "cc", "memory");
	return failed ? -ret : ret;
}

static void group_raw_time(void)
{
	struct timeval tv = { 0, 0 };
	uint64_t mach = 0, before = mach_absolute_time();
	long got = raw_gettimeofday(&tv, NULL, &mach);
	uint64_t after = mach_absolute_time();
	check(got == 0 && mach >= before && mach <= after, "raw gettimeofday mach time", (long)mach);
	got = raw_gettimeofday(&tv, NULL, (uint64_t*)1);
	check(got == -EFAULT, "raw gettimeofday of an unwritable mach time", got);
}
#endif
/* END_GROUP_RAW_TIME */

/* START_GROUP_SEMWAIT */
static long semwait(semaphore_t sem, int relative, int64_t seconds) {
	errno = 0;
	return raw_semwait((int)sem, 0, 1, relative, seconds, 0);
}

static void group_semwait(void) {
	semaphore_t empty = 0, posted = 0;
	struct timeval now = { 0, 0 };

	if (semaphore_create(mach_task_self(), &empty, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS
		|| semaphore_create(mach_task_self(), &posted, SYNC_POLICY_FIFO, 2) != KERN_SUCCESS) {
		check(0, "semaphore_create", 0);
		return;
	}
	gettimeofday(&now, NULL);
	alarm(10); /* a wrapped deadline sleeps for a century */

	refused(semwait(empty, 0, (int64_t)now.tv_sec + 1), ETIMEDOUT, "semwait until a near deadline");
	refused(semwait(empty, 0, (int64_t)now.tv_sec - 1), ETIMEDOUT, "semwait until a passed deadline");
	long got = semwait(posted, 0, (int64_t)now.tv_sec - 1);
	check(got == 0, "semwait past the deadline takes a posted semaphore", got);
	refused(semwait(posted, 1, (int64_t)0x100000000LL), EINTR, "semwait of 2^32 seconds is not one of none");
	alarm(0);
}
/* END_GROUP_SEMWAIT */

int main(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);

	run("read", group_read);
	run("write", group_write);
	run("descriptor", group_descriptor);
	run("readlinkat", group_paths);
	run("getdirentries64", group_dirent);
	run("ioctl", group_ioctl);
	run("gettimeofday", group_time);
#if defined(__x86_64__)
	run("raw gettimeofday", group_raw_time);
#endif
	run("semwait", group_semwait);
	unlink(FILE_PATH);

	if (failures) {
		printf("PROBE-FAIL %s: %d of %d checks\n", NAME, failures, checks);
		return 3;
	}
	printf("PROBE-OK %s: all checks\n", NAME);
	return 0;
}
