/* guarded-descriptor-probe.c - a guard on a descriptor is kept, changed and removed as XNU does it, and what it
 * forbids kills the process.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guarded-descriptor-probe.c
 * PURPOSE: change_fdguard_np and guarded_open_np, guarded_open_dprotected_np, guarded_kqueue_np, guarded_close_np and
 *   the guarded write calls (XNU bsd/kern/kern_guarded.c). fgetattrlist counts the entries of a guarded directory.
 *   A kqueue guarded after it was made is closed once in a child of fork.
 *   Chromium guards the descriptor of every UDP socket and checks the result. A guard is an identifier and a set of
 *   forbidden operations kept per descriptor; the caller's identifier is only read, here it is in read-only memory.
 *   Every case runs in a child of its own, so one that faults or is killed does not hide the others. A forbidden
 *   operation is a case that must end by SIGKILL, the EXC_GUARD of XNU. A posix_spawn file action that would break
 *   a guard fails the spawn and leaves the caller alive.
 *   The stderr of the cases goes to the guest file /tmp/guarded-descriptor.err: the EXC_GUARD lines of the victims
 *   belong there, not in the log of the run.
 * INTERFACE: no arguments. One line per case, then one verdict line, exit 0 or 3:
 *   PROBE-OK guarded-descriptor: all cases
 *   PROBE-FAIL guarded-descriptor: <n> of <m> cases: <case>: <what happened>; ...
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/event.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "guarded-descriptor"
#define ERR_FILE "/tmp/guarded-descriptor.err"
#define DATA_FILE "/tmp/guarded-descriptor.data"
#define DIR_NAME "/tmp/guarded-descriptor.dir"
#define CASE_SECONDS 30
#define SURVIVED 20 /* a victim that did what it must not be able to do */

/* <sys/guarded.h> and two values of <sys/fcntl.h> are not public */
typedef uint64_t guardid_t;
#define GUARD_CLOSE      (1u << 0)
#define GUARD_DUP        (1u << 1)
#define GUARD_SOCKET_IPC (1u << 2)
#define GUARD_FILEPORT   (1u << 3)
#define GUARD_WRITE      (1u << 4)
#define PROBE_FD_CLOFORK 2

extern int guarded_open_np(const char* path, const guardid_t* guard, unsigned int guardflags, int flags, ...);
extern int guarded_close_np(int fd, const guardid_t* guard);
extern int guarded_open_dprotected_np(const char* path, const guardid_t* guard, unsigned int guardflags, int flags,
	int dpclass, int dpflags, ...);
extern ssize_t guarded_write_np(int fd, const guardid_t* guard, const void* buffer, size_t length);
extern ssize_t guarded_pwrite_np(int fd, const guardid_t* guard, const void* buffer, size_t length, off_t offset);
extern ssize_t guarded_writev_np(int fd, const guardid_t* guard, const struct iovec* vector, int count);
extern int guarded_kqueue_np(const guardid_t* guard, unsigned int guardflags);
extern int change_fdguard_np(int fd, const guardid_t* guard, unsigned int guardflags, const guardid_t* nguard,
	unsigned int nguardflags, int* fdflagsp);
extern int fileport_makeport(int fd, unsigned int* port);
extern int pthread_fchdir_np(int fd);
extern char** environ;

/* read-only memory: a call that writes an identifier faults */
static const guardid_t kGuard = 0x1122334455667788ull;
static const guardid_t kOther = 0x0102030405060708ull;
static const guardid_t kZero = 0;

static int report_fd = -1;

/* START_REPORTING */
static void say(const char* format, ...) __attribute__((format(printf, 1, 2)));

/* one write per line: children share the descriptor, and the launcher reads the log while it grows */
static void say(const char* format, ...) {
	char line[1600];
	va_list arguments;
	int n;

	va_start(arguments, format);
	n = vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (n >= (int)sizeof(line)) {
		n = (int)sizeof(line) - 1;
		line[n - 1] = '\n';
	}
	(void)!write(STDOUT_FILENO, line, (size_t)n);
}

static void fail(const char* format, ...) __attribute__((format(printf, 1, 2), noreturn));

/* in a case or its child: say what went wrong to the parent and leave */
static void fail(const char* format, ...) {
	char text[256];
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);
	(void)!write(report_fd, text, strlen(text));
	_exit(1);
}

#define CHECK(condition) do { \
		if (!(condition)) fail("line %d: %s (errno %d)", __LINE__, #condition, errno); \
	} while (0)

#define CHECK_ERRNO(call, wanted) do { \
		errno = 0; \
		long result_ = (long)(call); \
		if (result_ != -1 || errno != (wanted)) \
			fail("line %d: gave %ld errno %d, wanted " #wanted, __LINE__, result_, errno); \
	} while (0)

