/* caller-buffer-probe.c - nothing is written past the buffer the caller gave.
 *
 * START_AI_HEADER
 * MODULE: tests/src/caller-buffer-probe.c
 * PURPOSE: calls that copy a result into the caller's buffer (getattrlist and its relatives, getdirentries, statfs and
 *   getfsstat with and without 64-bit inodes, proc_pidinfo, sysctl, getlogin, csrctl, readlink, getsockname,
 *   getsockopt, recvmsg control data), each with sizes of 0, 4, 8, the exact one and more, in front of bytes that have
 *   to stay as they were. Also: ATTR_DIR_ENTRYCOUNT does not count "." and "..", does not move the caller's directory
 *   position, and TIOCIXON returns 0. Directory reads with little room lose no entry and report where they started.
 *   More descriptors than the control buffer holds leave none open behind it, and
 *   LOCAL_PEERPID names the peer of a socketpair and of a connection (a listening socket has none).
 * INTERFACE: no arguments (the argument "getlogin" is the probe's own, for its child without USER). One line per failed
 *   check, then one verdict line, exit 0 or 3:
 *   PROBE-OK caller-buffer: all checks
 *   PROBE-FAIL caller-buffer: <n> of <m> checks
 * END_AI_HEADER
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/proc_info.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/ucred.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "caller-buffer"
#define DIR_PATH "/tmp/caller-buffer-probe.d"
#define FILE_PATH DIR_PATH "/a"
#define LINK_PATH "/tmp/caller-buffer-probe.link"
#define LINK_TARGET "0123456789abcdef"
#define SOCKET_PATH "/tmp/caller-buffer-probe.sock"
/* files with four-letter names: their records differ in size between the two kernels */
#define NAMES_PATH "/tmp/caller-buffer-probe.names"
#define NAMES 12

#define AREA 65536
#define FILL 0xA5

/* struct statfs without 64-bit inodes (XNU bsd/sys/mount.h), LP64 */
#define LEGACY_STATFS_SIZE 336
#define LEGACY_BSIZE_AT 8
#define LEGACY_TYPENAME_AT 104
#define LEGACY_ONNAME_AT 119

/* flavors and a size the public headers do not give */
#define FLAVOR_PATHINFO 11
#define FLAVOR_UNIQIDENTIFIER 17
#define UNIQIDENTIFIER_SIZE 56

extern int legacy_statfs(const char* path, void* buf) __asm("_statfs");
extern int legacy_fstatfs(int fd, void* buf) __asm("_fstatfs");
extern int legacy_getfsstat(void* buf, int bufsize, int flags) __asm("_getfsstat");
extern int legacy_getdirentries(int fd, char* buf, int nbytes, long* basep) __asm("_getdirentries");
extern long raw_getdirentries64(int fd, void* buf, unsigned long bufsize, long* position) __asm("___getdirentries64");
extern int raw_getlogin(char* buf, unsigned int len) __asm("___getlogin");
extern int raw_csrctl(uint32_t op, void* useraddr, size_t usersize) __asm("___csrctl");

static unsigned char area[AREA] __attribute__((aligned(16)));
static int checks;
static int failures;

/* START_HELPERS */
static unsigned char* fresh(void) {
	memset(area, FILL, sizeof(area));
	return area;
}

/* every byte from `from` on is still what fresh() left */
static int intact(long from) {
	for (long i = from < 0 ? 0 : from; i < AREA; i++) {
		if (area[i] != FILL)
			return 0;
	}
	return 1;
}

static void check(int ok, const char* what, long size) {
	checks++;
	if (ok)
		return;
	failures++;
	printf("%s: failed: %s (size %ld, errno %d)\n", NAME, what, size, errno);
	fflush(stdout);
}

static uint32_t word_at(int offset) {
	uint32_t value;
	memcpy(&value, area + offset, sizeof(value));
	return value;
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

/* START_ATTRLIST */
#define ATTR_KINDS 3

static int attr_call(int kind, const char* path, int fd, struct attrlist* list, void* buf, size_t size, unsigned int options) {
	if (kind == 0)
		return getattrlist(path, list, buf, size, options);
	if (kind == 1)
		return fgetattrlist(fd, list, buf, size, options);
	return getattrlistat(AT_FDCWD, path, list, buf, size, options);
}

static void group_attrlist(void) {
	static const char* const names[ATTR_KINDS] = { "getattrlist", "fgetattrlist", "getattrlistat" };
	static const long sizes[] = { 0, 1, 3, 4, 8, 12, 47, 48, 128 };
	const long needed = 4 + 4 + 32 + 8; /* length, tag, Finder information, resource fork length */
	struct attrlist file_list, dir_list;
	char what[96];
	int file = open(FILE_PATH, O_RDONLY);
	int dir = open(DIR_PATH, O_RDONLY);

	memset(&file_list, 0, sizeof(file_list));
	file_list.bitmapcount = ATTR_BIT_MAP_COUNT;
	file_list.commonattr = ATTR_CMN_FNDRINFO | ATTR_CMN_OBJTAG;
	file_list.fileattr = ATTR_FILE_RSRCLENGTH;
	memset(&dir_list, 0, sizeof(dir_list));
	dir_list.bitmapcount = ATTR_BIT_MAP_COUNT;
	dir_list.dirattr = ATTR_DIR_ENTRYCOUNT;

	for (int kind = 0; kind < ATTR_KINDS; kind++) {
		for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
			long size = sizes[i];
			long copied = size < needed ? size : needed;
			int rc;

			fresh();
			errno = 0;
			rc = attr_call(kind, FILE_PATH, file, &file_list, area, size, 0);
			snprintf(what, sizeof(what), "%s: bytes past the buffer", names[kind]);
			check(intact(size < 4 ? 0 : copied), what, size);
			if (size < 4) {
				snprintf(what, sizeof(what), "%s: a buffer without room for the length is ERANGE", names[kind]);
				check(rc == -1 && errno == ERANGE, what, size);
				continue;
			}
			snprintf(what, sizeof(what), "%s: the length is the length copied", names[kind]);
			check(rc == 0 && word_at(0) == (uint32_t)copied, what, size);
			if (size >= 8) {
				snprintf(what, sizeof(what), "%s: the tag comes before the Finder information", names[kind]);
				check(word_at(4) == 16 /* VT_HFS */, what, size);
			}

			fresh();
			rc = attr_call(kind, FILE_PATH, file, &file_list, area, size, FSOPT_REPORT_FULLSIZE);
			snprintf(what, sizeof(what), "%s: with FSOPT_REPORT_FULLSIZE the whole length, the part that fits", names[kind]);
			check(rc == 0 && word_at(0) == (uint32_t)needed && intact(copied), what, size);
		}

		for (size_t i = 0; i < 3; i++) {
			static const long dir_sizes[] = { 4, 8, 64 };
			long size = dir_sizes[i];
			int rc;

			fresh();
			rc = attr_call(kind, DIR_PATH, dir, &dir_list, area, size, 0);
			snprintf(what, sizeof(what), "%s: entry count within the buffer", names[kind]);
			check(rc == 0 && word_at(0) == (uint32_t)(size < 8 ? size : 8) && intact(size < 8 ? size : 8), what, size);
			if (size >= 8) {
				snprintf(what, sizeof(what), "%s: \".\" and \"..\" are not entries (3 files)", names[kind]);
				check(word_at(4) == 3, what, word_at(4));
			}
		}
	}

	/* the caller's position in the directory is its own */
	lseek(dir, 0, SEEK_SET);
	fresh();
	attr_call(1, DIR_PATH, dir, &dir_list, area, 8, 0);
	check(lseek(dir, 0, SEEK_CUR) == 0, "fgetattrlist leaves the directory position", 8);
	fresh();
	check(attr_call(1, DIR_PATH, dir, &dir_list, area, 8, 0) == 0 && word_at(4) == 3,
		"a second count is the same", word_at(4));

	close(file);
	close(dir);
}
/* END_ATTRLIST */

/* START_DIRENTRIES */
/* reads on from the descriptor's position until a read gives nothing and returns the number of
 * records; the "nmNN" ones are marked in *seen. Each read has to report the position it began at */
static int drain(int dir, long size, int legacy, unsigned int* seen) {
	const int reclen_at = legacy ? 4 : 16;
	const int name_at = legacy ? 8 : 21;
	int records = 0;

	while (records <= 2 * NAMES) {
		long before = lseek(dir, 0, SEEK_CUR);
		long base = -1;
		uint16_t reclen;
		long rc;

		fresh();
		rc = legacy ? legacy_getdirentries(dir, (char*)area, (int)size, &base)
			    : raw_getdirentries64(dir, area, size, &base);
		if (rc <= 0)
			break;
		check(base == before, "a directory read reports where it began", size);
		for (long at = 0; at < rc; at += reclen) {
			const char* name = (const char*)area + at + name_at;

			memcpy(&reclen, area + at + reclen_at, sizeof(reclen));
			if (reclen == 0)
				break;
			records++;
			if (name[0] == 'n' && name[1] == 'm')
				*seen |= 1u << atoi(name + 2);
		}
	}
	return records;
}