static const char* describe(int status) {
	static char text[64];

	if (WIFSIGNALED(status)) {
		snprintf(text, sizeof(text), "ended by signal %d", WTERMSIG(status));
	} else {
		snprintf(text, sizeof(text), "exited %d", WEXITSTATUS(status));
	}
	return text;
}
/* END_REPORTING */

/* START_HELPERS */
static int udp_socket(void) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);

	CHECK(fd >= 0);
	return fd;
}

static int guarded_udp(unsigned int flags) {
	int fd = udp_socket();

	CHECK(change_fdguard_np(fd, NULL, 0, &kGuard, flags, NULL) == 0);
	return fd;
}

static int guarded_file(unsigned int flags) {
	int fd = guarded_open_np(DATA_FILE, &kGuard, flags, O_CREAT | O_RDWR | O_TRUNC | O_CLOEXEC, 0644);

	CHECK(fd >= 0);
	return fd;
}

static void bind_loopback(int fd, struct sockaddr_in* address) {
	socklen_t length = sizeof(*address);
	struct timeval limit = { 3, 0 };

	memset(address, 0, sizeof(*address));
	address->sin_len = sizeof(*address);
	address->sin_family = AF_INET;
	address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	CHECK(bind(fd, (struct sockaddr*)address, sizeof(*address)) == 0);
	CHECK(getsockname(fd, (struct sockaddr*)address, &length) == 0);
	CHECK(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) == 0);
}

static void send_ping(int fd, const struct sockaddr_in* address) {
	CHECK(sendto(fd, "ping", 4, 0, (const struct sockaddr*)address, sizeof(*address)) == 4);
}

static void receive_ping(int fd) {
	char data[8];

	CHECK(recv(fd, data, sizeof(data), 0) == 4 && memcmp(data, "ping", 4) == 0);
}

static int send_descriptor(int channel, int fd) {
	char byte = 'x';
	struct iovec data = { &byte, 1 };
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct msghdr message;

	memset(&message, 0, sizeof(message));
	memset(&control, 0, sizeof(control));
	message.msg_iov = &data;
	message.msg_iovlen = 1;
	message.msg_control = control.space;
	message.msg_controllen = sizeof(control.space);
	control.header.cmsg_level = SOL_SOCKET;
	control.header.cmsg_type = SCM_RIGHTS;
	control.header.cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(&control.header), &fd, sizeof(fd));
	return sendmsg(channel, &message, 0) == 1 ? 0 : -1;
}

static int receive_descriptor(int channel) {
	char byte;
	struct iovec data = { &byte, 1 };
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct msghdr message;
	int fd = -1;

	memset(&message, 0, sizeof(message));
	message.msg_iov = &data;
	message.msg_iovlen = 1;
	message.msg_control = control.space;
	message.msg_controllen = sizeof(control.space);
	if (recvmsg(channel, &message, 0) != 1 || message.msg_controllen < CMSG_LEN(sizeof(int))) {
		return -1;
	}
	memcpy(&fd, CMSG_DATA(&control.header), sizeof(fd));
	return fd;
}

/* the number of entries of a directory, or -1; one call for each open, counting moves the position */
static long entry_count(int fd) {
	struct attrlist wanted;
	struct {
		uint32_t length;
		uint32_t count;
	} reply;

	memset(&wanted, 0, sizeof(wanted));
	wanted.bitmapcount = ATTR_BIT_MAP_COUNT;
	wanted.dirattr = ATTR_DIR_ENTRYCOUNT;
	if (fgetattrlist(fd, &wanted, &reply, sizeof(reply), 0) != 0) {
		return -1;
	}
	return (long)reply.count;
}
/* END_HELPERS */

/* START_ALLOWED_CASES */
/* what Chromium does with a socket */
static void c_udp(void) {
	struct sockaddr_in address;
	int s = udp_socket();

	CHECK(change_fdguard_np(s, NULL, 0, &kGuard, GUARD_CLOSE | GUARD_DUP, NULL) == 0);
	CHECK((fcntl(s, F_GETFD) & FD_CLOEXEC) != 0);
	bind_loopback(s, &address);
	send_ping(s, &address);
	receive_ping(s);
	CHECK(fcntl(s, F_SETFD, FD_CLOEXEC) == 0);
	CHECK(fcntl(s, F_SETFL, O_NONBLOCK) == 0);
	CHECK_ERRNO(guarded_close_np(s, &kOther), EPERM);
	CHECK(guarded_close_np(s, &kGuard) == 0);
	CHECK_ERRNO(fcntl(s, F_GETFD), EBADF);
}