static void short_reads(void) {
	const unsigned int all = (1u << NAMES) - 1;
	char path[sizeof(NAMES_PATH) + 8];
	int dir;

	mkdir(NAMES_PATH, 0700);
	for (int i = 0; i < NAMES; i++) {
		snprintf(path, sizeof(path), "%s/nm%02d", NAMES_PATH, i);
		close(open(path, O_CREAT | O_WRONLY, 0600));
	}
	dir = open(NAMES_PATH, O_RDONLY);

	for (int legacy = 0; legacy <= 1; legacy++) {
		/* room for "." and "..", not for a name */
		const long dots_only = legacy ? 12 : 28;
		unsigned int seen = 0;
		int records;

		lseek(dir, 0, SEEK_SET);
		records = drain(dir, 112, legacy, &seen);
		check(records == NAMES + 2 && seen == all, "reads of 112 bytes give every entry once", records);

		seen = 0;
		lseek(dir, 0, SEEK_SET);
		records = drain(dir, dots_only, legacy, &seen);
		records += drain(dir, 4096, legacy, &seen);
		check(records == NAMES + 2 && seen == all, "a record that did not fit is still there for the next read", records);
	}

	close(dir);
	for (int i = 0; i < NAMES; i++) {
		snprintf(path, sizeof(path), "%s/nm%02d", NAMES_PATH, i);
		unlink(path);
	}
	rmdir(NAMES_PATH);
}

static void group_dirent(void) {
	static const long sizes[] = { 0, 4, 8, 11, 12, 26, 27, 28, 29, 55, 56, 4096 };
	int dir = open(DIR_PATH, O_RDONLY);
	long base = 0;

	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		long size = sizes[i];
		long rc;

		lseek(dir, 0, SEEK_SET);
		fresh();
		errno = 0;
		rc = raw_getdirentries64(dir, area, size, &base);
		check(rc <= size && intact(size), "getdirentries64 stays within the buffer", size);
		/* the shortest record, "." rounded up, is 28 bytes: less is an error, not the end of the directory */
		if (size < 28)
			check(rc == -1 && errno == EINVAL, "getdirentries64 without room for a record is EINVAL", size);
		if (size == 4096)
			check(rc > 0, "getdirentries64 reads entries", size);

		lseek(dir, 0, SEEK_SET);
		fresh();
		errno = 0;
		rc = legacy_getdirentries(dir, (char*)area, (int)size, &base);
		check(rc <= size && intact(size), "getdirentries stays within the buffer", size);
		/* "." is 12 bytes in the older record */
		if (size < 12)
			check(rc == -1 && errno == EINVAL, "getdirentries without room for a record is EINVAL", size);
		if (size == 4096)
			check(rc > 0, "getdirentries reads entries", size);
	}
	close(dir);
	short_reads();
}
/* END_DIRENTRIES */

/* START_STATFS */
static void legacy_statfs_case(const char* what, int rc, const struct statfs* whole) {
	long bsize;

	check(rc == 0, what, 0);
	check(intact(LEGACY_STATFS_SIZE), "statfs without 64-bit inodes writes its 336 bytes only", LEGACY_STATFS_SIZE);
	memcpy(&bsize, area + LEGACY_BSIZE_AT, sizeof(bsize));
	check(bsize == (long)whole->f_bsize, "statfs without 64-bit inodes: block size", LEGACY_STATFS_SIZE);
	check(strncmp((char*)area + LEGACY_TYPENAME_AT, whole->f_fstypename, 14) == 0,
		"statfs without 64-bit inodes: type name", LEGACY_STATFS_SIZE);
	check(strncmp((char*)area + LEGACY_ONNAME_AT, whole->f_mntonname, 89) == 0,
		"statfs without 64-bit inodes: mount point", LEGACY_STATFS_SIZE);
}

static void group_statfs(void) {
	struct statfs whole;
	int fd = open("/", O_RDONLY);
	int mounts, rc;

	check(statfs("/", &whole) == 0, "statfs", 0);
	fresh();
	rc = legacy_statfs("/", area);
	legacy_statfs_case("statfs without 64-bit inodes", rc, &whole);
	fresh();
	rc = legacy_fstatfs(fd, area);
	legacy_statfs_case("fstatfs without 64-bit inodes", rc, &whole);
	close(fd);

	mounts = legacy_getfsstat(NULL, 0, MNT_NOWAIT);
	check(mounts > 0, "getfsstat counts the mounts", 0);
	{
		const long sizes[] = { 0, 4, 8, LEGACY_STATFS_SIZE - 1, LEGACY_STATFS_SIZE, 2 * LEGACY_STATFS_SIZE,
			AREA / 2 };
		for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
			long size = sizes[i];

			fresh();
			rc = legacy_getfsstat(area, (int)size, MNT_NOWAIT);
			check(rc >= 0 && (long)rc * LEGACY_STATFS_SIZE <= size && intact(size),
				"getfsstat without 64-bit inodes stays within the buffer", size);
		}
	}
	{
		const long one = sizeof(struct statfs);
		const long sizes[] = { 0, 4, 8, one - 1, one, 2 * one };
		for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
			long size = sizes[i];

			fresh();
			rc = getfsstat((struct statfs*)area, (int)size, MNT_NOWAIT);
			check(rc >= 0 && (long)rc * one <= size && intact(size), "getfsstat stays within the buffer", size);
		}
	}
}
/* END_STATFS */

/* START_PROC */
static void* sleeper(void* unused) {
	sleep(30);
	return unused;
}

/* a negative size is a very large one to XNU: the structure is written, nothing else */
static void negative_size_case(const char* what, int flavor, uint64_t arg, long exact) {
	int status = 0;
	pid_t pid;

	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		fresh();
		errno = 0;
		if (proc_pidinfo(getppid(), flavor, arg, area, -1) <= 0)
			_exit(2);
		_exit(intact(exact) ? 0 : 1);
	}
	waitpid(pid, &status, 0);
	errno = 0;
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0, what,
		WIFSIGNALED(status) ? -WTERMSIG(status) : WEXITSTATUS(status));
}

static void structure_case(const char* name, int flavor, uint64_t arg, long exact) {
	const long sizes[] = { 0, 4, 8, exact, exact + 64 };
	char what[96];

	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		long size = sizes[i];
		int rc;

		fresh();
		errno = 0;
		rc = proc_pidinfo(getpid(), flavor, arg, area, (int)size);
		snprintf(what, sizeof(what), "%s: bytes past the structure or the buffer", name);
		check(intact(size < exact ? 0 : exact), what, size);
		snprintf(what, sizeof(what), "%s: succeeds only with room for the structure", name);
		check(size < exact ? rc <= 0 : rc > 0, what, size);
	}
}

static void group_proc(void) {
	static const long list_sizes[] = { 0, 4, 7, 8, 12, 16, 4096 };
	uint64_t threads[16];
	pthread_t thread;
	int count;

	pthread_create(&thread, NULL, sleeper, NULL);

	for (size_t i = 0; i < sizeof(list_sizes) / sizeof(list_sizes[0]); i++) {
		long size = list_sizes[i];
		int rc;

		fresh();
		errno = 0;
		rc = proc_pidinfo(getpid(), PROC_PIDLISTTHREADS, 0, area, (int)size);
		check(intact(size < 8 ? 0 : size), "the thread list stays within the buffer", size);
		if (size < 8)
			check(rc <= 0 && errno == ENOMEM, "no room for one thread id is ENOMEM", size);
		else
			check(rc >= 8 && rc <= size && rc % 8 == 0, "the thread list", size);
	}

	count = proc_pidinfo(getpid(), PROC_PIDLISTTHREADS, 0, threads, sizeof(threads)) / 8;

	structure_case("short information", PROC_PIDT_SHORTBSDINFO, 0, sizeof(struct proc_bsdshortinfo));
	structure_case("task information", PROC_PIDTASKINFO, 0, sizeof(struct proc_taskinfo));
	structure_case("unique identifier", FLAVOR_UNIQIDENTIFIER, 0, UNIQIDENTIFIER_SIZE);
	if (count > 0)
		structure_case("thread information", PROC_PIDTHREADINFO, threads[0], sizeof(struct proc_threadinfo));

	negative_size_case("short information, size -1", PROC_PIDT_SHORTBSDINFO, 0, sizeof(struct proc_bsdshortinfo));
	negative_size_case("task information, size -1", PROC_PIDTASKINFO, 0, sizeof(struct proc_taskinfo));
	negative_size_case("unique identifier, size -1", FLAVOR_UNIQIDENTIFIER, 0, UNIQIDENTIFIER_SIZE);

	{
		const long sizes[] = { 0, 4, 8, MAXPATHLEN - 1, MAXPATHLEN, 4 * MAXPATHLEN, 4 * MAXPATHLEN + 1, -1 };
		for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
			long size = sizes[i];

			fresh();
			errno = 0;
			proc_pidinfo(getpid(), FLAVOR_PATHINFO, 0, area, (int)size);
			if (size < 0 || size > 4 * MAXPATHLEN)
				check(errno == EOVERFLOW && intact(0), "a path buffer past the maximum is EOVERFLOW", size);
			else if (size < MAXPATHLEN)
				check(errno == ENOMEM && intact(0), "a path buffer under MAXPATHLEN is ENOMEM", size);
			else
				check(errno == 0 && area[0] == '/' && intact(size), "the path of the executable", size);
		}
	}
}
/* END_PROC */