/* kqueue watches a guarded socket, which duplicates no descriptor of the guest as far as a guard goes */
static void c_udp_kqueue(void) {
	int kq = kqueue();

	CHECK(kq >= 0);
	for (int round = 0; round < 3; ++round) {
		struct sockaddr_in address;
		struct kevent change[2], event;
		struct timespec limit = { 3, 0 };
		int s = guarded_udp(GUARD_CLOSE | GUARD_DUP);
		int readable = 0;

		bind_loopback(s, &address);
		EV_SET(&change[0], s, EVFILT_READ, EV_ADD, 0, 0, NULL);
		EV_SET(&change[1], s, EVFILT_WRITE, EV_ADD, 0, 0, NULL);
		CHECK(kevent(kq, change, 2, NULL, 0, NULL) == 0);
		send_ping(s, &address);
		EV_SET(&change[1], s, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
		CHECK(kevent(kq, &change[1], 1, NULL, 0, NULL) == 0);
		for (int i = 0; i < 10 && !readable; ++i) {
			CHECK(kevent(kq, NULL, 0, &event, 1, &limit) == 1);
			readable = event.filter == EVFILT_READ && event.ident == (uintptr_t)s;
		}
		CHECK(readable);
		receive_ping(s);
		CHECK(guarded_close_np(s, &kGuard) == 0);
	}
	CHECK(close(kq) == 0);
}

/* the transitions of change_fdguard_np and what each of them refuses */
static void c_change(void) {
	int s = udp_socket();
	int flags = 0;

	CHECK_ERRNO(change_fdguard_np(-1, NULL, 0, &kGuard, GUARD_CLOSE | GUARD_DUP, NULL), EBADF);
	CHECK_ERRNO(change_fdguard_np(s, &kGuard, GUARD_DUP, NULL, 0, NULL), EINVAL);
	CHECK_ERRNO(change_fdguard_np(s, NULL, GUARD_DUP, &kGuard, GUARD_DUP, NULL), EINVAL);
	CHECK_ERRNO(change_fdguard_np(s, NULL, 0, &kGuard, GUARD_CLOSE, NULL), EINVAL);
	CHECK_ERRNO(change_fdguard_np(s, NULL, 0, &kGuard, GUARD_DUP | 0x40, NULL), EINVAL);
	CHECK_ERRNO(change_fdguard_np(s, NULL, 0, &kZero, GUARD_DUP, NULL), EINVAL);
	CHECK_ERRNO(guarded_close_np(s, &kGuard), EINVAL);
	CHECK_ERRNO(guarded_close_np(-1, &kGuard), EBADF);

	CHECK(change_fdguard_np(s, NULL, 0, &kGuard, GUARD_CLOSE | GUARD_DUP, &flags) == 0);
	CHECK(flags == 0);

	CHECK_ERRNO(change_fdguard_np(s, NULL, 0, &kOther, GUARD_DUP, NULL), EINVAL);
	CHECK_ERRNO(change_fdguard_np(s, &kGuard, 0, &kOther, GUARD_DUP, NULL), EINVAL);
	CHECK_ERRNO(change_fdguard_np(s, &kZero, GUARD_CLOSE | GUARD_DUP, &kOther, GUARD_DUP, NULL), EPERM);
	CHECK_ERRNO(change_fdguard_np(s, &kOther, GUARD_CLOSE | GUARD_DUP, &kOther, GUARD_DUP, NULL), EPERM);
	CHECK_ERRNO(change_fdguard_np(s, &kGuard, GUARD_DUP, &kOther, GUARD_DUP, NULL), EPERM);
	CHECK_ERRNO(change_fdguard_np(s, &kOther, GUARD_CLOSE | GUARD_DUP, NULL, 0, NULL), EPERM);
	CHECK_ERRNO(change_fdguard_np(s, &kGuard, GUARD_CLOSE | GUARD_DUP, NULL, GUARD_DUP, NULL), EINVAL);

	CHECK(change_fdguard_np(s, &kGuard, GUARD_CLOSE | GUARD_DUP, &kOther,
		GUARD_CLOSE | GUARD_DUP | GUARD_WRITE, NULL) == 0);
	CHECK_ERRNO(guarded_close_np(s, &kGuard), EPERM);

	/* removal: the old descriptor flags come out, the given ones go in */
	flags = 0;
	CHECK(change_fdguard_np(s, &kOther, GUARD_CLOSE | GUARD_DUP | GUARD_WRITE, NULL, 0, &flags) == 0);
	CHECK(flags == (FD_CLOEXEC | PROBE_FD_CLOFORK));
	CHECK(fcntl(s, F_GETFD) == 0);
	CHECK(dup(s) >= 0);
	CHECK(close(s) == 0);

	s = guarded_udp(GUARD_DUP);
	flags = FD_CLOEXEC;
	CHECK(change_fdguard_np(s, &kGuard, GUARD_DUP, NULL, 0, &flags) == 0);
	CHECK(flags == FD_CLOEXEC);
	CHECK(fcntl(s, F_GETFD) == FD_CLOEXEC);
	CHECK(close(s) == 0);
}

/* no guard stays behind for the next owner of a descriptor number */
static void c_reuse(void) {
	int s, n, t, f;

	s = guarded_udp(GUARD_DUP);
	CHECK(close(s) == 0);
	n = udp_socket();
	CHECK(n == s);
	CHECK((t = dup(n)) >= 0);
	CHECK(close(t) == 0);
	CHECK(change_fdguard_np(n, NULL, 0, &kOther, GUARD_CLOSE | GUARD_DUP, NULL) == 0);
	CHECK(guarded_close_np(n, &kOther) == 0);
	s = udp_socket();
	CHECK(s == n);
	CHECK((t = dup(s)) >= 0);
	CHECK(close(t) == 0);
	CHECK(close(s) == 0);

	/* without GUARD_CLOSE dup2 may replace the descriptor, and the guard goes with it */
	t = guarded_udp(GUARD_DUP);
	f = udp_socket();
	CHECK(dup2(f, t) == t);
	CHECK(dup(t) >= 0);
	CHECK(close(t) == 0);
}

static void c_open(void) {
	char data[4];
	int fd, plain;

	unlink(DATA_FILE);
	CHECK_ERRNO(guarded_open_np(DATA_FILE, &kGuard, GUARD_DUP, O_CREAT | O_RDWR, 0644), EINVAL);
	CHECK_ERRNO(guarded_open_np(DATA_FILE, &kGuard, GUARD_CLOSE, O_CREAT | O_RDWR | O_CLOEXEC, 0644), EINVAL);
	CHECK_ERRNO(guarded_open_np(DATA_FILE, &kZero, GUARD_DUP, O_CREAT | O_RDWR | O_CLOEXEC, 0644), EINVAL);
	CHECK(access(DATA_FILE, F_OK) == -1); /* refused before anything was created */

	fd = guarded_file(GUARD_CLOSE | GUARD_DUP);
	CHECK((fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
	CHECK(write(fd, "data", 4) == 4);
	CHECK(lseek(fd, 0, SEEK_SET) == 0);
	CHECK(read(fd, data, sizeof(data)) == 4 && memcmp(data, "data", 4) == 0);
	CHECK_ERRNO(guarded_close_np(fd, &kOther), EPERM);
	CHECK(guarded_close_np(fd, &kGuard) == 0);
	CHECK_ERRNO(guarded_close_np(fd, &kGuard), EBADF);

	plain = open(DATA_FILE, O_RDWR);
	CHECK(plain == fd);
	CHECK(dup(plain) >= 0);
	CHECK(close(plain) == 0);
	CHECK(unlink(DATA_FILE) == 0);
}

static void c_kqueue(void) {
	struct kevent change, event;
	struct timespec limit = { 3, 0 };
	int pipes[2];
	int kq;

	CHECK_ERRNO(guarded_kqueue_np(&kGuard, GUARD_CLOSE), EINVAL);
	kq = guarded_kqueue_np(&kGuard, GUARD_CLOSE | GUARD_DUP);
	CHECK(kq >= 0);
	CHECK((fcntl(kq, F_GETFD) & FD_CLOEXEC) != 0);
	CHECK(pipe(pipes) == 0);
	EV_SET(&change, pipes[0], EVFILT_READ, EV_ADD, 0, 0, NULL);
	CHECK(kevent(kq, &change, 1, NULL, 0, NULL) == 0);
	CHECK(write(pipes[1], "x", 1) == 1);
	CHECK(kevent(kq, NULL, 0, &event, 1, &limit) == 1);
	CHECK_ERRNO(guarded_close_np(kq, &kOther), EPERM);
	CHECK(guarded_close_np(kq, &kGuard) == 0);
	CHECK_ERRNO(fcntl(kq, F_GETFD), EBADF);
}

/* what a guard does not name stays possible */
static void c_not_named(void) {
	int channel[2];
	int s, received, t;

	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, channel) == 0);
	s = guarded_udp(GUARD_DUP);
	CHECK(send_descriptor(channel[0], s) == 0);
	received = receive_descriptor(channel[1]);
	CHECK(received >= 0 && received != s);
	CHECK((t = dup(received)) >= 0); /* the copy has no guard */
}

/* XNU gives a child of fork no descriptor under GUARD_CLOSE; other guards go to the child with the descriptor */
static void c_fork(void) {
	int inherited = guarded_udp(GUARD_DUP);
	int closing = guarded_udp(GUARD_CLOSE | GUARD_DUP);
	int reached[2];
	int status;
	char byte;
	pid_t pid;

	CHECK(pipe(reached) == 0);
	pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		int n, t;

		CHECK_ERRNO(fcntl(closing, F_GETFD), EBADF);
		CHECK(fcntl(inherited, F_GETFD) != -1);
		/* the number of the closed one is free and has no guard */
		do {
			n = udp_socket();
		} while (n < closing);
		CHECK(n == closing);
		CHECK((t = dup(n)) >= 0);
		CHECK(change_fdguard_np(inherited, &kGuard, GUARD_DUP, &kOther, GUARD_DUP, NULL) == 0);
		CHECK(write(reached[1], "r", 1) == 1);
		(void)dup(inherited);
		_exit(SURVIVED);
	}
	CHECK(close(reached[1]) == 0);
	CHECK(waitpid(pid, &status, 0) == pid);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 1) {
		_exit(1); /* the child said why */
	}
	if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL || read(reached[0], &byte, 1) != 1) {
		fail("the child %s", describe(status));
	}
	CHECK(guarded_close_np(closing, &kGuard) == 0);
	CHECK(guarded_close_np(inherited, &kGuard) == 0);
}