/* START_SYSCTL */
static void group_sysctl(void) {
	static const struct {
		const char* name;
		long size;
	} values[] = {
		{ "kern.argmax", 4 }, { "kern.maxproc", 4 }, { "kern.netboot", 4 }, { "kern.safeboot", 4 },
		{ "kern.usrstack", 4 }, { "kern.usrstack64", 8 }, { "kern.osrevision", 4 }, { "kern.hv_vmm_present", 4 },
	};
	char what[96];

	for (size_t v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
		const long exact = values[v].size;
		const long sizes[] = { 0, 1, exact - 1, exact, exact + 12 };
		size_t length = 0;

		snprintf(what, sizeof(what), "%s: the size is asked without a buffer", values[v].name);
		check(sysctlbyname(values[v].name, NULL, &length, NULL, 0) == 0 && length == (size_t)exact, what, exact);
		for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
			long size = sizes[i];
			int rc;

			length = size;
			fresh();
			errno = 0;
			rc = sysctlbyname(values[v].name, area, &length, NULL, 0);
			snprintf(what, sizeof(what), "%s: bytes past the value or the buffer", values[v].name);
			check(intact(size < exact ? size : exact), what, size);
			snprintf(what, sizeof(what), "%s: a short buffer is an error", values[v].name);
			if (size < exact)
				check(rc == -1 && (errno == EINVAL || errno == ENOMEM), what, size);
			else
				check(rc == 0 && length == (size_t)exact, values[v].name, size);
		}
	}
}
/* END_SYSCTL */

/* START_SMALL_CALLS */
static void group_small(void) {
	static const long sizes[] = { 0, 1, 2, 3, 4, 8, 16, 64 };
	char path[MAXPATHLEN];
	uint32_t path_size = sizeof(path);
	int listener = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in address;

	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		long size = sizes[i];
		int rc;

		fresh();
		errno = 0;
		rc = raw_csrctl(1 /* get the active configuration */, area, size);
		check(intact(size == 4 ? 4 : 0), "csrctl writes its four bytes or nothing", size);
		check(size == 4 ? rc == 0 : (rc == -1 && errno == EINVAL), "csrctl takes the size of its value only", size);

		fresh();
		rc = (int)readlink(LINK_PATH, (char*)area, size);
		check(rc <= size && intact(size), "readlink stays within the buffer", size);
	}
	errno = 0;
	check(raw_csrctl(99, area, 4) == -1 && errno == ENOSYS, "an unknown csrctl operation is ENOSYS", 4);

	memset(&address, 0, sizeof(address));
	address.sin_len = sizeof(address);
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	bind(listener, (struct sockaddr*)&address, sizeof(address));
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		long size = sizes[i];
		socklen_t length = (socklen_t)size;

		fresh();
		check(getsockname(listener, (struct sockaddr*)area, &length) == 0
			&& intact(size < (long)sizeof(address) ? size : (long)sizeof(address)), "getsockname stays within the buffer", size);
	}
	close(listener);

	/* getlogin without USER in the environment, with no room at all */
	if (_NSGetExecutablePath(path, &path_size) == 0) {
		int status = 0;
		pid_t pid;

		fflush(stdout);
		pid = fork();
		if (pid == 0) {
			char* arguments[] = { path, "getlogin", NULL };
			char* environment[] = { NULL };
			execve(path, arguments, environment);
			_exit(2);
		}
		waitpid(pid, &status, 0);
		errno = 0;
		if (WIFEXITED(status) && WEXITSTATUS(status) == 2)
			printf("%s: skipped: getlogin, the probe could not run itself\n", NAME);
		else
			check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "getlogin with length 0 writes nothing", 0);
	}
}
/* END_SMALL_CALLS */

/* START_SOCKOPT */
static void option_case(const char* name, int fd, int level, int option, long exact) {
	const long sizes[] = { 0, 4, 8, exact, exact + 16 };
	char what[96];

	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		long size = sizes[i];
		long given = size < exact ? size : exact;
		socklen_t length = (socklen_t)size;
		int rc;

		fresh();
		errno = 0;
		rc = getsockopt(fd, level, option, area, &length);
		snprintf(what, sizeof(what), "%s: bytes past the length", name);
		check(intact(given), what, size);
		snprintf(what, sizeof(what), "%s: the length is what was written", name);
		check(rc == 0 && length == (socklen_t)given, what, size);
	}
}

static void group_sockopt(void) {
	int tcp = socket(AF_INET, SOCK_STREAM, 0);
	int pair[2] = { -1, -1 };
	struct timeval timeout = { 3, 0 }, got;
	socklen_t length = sizeof(got);

	socketpair(AF_UNIX, SOCK_STREAM, 0, pair);
	setsockopt(tcp, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	option_case("SO_TYPE", tcp, SOL_SOCKET, SO_TYPE, sizeof(int));
	option_case("SO_ERROR", tcp, SOL_SOCKET, SO_ERROR, sizeof(int));
	option_case("SO_LINGER", tcp, SOL_SOCKET, SO_LINGER, sizeof(struct linger));
	option_case("SO_LINGER_SEC", tcp, SOL_SOCKET, SO_LINGER_SEC, sizeof(struct linger));
	option_case("SO_RCVTIMEO", tcp, SOL_SOCKET, SO_RCVTIMEO, sizeof(struct timeval));
	option_case("SO_SNDTIMEO", tcp, SOL_SOCKET, SO_SNDTIMEO, sizeof(struct timeval));
	option_case("LOCAL_PEERCRED", pair[0], 0 /* SOL_LOCAL */, LOCAL_PEERCRED, sizeof(struct xucred));
	option_case("LOCAL_PEERPID", pair[0], 0 /* SOL_LOCAL */, LOCAL_PEERPID, sizeof(pid_t));

	memset(&got, 0, sizeof(got));
	check(getsockopt(tcp, SOL_SOCKET, SO_RCVTIMEO, &got, &length) == 0 && got.tv_sec == 3 && got.tv_usec == 0,
		"SO_RCVTIMEO gives back the value set", length);

	close(tcp);
	close(pair[0]);
	close(pair[1]);
}
/* END_SOCKOPT */

/* START_PEERPID */
static void peerpid_case(const char* what, int fd, pid_t expected) {
	pid_t pid = -1;
	socklen_t length = sizeof(pid);
	int rc;

	errno = 0;
	rc = getsockopt(fd, 0 /* SOL_LOCAL */, LOCAL_PEERPID, &pid, &length);
	check(rc == 0 && length == sizeof(pid) && pid == expected, what, pid);
}

static void group_peerpid(void) {
	struct sockaddr_un address;
	int pair[2] = { -1, -1 };
	int go[2] = { -1, -1 };
	int listener, accepted = -1, status = 0;
	pid_t self = getpid(), child, pid = -1;
	socklen_t length = sizeof(pid);
	char byte;

	/* a connector that fails would leave accept() waiting */
	alarm(20);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
		check(0, "socketpair for LOCAL_PEERPID", 0);
		return;
	}
	peerpid_case("LOCAL_PEERPID of a socketpair", pair[0], self);
	peerpid_case("LOCAL_PEERPID of its other end", pair[1], self);
	close(pair[0]);
	close(pair[1]);

	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	strlcpy(address.sun_path, SOCKET_PATH, sizeof(address.sun_path));
	unlink(SOCKET_PATH);
	listener = socket(AF_UNIX, SOCK_STREAM, 0);
	if (bind(listener, (struct sockaddr*)&address, sizeof(address)) != 0 || listen(listener, 1) != 0 || pipe(go) != 0) {
		check(0, "listener for LOCAL_PEERPID", 0);
		return;
	}
	errno = 0;
	check(getsockopt(listener, 0 /* SOL_LOCAL */, LOCAL_PEERPID, &pid, &length) == -1 && errno == ENOTCONN,
		"LOCAL_PEERPID of a listening socket is ENOTCONN", 0);

	fflush(stdout);
	child = fork();
	if (child == 0) {
		int client = socket(AF_UNIX, SOCK_STREAM, 0);

		close(go[1]);
		length = sizeof(pid);
		if (connect(client, (struct sockaddr*)&address, sizeof(address)) != 0)
			_exit(1);
		if (getsockopt(client, 0 /* SOL_LOCAL */, LOCAL_PEERPID, &pid, &length) != 0 || pid != self)
			_exit(2);
		/* stays connected until the parent has asked */
		read(go[0], &byte, 1);
		_exit(0);
	}
	close(go[0]);
	if (child > 0)
		accepted = accept(listener, NULL, NULL);
	peerpid_case("LOCAL_PEERPID of an accepted connection", accepted, child);
	close(go[1]);
	check(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
		"LOCAL_PEERPID of the connecting side", WEXITSTATUS(status));
	close(accepted);
	close(listener);
	unlink(SOCKET_PATH);
}
/* END_PEERPID */