static void* churn(void* argument) {
	guardid_t base = (guardid_t)(uintptr_t)argument << 32;

	for (unsigned int i = 1; i <= 100; ++i) {
		guardid_t mine = base | i, wrong = base | 0x80000000u | i;
		int s = udp_socket();
		int p;

		CHECK(change_fdguard_np(s, NULL, 0, &mine, GUARD_CLOSE | GUARD_DUP, NULL) == 0);
		CHECK_ERRNO(change_fdguard_np(s, &wrong, GUARD_CLOSE | GUARD_DUP, NULL, 0, NULL), EPERM);
		CHECK_ERRNO(guarded_close_np(s, &wrong), EPERM);
		CHECK(guarded_close_np(s, &mine) == 0);
		/* the number may come to another thread at once: an unguarded descriptor closes */
		p = udp_socket();
		CHECK(close(p) == 0);
	}
	return NULL;
}

static void c_threads(void) {
	pthread_t threads[4];

	for (int i = 0; i < 4; ++i) {
		CHECK(pthread_create(&threads[i], NULL, churn, (void*)(uintptr_t)(i + 1)) == 0);
	}
	for (int i = 0; i < 4; ++i) {
		CHECK(pthread_join(threads[i], NULL) == 0);
	}
}

/* more guards than a small table would hold */
static void c_many(void) {
	static int fds[1500];
	struct rlimit limit;
	int count;

	if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur < 4096) {
		limit.rlim_cur = limit.rlim_max < 4096 ? limit.rlim_max : 4096;
		(void)setrlimit(RLIMIT_NOFILE, &limit);
	}
	for (count = 0; count < 1500; ++count) {
		fds[count] = open("/dev/null", O_RDONLY);
		if (fds[count] < 0) {
			break;
		}
		CHECK(change_fdguard_np(fds[count], NULL, 0, &kGuard, GUARD_CLOSE | GUARD_DUP, NULL) == 0);
	}
	CHECK(count >= 100);
	for (int i = 0; i < count; ++i) {
		CHECK(guarded_close_np(fds[i], &kGuard) == 0);
	}
}