/* START_RECVMSG */
static void group_recvmsg(void) {
	/* room for two descriptors is CMSG_SPACE = 20 bytes */
	static const long sizes[] = { 0, 4, 8, 12, 16, 19, 20, 64 };

	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		long size = sizes[i];
		int pair[2], sent[2];
		char byte = 'x';
		struct iovec vector = { &byte, 1 };
		union {
			struct cmsghdr header;
			char space[CMSG_SPACE(sizeof(sent))];
		} control;
		struct msghdr message;
		ssize_t rc;

		if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) != 0 || pipe(sent) != 0) {
			check(0, "sockets for recvmsg", size);
			return;
		}
		memset(&message, 0, sizeof(message));
		message.msg_iov = &vector;
		message.msg_iovlen = 1;
		memset(&control, 0, sizeof(control));
		message.msg_control = control.space;
		message.msg_controllen = CMSG_LEN(sizeof(sent));
		control.header.cmsg_len = CMSG_LEN(sizeof(sent));
		control.header.cmsg_level = SOL_SOCKET;
		control.header.cmsg_type = SCM_RIGHTS;
		memcpy(CMSG_DATA(&control.header), sent, sizeof(sent));
		check(sendmsg(pair[0], &message, 0) == 1, "sendmsg of two descriptors", size);

		fresh();
		message.msg_control = area;
		message.msg_controllen = (socklen_t)size;
		message.msg_flags = 0;
		errno = 0;
		rc = recvmsg(pair[1], &message, MSG_DONTWAIT);
		check(intact(size), "recvmsg control data stays within the buffer", size);
		if (rc < 0) {
			/* the host refuses a buffer too small for the first message, XNU would truncate */
			check(size < 16 && errno == EMSGSIZE, "recvmsg", size);
		} else {
			check(rc == 1 && message.msg_controllen <= (socklen_t)size, "recvmsg control length", size);
			/* XNU copies the second descriptor in part, a layer that closes what does not fit stops after the first */
			if (size >= 16 && size < 20)
				check((message.msg_flags & MSG_CTRUNC) != 0 && message.msg_controllen >= 16,
					"control data cut short is marked", size);
			if (size >= 20) {
				struct cmsghdr* header = (struct cmsghdr*)area;
				int received[2] = { -1, -1 };

				memcpy(received, CMSG_DATA(header), sizeof(received));
				check(message.msg_controllen == 20 && header->cmsg_len == 20 && (message.msg_flags & MSG_CTRUNC) == 0
					&& fcntl(received[0], F_GETFD) >= 0 && fcntl(received[1], F_GETFD) >= 0,
					"two descriptors arrive", size);
				close(received[0]);
				close(received[1]);
			}
		}
		close(sent[0]);
		close(sent[1]);
		close(pair[0]);
		close(pair[1]);
	}
}
/* END_RECVMSG */

/* START_RECVMSG_OVERFLOW */
static int open_descriptors(void) {
	int count = 0;

	for (int fd = 0; fd < 256; fd++)
		count += fcntl(fd, F_GETFD) >= 0;
	return count;
}