/* posix_spawn with one file action; -1 when the action could not be added */
static int spawn_with(const char* self, int action, int fd) {
	posix_spawn_file_actions_t actions;
	char* arguments[] = { (char*)self, "--quit", NULL };
	int status, result = 0;
	pid_t pid;

	CHECK(posix_spawn_file_actions_init(&actions) == 0);
	if (action == 'c') {
		result = posix_spawn_file_actions_addclose(&actions, fd);
	} else if (action == 'i') {
		result = posix_spawn_file_actions_addinherit_np(&actions, fd);
	} else if (action == 'd') {
		result = posix_spawn_file_actions_adddup2(&actions, fd, 60);
	}
	CHECK(result == 0);
	result = posix_spawn(&pid, self, &actions, NULL, arguments, environ);
	posix_spawn_file_actions_destroy(&actions);
	if (result == 0) {
		CHECK(waitpid(pid, &status, 0) == pid);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}
	return result;
}

static void c_spawn(void) {
	char self[1024];
	uint32_t size = sizeof(self);
	int closing = guarded_udp(GUARD_CLOSE | GUARD_DUP);
	int plain = guarded_udp(GUARD_DUP);

	CHECK(_NSGetExecutablePath(self, &size) == 0);
	CHECK(spawn_with(self, 0, -1) == 0);
	/* the child has no descriptor under GUARD_CLOSE, as after fork */
	CHECK(spawn_with(self, 'c', closing) == EBADF);
	CHECK(spawn_with(self, 'i', plain) == EPERM);
	CHECK(spawn_with(self, 'd', plain) == EPERM);
	CHECK(guarded_close_np(closing, &kGuard) == 0);
	CHECK(guarded_close_np(plain, &kGuard) == 0);
}

/* the directory of a thread is taken without a duplicate the guard could refuse */
static void c_fchdir(void) {
	int d = guarded_open_np("/tmp", &kGuard, GUARD_DUP, O_RDONLY | O_CLOEXEC);

	CHECK(d >= 0);
	CHECK(pthread_fchdir_np(d) == 0);
	CHECK(pthread_fchdir_np(-1) == 0);
	CHECK(guarded_close_np(d, &kGuard) == 0);
}

static void c_guarded_write(void) {
	struct iovec two[2] = { { "cd", 2 }, { "ef", 2 } };
	struct stat status;
	char data[8];
	int fd, plain;

	/* the identifier allows the writes that GUARD_WRITE forbids to everyone else */
	fd = guarded_file(GUARD_DUP | GUARD_WRITE);
	CHECK(guarded_write_np(fd, &kGuard, "ab", 2) == 2);
	CHECK(guarded_writev_np(fd, &kGuard, two, 2) == 4);
	CHECK(guarded_pwrite_np(fd, &kGuard, "XY", 2, 1) == 2);
	CHECK(pread(fd, data, sizeof(data), 0) == 6 && memcmp(data, "aXYdef", 6) == 0);
	CHECK_ERRNO(guarded_write_np(fd, &kOther, "no", 2), EPERM);
	CHECK_ERRNO(guarded_pwrite_np(fd, &kOther, "no", 2, 0), EPERM);
	CHECK_ERRNO(guarded_writev_np(fd, &kOther, two, 2), EPERM);
	CHECK_ERRNO(guarded_writev_np(fd, &kGuard, two, 0), EINVAL);
	CHECK(guarded_close_np(fd, &kGuard) == 0);
	CHECK_ERRNO(guarded_write_np(fd, &kGuard, "no", 2), EBADF);

	plain = open(DATA_FILE, O_RDWR);
	CHECK(plain >= 0);
	CHECK_ERRNO(guarded_write_np(plain, &kGuard, "no", 2), EINVAL);
	CHECK(close(plain) == 0);
	CHECK(unlink(DATA_FILE) == 0);

	/* the mode is the seventh argument of the call */
	umask(0);
	fd = guarded_open_dprotected_np(DATA_FILE, &kGuard, GUARD_DUP, O_CREAT | O_RDWR | O_CLOEXEC, 0, 0, 0640);
	CHECK(fd >= 0);
	CHECK(fstat(fd, &status) == 0 && (status.st_mode & 0777) == 0640);
	CHECK_ERRNO(guarded_open_dprotected_np(DATA_FILE, &kGuard, GUARD_DUP, O_RDWR | O_CLOEXEC, 0, 1), EINVAL);
	CHECK(guarded_close_np(fd, &kGuard) == 0);
	CHECK(unlink(DATA_FILE) == 0);
}

/* the count goes through a duplicate the guest never sees; the guest's own dup stays forbidden */
static void c_entry_count(void) {
	static const char* const files[3] = { DIR_NAME "/a", DIR_NAME "/b", DIR_NAME "/c" };
	long plain_count, count;
	int plain, guarded, status;
	pid_t pid;

	(void)mkdir(DIR_NAME, 0755);
	for (int i = 0; i < 3; ++i) {
		int fd = open(files[i], O_WRONLY | O_CREAT, 0644);

		CHECK(fd >= 0 && close(fd) == 0);
	}

	plain = open(DIR_NAME, O_RDONLY);
	CHECK(plain >= 0);
	plain_count = entry_count(plain);
	/* XNU leaves "." and ".." out, the emulation counts them */
	CHECK(plain_count == 3 || plain_count == 5);
	CHECK(close(plain) == 0);

	guarded = guarded_open_np(DIR_NAME, &kGuard, GUARD_DUP, O_RDONLY | O_CLOEXEC);
	CHECK(guarded >= 0);
	count = entry_count(guarded);
	CHECK(count == plain_count);

	pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		/* a guarded descriptor is closed on fork, so the child opens its own */
		guarded = guarded_open_np(DIR_NAME, &kGuard, GUARD_DUP, O_RDONLY | O_CLOEXEC);
		CHECK(guarded >= 0);
		(void)dup(guarded);
		_exit(SURVIVED);
	}
	CHECK(waitpid(pid, &status, 0) == pid);
	if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
		fail("dup of the guarded directory: the child %s", describe(status));
	}

	CHECK(guarded_close_np(guarded, &kGuard) == 0);
	for (int i = 0; i < 3; ++i) {
		CHECK(unlink(files[i]) == 0);
	}
	CHECK(rmdir(DIR_NAME) == 0);
}