static void group_recvmsg_overflow(void) {
	static const char* const names[3] = { DIR_PATH "/a", DIR_PATH "/b", DIR_PATH "/c" };
	int pair[2] = { -1, -1 };
	int sent[3], received = -1, before, after;
	char byte = 'x';
	struct iovec vector = { &byte, 1 };
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(sent))];
	} control;
	struct cmsghdr* header = (struct cmsghdr*)area;
	struct stat wanted, got;
	struct msghdr message;
	ssize_t rc;

	for (int i = 0; i < 3; i++)
		sent[i] = open(names[i], O_RDONLY);
	if (sent[0] < 0 || sent[1] < 0 || sent[2] < 0 || socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) != 0) {
		check(0, "three descriptors to send", 0);
		return;
	}
	memset(&message, 0, sizeof(message));
	message.msg_iov = &vector;
	message.msg_iovlen = 1;
	memset(&control, 0, sizeof(control));
	message.msg_control = control.space;
	message.msg_controllen = CMSG_LEN(sizeof(sent));
	control.header.cmsg_len = CMSG_LEN(sizeof(sent));
	control.header.cmsg_level = SOL_SOCKET;
	control.header.cmsg_type = SCM_RIGHTS;
	memcpy(CMSG_DATA(&control.header), sent, sizeof(sent));
	check(sendmsg(pair[0], &message, 0) == 1, "sendmsg of three descriptors", 0);

	/* room for one */
	fresh();
	message.msg_control = area;
	message.msg_controllen = CMSG_SPACE(sizeof(int));
	message.msg_flags = 0;
	before = open_descriptors();
	errno = 0;
	rc = recvmsg(pair[1], &message, MSG_DONTWAIT);
	after = open_descriptors();
	check(intact(CMSG_SPACE(sizeof(int))), "three descriptors: control data stays within the buffer", 0);
	check(rc == 1 && (message.msg_flags & MSG_CTRUNC) != 0, "three descriptors into room for one are marked cut", rc);
	check(message.msg_controllen == CMSG_SPACE(sizeof(int)) && header->cmsg_len >= CMSG_LEN(sizeof(int))
		&& header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS,
		"three descriptors into room for one: one is described", message.msg_controllen);
	if (message.msg_controllen >= CMSG_LEN(sizeof(int)))
		memcpy(&received, CMSG_DATA(header), sizeof(received));
	check(fstat(sent[0], &wanted) == 0 && fstat(received, &got) == 0 && got.st_ino == wanted.st_ino,
		"the descriptor that arrives is the first one sent", received);
	/* XNU installs all of them and leaves the cut ones open; this layer closes what it cuts off */
	check(after == before + 1, "the descriptors that did not fit are closed", after - before);

	close(received);
	for (int i = 0; i < 3; i++)
		close(sent[i]);
	close(pair[0]);
	close(pair[1]);
}
/* END_RECVMSG_OVERFLOW */

/* START_TTY */
static void group_tty(void) {
	int master = posix_openpt(O_RDWR | O_NOCTTY);
	int slave = -1;

	if (master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0)
		slave = open(ptsname(master), O_RDWR | O_NOCTTY);
	if (slave < 0) {
		printf("%s: skipped: TIOCIXON, no pseudo-terminal (errno %d)\n", NAME, errno);
		return;
	}
	check(ioctl(slave, TIOCIXON) == 0, "TIOCIXON returns 0", 0);
	check(ioctl(slave, TIOCIXOFF) == 0, "TIOCIXOFF returns 0", 0);
	close(slave);
	close(master);
}
/* END_TTY */

int main(int argc, char** argv) {
	static const char* const files[] = { "/a", "/b", "/c" };
	char path[sizeof(DIR_PATH) + 8];

	if (argc > 1 && strcmp(argv[1], "getlogin") == 0) {
		fresh();
		raw_getlogin((char*)area, 0);
		_exit(intact(0) ? 0 : 1);
	}

	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	mkdir(DIR_PATH, 0700);
	for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		snprintf(path, sizeof(path), "%s%s", DIR_PATH, files[i]);
		close(open(path, O_CREAT | O_WRONLY, 0600));
	}
	unlink(LINK_PATH);
	symlink(LINK_TARGET, LINK_PATH);

	run("attrlist", group_attrlist);
	run("getdirentries", group_dirent);
	run("statfs", group_statfs);
	run("proc_pidinfo", group_proc);
	run("sysctl", group_sysctl);
	run("small calls", group_small);
	run("getsockopt", group_sockopt);
	run("recvmsg", group_recvmsg);
	run("more descriptors than room", group_recvmsg_overflow);
	run("LOCAL_PEERPID", group_peerpid);
	run("terminal", group_tty);

	for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
		snprintf(path, sizeof(path), "%s%s", DIR_PATH, files[i]);
		unlink(path);
	}
	rmdir(DIR_PATH);
	unlink(LINK_PATH);

	if (failures) {
		printf("PROBE-FAIL %s: %d of %d checks\n", NAME, failures, checks);
		return 3;
	}
	printf("PROBE-OK %s: all checks\n", NAME);
	return 0;
}