static int opened_in_child[4];

static void open_in_child(void) {
	for (int i = 0; i < 4; ++i) {
		opened_in_child[i] = open("/dev/null", O_RDONLY);
	}
}

/* libkqueue closes its descriptors after the atfork handlers of the program: a kqueue the guard table had closed
 * before them is closed again, when its number already belongs to a file of a handler */
static void c_kqueue_fork(void) {
	int kq = kqueue();
	int status;
	pid_t pid;

	CHECK(kq >= 0);
	CHECK(change_fdguard_np(kq, NULL, 0, &kGuard, GUARD_CLOSE | GUARD_DUP, NULL) == 0);
	CHECK(pthread_atfork(NULL, NULL, open_in_child) == 0);
	pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		for (int i = 0; i < 4; ++i) {
			CHECK(opened_in_child[i] >= 0);
			CHECK(fcntl(opened_in_child[i], F_GETFD) != -1);
		}
		_exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 1) {
		_exit(1); /* the child said why */
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fail("the child %s", describe(status));
	}
	CHECK(guarded_close_np(kq, &kGuard) == 0);
}

static int waited_kqueue;

static void* wait_on_kqueue(void* unused) {
	struct timespec limit = { 3, 0 };
	struct kevent event;

	(void)unused;
	(void)kevent(waited_kqueue, NULL, 0, &event, 1, &limit);
	return NULL;
}

/* a kevent() of another thread holds its kqueue when the process forks. The child has neither the thread nor the
 * descriptor and must not take the next file of that number for the kqueue. Two waiters: with one, releasing the stale
 * kqueue closes the file anyway */
static void c_kqueue_fork_busy(void) {
	pthread_t waiters[2];
	int status;
	pid_t pid;

	waited_kqueue = kqueue();
	CHECK(waited_kqueue >= 0);
	for (int i = 0; i < 2; ++i) {
		CHECK(pthread_create(&waiters[i], NULL, wait_on_kqueue, NULL) == 0);
	}
	usleep(500000);
	pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		int fd;

		do {
			fd = open("/dev/null", O_RDONLY);
			CHECK(fd >= 0);
		} while (fd < waited_kqueue);
		CHECK(fd == waited_kqueue);
		CHECK(close(fd) == 0);
		CHECK_ERRNO(fcntl(fd, F_GETFD), EBADF);
		_exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid);
	if (WIFEXITED(status) && WEXITSTATUS(status) == 1) {
		_exit(1); /* the child said why */
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fail("the child %s", describe(status));
	}
	for (int i = 0; i < 2; ++i) {
		CHECK(pthread_join(waiters[i], NULL) == 0);
	}
	CHECK(close(waited_kqueue) == 0);
}
/* END_ALLOWED_CASES */

/* START_FORBIDDEN_CASES */
static void v_close(void) {
	(void)close(guarded_udp(GUARD_CLOSE | GUARD_DUP));
}

static void v_dup(void) {
	(void)dup(guarded_udp(GUARD_DUP));
}

static void v_dupfd(void) {
	(void)fcntl(guarded_udp(GUARD_DUP), F_DUPFD, 0);
}

static void v_dupfd_cloexec(void) {
	(void)fcntl(guarded_udp(GUARD_DUP), F_DUPFD_CLOEXEC, 0);
}

static void v_dup2_from(void) {
	(void)dup2(guarded_udp(GUARD_DUP), 100);
}

static void v_dup2_onto(void) {
	int guarded = guarded_udp(GUARD_CLOSE | GUARD_DUP);

	(void)dup2(udp_socket(), guarded);
}

static void v_setfd(void) {
	(void)fcntl(guarded_udp(GUARD_DUP), F_SETFD, 0);
}

static void v_write(void) {
	(void)!write(guarded_file(GUARD_DUP | GUARD_WRITE), "x", 1);
}

static void v_pwrite(void) {
	(void)!pwrite(guarded_file(GUARD_DUP | GUARD_WRITE), "x", 1, 0);
}

static void v_writev(void) {
	struct iovec data = { "x", 1 };

	(void)!writev(guarded_file(GUARD_DUP | GUARD_WRITE), &data, 1);
}

static void v_rights(void) {
	int channel[2];

	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, channel) == 0);
	(void)send_descriptor(channel[0], guarded_udp(GUARD_DUP | GUARD_SOCKET_IPC));
}

static void v_fileport(void) {
	unsigned int port = 0;

	(void)fileport_makeport(guarded_udp(GUARD_DUP | GUARD_FILEPORT), &port);
}
/* END_FORBIDDEN_CASES */

static const struct probe_case {
	const char* name;
	void (*run)(void);
	int dies; /* it must end by SIGKILL */
} cases[] = {
	{ "udp", c_udp, 0 },
	{ "udp-kqueue", c_udp_kqueue, 0 },
	{ "change", c_change, 0 },
	{ "reuse", c_reuse, 0 },
	{ "open", c_open, 0 },
	{ "kqueue", c_kqueue, 0 },
	{ "not-named", c_not_named, 0 },
	{ "fork", c_fork, 0 },
	{ "threads", c_threads, 0 },
	{ "many", c_many, 0 },
	{ "spawn", c_spawn, 0 },
	{ "fchdir", c_fchdir, 0 },
	{ "guarded-write", c_guarded_write, 0 },
	{ "entry-count", c_entry_count, 0 },
	{ "kqueue-fork", c_kqueue_fork, 0 },
	{ "kqueue-fork-busy", c_kqueue_fork_busy, 0 },
	{ "close", v_close, 1 },
	{ "dup", v_dup, 1 },
	{ "dupfd", v_dupfd, 1 },
	{ "dupfd-cloexec", v_dupfd_cloexec, 1 },
	{ "dup2-from", v_dup2_from, 1 },
	{ "dup2-onto", v_dup2_onto, 1 },
	{ "setfd", v_setfd, 1 },
	{ "write", v_write, 1 },
	{ "pwrite", v_pwrite, 1 },
	{ "writev", v_writev, 1 },
	{ "scm-rights", v_rights, 1 },
	{ "fileport", v_fileport, 1 },
};

/* START_RUN_CASE */
/* 1 when the case did what it must, else what happened in problem */
static int run_case(const struct probe_case* c, char* problem, size_t size) {
	int report[2];
	int status, ok;
	char text[256];
	ssize_t length, total = 0;
	pid_t pid;

	if (pipe(report) != 0 || (pid = fork()) < 0) {
		snprintf(problem, size, "could not start (errno %d)", errno);
		return 0;
	}
	if (pid == 0) {
		int errors = open(ERR_FILE, O_WRONLY | O_CREAT | O_APPEND, 0644);

		close(report[0]);
		report_fd = report[1];
		if (errors < 0 || dup2(errors, STDERR_FILENO) < 0) {
			fail("no file for stderr (errno %d)", errno);
		}
		close(errors);
		alarm(CASE_SECONDS);
		c->run();
		_exit(c->dies ? SURVIVED : 0);
	}
	close(report[1]);
	while (total < (ssize_t)sizeof(text) - 1) {
		length = read(report[0], text + total, sizeof(text) - 1 - (size_t)total);
		if (length == 0 || (length < 0 && errno != EINTR)) {
			break;
		}
		if (length > 0) {
			total += length;
		}
	}
	text[total] = '\0';
	close(report[0]);
	if (waitpid(pid, &status, 0) != pid) {
		snprintf(problem, size, "no status (errno %d)", errno);
		return 0;
	}
	if (c->dies) {
		ok = WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL && total == 0;
	} else {
		ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
	}
	if (ok) {
		return 1;
	}
	if (total != 0) {
		snprintf(problem, size, "%s", text);
	} else if (c->dies && WIFEXITED(status) && WEXITSTATUS(status) == SURVIVED) {
		snprintf(problem, size, "allowed");
	} else {
		snprintf(problem, size, "%s", describe(status));
	}
	return 0;
}
/* END_RUN_CASE */

int main(int argc, char** argv) {
	static char failed[1400];
	size_t total = sizeof(cases) / sizeof(cases[0]), bad = 0;

	if (argc > 1 && strcmp(argv[1], "--quit") == 0) {
		return 0; /* the child of the spawn case */
	}
	unlink(ERR_FILE);
	for (size_t i = 0; i < total; ++i) {
		char problem[300];

		if (run_case(&cases[i], problem, sizeof(problem))) {
			say("case %s: ok\n", cases[i].name);
		} else {
			size_t used = strlen(failed);

			say("case %s: %s\n", cases[i].name, problem);
			snprintf(failed + used, sizeof(failed) - used, "%s%s: %s", used != 0 ? "; " : "", cases[i].name, problem);
			++bad;
		}
	}
	if (bad == 0) {
		say("PROBE-OK " NAME ": all cases\n");
		return 0;
	}
	say("PROBE-FAIL " NAME ": %zu of %zu cases: %s\n", bad, total, failed);
	return 3;
}
