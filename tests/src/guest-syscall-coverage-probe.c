/* guest-syscall-coverage-probe.c - calls that sleep last as long as asked and are interrupted by signals, and the
 * other calls the loader must dispatch do their work.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-syscall-coverage-probe.c
 * PURPOSE: the guest library issues Linux system call numbers and the loader dispatches them one by one. A number it
 *   does not know returns ENOSYS: a sleep ends at once, a wait turns into a busy loop. Each check below goes through
 *   one macOS API that ends in such a number.
 * INTERFACE: no arguments. Prints "ok <check>" or "FAIL <check> ..." per check and one verdict line, exit 0 or 3:
 *   PROBE-OK guest-syscall-coverage-probe checks=<N> skipped=<N>
 *   PROBE-FAIL guest-syscall-coverage-probe failed=<N>/<N> skipped=<N>: <check> ...
 * END_AI_HEADER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <sys/types.h>
#include <sys/param.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/uio.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/xattr.h>
#include <netinet/in.h>
#include <mach/mach.h>
#include <mach/mach_time.h>

#define NAME "guest-syscall-coverage-probe"
/* a timer may be late by any amount on a loaded machine, it must not be early */
#define EARLY_MS 2.0
#define LATE_MS 3000.0

extern kern_return_t thread_switch(mach_port_name_t, int, mach_msg_timeout_t);

static int total, failed, skipped;
static char failed_names[600];
static volatile sig_atomic_t got;

/* START_PROBE_REPORT */
static void check(const char* name, int ok, const char* format, ...) {
	int saved = errno;
	va_list args;

	++total;
	if (ok) {
		printf("ok %s\n", name);
		return;
	}
	++failed;
	strlcat(failed_names, " ", sizeof(failed_names));
	strlcat(failed_names, name, sizeof(failed_names));
	printf("FAIL %s errno=%d ", name, saved);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

static double now_ms(void) {
	static mach_timebase_info_data_t base;
	if (base.denom == 0) {
		mach_timebase_info(&base);
	}
	return (double)mach_absolute_time() * base.numer / base.denom / 1e6;
}

static int slept(double start, double asked_ms) {
	double took = now_ms() - start;
	return took >= asked_ms - EARLY_MS && took < asked_ms + LATE_MS;
}
/* END_PROBE_REPORT */

static void on_signal(int number) {
	(void)number;
	++got;
}

static void catch_signal(int number) {
	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_signal; /* no SA_RESTART: the interrupted call must report EINTR */
	sigaction(number, &action, NULL);
}

/* a child that sends `number` to this process after first_us, and once more a second later, so that a call which
 * missed the first signal does not sleep for ever */
static pid_t signal_later(int number, useconds_t first_us) {
	pid_t parent = getpid(), child;

	got = 0;
	child = fork();
	if (child == 0) {
		usleep(first_us);
		kill(parent, number);
		usleep(1000000);
		kill(parent, number);
		_exit(0);
	}
	return child;
}

static void reap(pid_t child) {
	if (child > 0) {
		kill(child, SIGKILL);
		while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
		}
	}
}

/* START_PROBE_SLEEPS */
static void select_checks(void) {
	struct timeval wait;
	fd_set set;
	double start;
	int ends[2], r;
	pid_t child;

	wait.tv_sec = 0;
	wait.tv_usec = 300000;
	start = now_ms();
	r = select(0, NULL, NULL, NULL, &wait);
	check("select_sleep", r == 0 && slept(start, 300), "r=%d ms=%.1f", r, now_ms() - start);

	if (pipe(ends) != 0) {
		check("select_pipe", 0, "pipe");
		return;
	}
	FD_ZERO(&set);
	FD_SET(ends[0], &set);
	wait.tv_sec = 0;
	wait.tv_usec = 200000;
	start = now_ms();
	r = select(ends[0] + 1, &set, NULL, NULL, &wait);
	check("select_idle", r == 0 && !FD_ISSET(ends[0], &set) && slept(start, 200), "r=%d ms=%.1f", r, now_ms() - start);

	write(ends[1], "x", 1);
	FD_ZERO(&set);
	FD_SET(ends[0], &set);
	wait.tv_sec = 5;
	wait.tv_usec = 0;
	start = now_ms();
	r = select(ends[0] + 1, &set, NULL, NULL, &wait);
	check("select_ready", r == 1 && FD_ISSET(ends[0], &set) && now_ms() - start < 1000, "r=%d ms=%.1f", r,
	    now_ms() - start);
	close(ends[0]);
	close(ends[1]);

	catch_signal(SIGUSR1);
	child = signal_later(SIGUSR1, 100000);
	wait.tv_sec = 5;
	wait.tv_usec = 0;
	start = now_ms();
	errno = 0;
	r = select(0, NULL, NULL, NULL, &wait);
	check("select_eintr", r == -1 && errno == EINTR && got > 0 && now_ms() - start < 3000, "r=%d got=%d ms=%.1f", r,
	    (int)got, now_ms() - start);
	reap(child);
}

static void pselect_checks(void) {
	struct timespec wait = { 0, 200000000 };
	sigset_t blocked, none;
	fd_set set;
	double start;
	int ends[2], r;
	pid_t child;

	start = now_ms();
	r = pselect(0, NULL, NULL, NULL, &wait, NULL);
	check("pselect_sleep", r == 0 && slept(start, 200), "r=%d ms=%.1f", r, now_ms() - start);

	if (pipe(ends) == 0) {
		write(ends[1], "x", 1);
		FD_ZERO(&set);
		FD_SET(ends[0], &set);
		r = pselect(ends[0] + 1, &set, NULL, NULL, &wait, NULL);
		check("pselect_ready", r == 1 && FD_ISSET(ends[0], &set), "r=%d", r);
		close(ends[0]);
		close(ends[1]);
	}

	catch_signal(SIGUSR1);
	sigemptyset(&blocked);
	sigaddset(&blocked, SIGUSR1);
	sigemptyset(&none);

	/* the signal comes while the mask of the call holds it back: the call sleeps to its end, then it is delivered */
	child = signal_later(SIGUSR1, 100000);
	wait.tv_nsec = 500000000;
	start = now_ms();
	errno = 0;
	r = pselect(0, NULL, NULL, NULL, &wait, &blocked);
	check("pselect_mask", r == 0 && slept(start, 500) && got > 0, "r=%d got=%d ms=%.1f", r, (int)got,
	    now_ms() - start);
	reap(child);

	child = signal_later(SIGUSR1, 100000);
	wait.tv_sec = 5;
	wait.tv_nsec = 0;
	start = now_ms();
	errno = 0;
	r = pselect(0, NULL, NULL, NULL, &wait, &none);
	check("pselect_eintr", r == -1 && errno == EINTR && got > 0 && now_ms() - start < 3000, "r=%d got=%d ms=%.1f", r,
	    (int)got, now_ms() - start);
	reap(child);
}

static void timer_checks(void) {
	struct timespec wait = { 0, 300000000 };
	struct itimerval timer, left;
	struct timeval limit = { 5, 0 };
	mach_timebase_info_data_t base;
	uint64_t ticks;
	double start;
	kern_return_t kr;
	int r, i;
	pid_t child;

	start = now_ms();
	r = nanosleep(&wait, NULL);
	check("nanosleep", r == 0 && slept(start, 300), "r=%d ms=%.1f", r, now_ms() - start);
	start = now_ms();
	r = usleep(200000);
	check("usleep", r == 0 && slept(start, 200), "r=%d ms=%.1f", r, now_ms() - start);

	/* every call backs off for a millisecond in the guest library */
	start = now_ms();
	for (i = 0; i < 100; ++i) {
		thread_switch(MACH_PORT_NULL, 0 /* SWITCH_OPTION_NONE */, 0);
	}
	check("thread_switch", now_ms() - start >= 90, "ms=%.1f for 100 calls", now_ms() - start);

	mach_timebase_info(&base);
	ticks = (uint64_t)300000000 * base.denom / base.numer;
	start = now_ms();
	kr = mach_wait_until(mach_absolute_time() + ticks);
	check("wait_until", kr == KERN_SUCCESS && slept(start, 300), "kr=%d ms=%.1f", (int)kr, now_ms() - start);

	catch_signal(SIGUSR1);
	child = signal_later(SIGUSR1, 100000);
	start = now_ms();
	kr = mach_wait_until(mach_absolute_time() + ticks);
	check("wait_until_signalled", kr == KERN_SUCCESS && slept(start, 300) && got > 0, "kr=%d got=%d ms=%.1f", (int)kr,
	    (int)got, now_ms() - start);
	reap(child);

	catch_signal(SIGALRM);
	got = 0;
	memset(&timer, 0, sizeof(timer));
	timer.it_value.tv_usec = 200000;
	start = now_ms();
	r = setitimer(ITIMER_REAL, &timer, NULL);
	memset(&left, 0, sizeof(left));
	if (r == 0) {
		r = getitimer(ITIMER_REAL, &left);
	}
	errno = 0;
	i = select(0, NULL, NULL, NULL, &limit);
	check("itimer", r == 0 && left.it_value.tv_usec > 0 && i == -1 && errno == EINTR && got == 1 && slept(start, 200),
	    "set=%d left_us=%d select=%d got=%d ms=%.1f", r, (int)left.it_value.tv_usec, i, (int)got, now_ms() - start);
}

static void signal_wait_checks(void) {
	sigset_t none, wanted;
	double start;
	int r, number = 0;
	pid_t child;

	catch_signal(SIGUSR1);
	sigemptyset(&none);
	child = signal_later(SIGUSR1, 100000);
	start = now_ms();
	errno = 0;
	r = sigsuspend(&none);
	check("sigsuspend", r == -1 && errno == EINTR && got > 0 && now_ms() - start >= 50, "r=%d got=%d ms=%.1f", r,
	    (int)got, now_ms() - start);
	reap(child);

	catch_signal(SIGUSR2); /* in case the signal is not taken by sigwait */
	sigemptyset(&wanted);
	sigaddset(&wanted, SIGUSR2);
	child = signal_later(SIGUSR2, 100000);
	start = now_ms();
	r = sigwait(&wanted, &number);
	check("sigwait", r == 0 && number == SIGUSR2 && now_ms() - start >= 50, "r=%d number=%d ms=%.1f", r, number,
	    now_ms() - start);
	reap(child);
}
/* END_PROBE_SLEEPS */

/* START_PROBE_CALLS */
static void process_checks(void) {
	siginfo_t info;
	struct rusage usage;
	pid_t child;
	int r, status = 0, value;

	child = fork();
	if (child == 0) {
		_exit(7);
	}
	memset(&info, 0, sizeof(info));
	r = waitid(P_PID, (id_t)child, &info, WEXITED);
	check("waitid_exit", r == 0 && info.si_pid == child && info.si_code == CLD_EXITED && info.si_status == 7,
	    "r=%d pid=%d code=%d status=%d", r, (int)info.si_pid, info.si_code, info.si_status);

	child = fork();
	if (child == 0) {
		signal(SIGUSR1, SIG_DFL);
		kill(getpid(), SIGUSR1);
		_exit(8);
	}
	memset(&info, 0, sizeof(info));
	r = waitid(P_PID, (id_t)child, &info, WEXITED);
	check("waitid_signal", r == 0 && info.si_code == CLD_KILLED && info.si_status == SIGUSR1, "r=%d code=%d status=%d",
	    r, info.si_code, info.si_status);

	child = fork();
	if (child == 0) {
		if (setpgid(0, 0) != 0) {
			_exit(1);
		}
		_exit(getpgrp() == getpid() && getpgid(0) == getpid() ? 0 : 2);
	}
	while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
	}
	check("process_group", WIFEXITED(status) && WEXITSTATUS(status) == 0 && getpgid(0) == getpgrp() && getsid(0) > 0,
	    "status=0x%x pgrp=%d pgid=%d sid=%d", status, (int)getpgrp(), (int)getpgid(0), (int)getsid(0));

	r = setpriority(PRIO_PROCESS, 0, 5);
	errno = 0;
	value = getpriority(PRIO_PROCESS, 0);
	check("priority", r == 0 && value == 5 && errno == 0, "set=%d get=%d", r, value);

	r = getrusage(RUSAGE_SELF, &usage);
	check("rusage", r == 0, "r=%d", r);
}

static void io_checks(void) {
	struct iovec out[2], in[1];
	struct sockaddr_in name, peer;
	socklen_t length;
	char text[8];
	int ends[2], server, client, accepted = -1, r;
	ssize_t sent, got_bytes;
	pid_t child;

	if (pipe(ends) == 0) {
		out[0].iov_base = (void*)"ab";
		out[0].iov_len = 2;
		out[1].iov_base = (void*)"cd";
		out[1].iov_len = 2;
		sent = writev(ends[1], out, 2);
		memset(text, 0, sizeof(text));
		in[0].iov_base = text;
		in[0].iov_len = sizeof(text) - 1;
		got_bytes = readv(ends[0], in, 1);
		check("readv_writev", sent == 4 && got_bytes == 4 && strcmp(text, "abcd") == 0, "sent=%d got=%d", (int)sent,
		    (int)got_bytes);
		close(ends[0]);
		close(ends[1]);
	}

	/* the flags differ between the two systems: read as another one, MSG_DONTWAIT blocks until the signal */
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends) == 0) {
		catch_signal(SIGUSR1);
		child = signal_later(SIGUSR1, 300000);
		errno = 0;
		got_bytes = recv(ends[0], text, sizeof(text), MSG_DONTWAIT);
		check("recv_dontwait", got_bytes == -1 && errno == EAGAIN && got == 0, "got=%d", (int)got_bytes);
		reap(child);
		write(ends[1], "xy", 2);
		got_bytes = recv(ends[0], text, 1, MSG_PEEK);
		sent = recv(ends[0], text, 2, MSG_WAITALL);
		check("recv_peek_waitall", got_bytes == 1 && sent == 2 && text[0] == 'x' && text[1] == 'y', "peek=%d all=%d",
		    (int)got_bytes, (int)sent);
		close(ends[0]);
		close(ends[1]);
	}

	server = socket(AF_INET, SOCK_STREAM, 0);
	client = socket(AF_INET, SOCK_STREAM, 0);
	memset(&name, 0, sizeof(name));
	name.sin_len = sizeof(name);
	name.sin_family = AF_INET;
	name.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	r = bind(server, (struct sockaddr*)&name, sizeof(name));
	length = sizeof(name);
	memset(&name, 0, sizeof(name));
	if (r == 0) {
		r = getsockname(server, (struct sockaddr*)&name, &length);
	}
	check("getsockname", r == 0 && name.sin_family == AF_INET && name.sin_port != 0
	        && name.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "r=%d family=%d port=%d length=%d", r,
	    name.sin_family, ntohs(name.sin_port), (int)length);
	if (r == 0 && listen(server, 1) == 0 && connect(client, (struct sockaddr*)&name, sizeof(name)) == 0) {
		accepted = accept(server, NULL, NULL);
		length = sizeof(peer);
		memset(&peer, 0, sizeof(peer));
		r = getpeername(client, (struct sockaddr*)&peer, &length);
		check("getpeername", r == 0 && peer.sin_family == AF_INET && peer.sin_port == name.sin_port,
		    "r=%d family=%d port=%d", r, peer.sin_family, ntohs(peer.sin_port));
	} else {
		check("getpeername", 0, "no connection");
	}
	close(accepted);
	close(client);
	close(server);
}

static int same_file(const struct stat* one, const char* path) {
	struct stat other;

	return stat(path, &other) == 0 && other.st_dev == one->st_dev && other.st_ino == one->st_ino;
}

/* F_GETPATH of a file that nobody has looked up since it was made. */
static int new_file_has_path(int fd, char* text) {
	struct stat file;

	memset(text, 0, MAXPATHLEN);
	return fd >= 0 && fcntl(fd, F_GETPATH, text) == 0 && fstat(fd, &file) == 0 && same_file(&file, text);
}

/* Relative paths. The guest library makes each of them absolute itself, from the working directory or from the
 * directory behind the descriptor, and tells the program their names the same way (F_GETPATH, getcwd). */
static void relative_path_checks(const char* dir, int fd) {
	char text[MAXPATHLEN], made[MAXPATHLEN];
	const char* leaf = strrchr(dir, '/') + 1;
	struct stat file, folder;
	int back, by_dir, d, r, a, b, c;

	back = open(".", O_RDONLY);
	r = chdir(dir);
	a = access("file", F_OK);
	memset(text, 0, sizeof(text));
	c = stat(".", &folder) == 0 && getcwd(text, sizeof(text)) != NULL && strstr(text, leaf) != NULL
	    && same_file(&folder, text);
	check("getcwd", c, "path=%s", text);
	b = fchdir(back);
	check("chdir", r == 0 && a == 0 && b == 0 && access("file", F_OK) == -1, "chdir=%d access=%d fchdir=%d", r, a, b);
	close(back);

	memset(text, 0, sizeof(text));
	r = fcntl(fd, F_GETPATH, text);
	check("getpath", r == 0 && fstat(fd, &file) == 0 && strstr(text, leaf) != NULL && same_file(&file, text),
	    "r=%d path=%s", r, text);

	d = open(dir, O_RDONLY | O_DIRECTORY);
	snprintf(made, sizeof(made), "%s/made", dir);
	c = open(made, O_CREAT | O_EXCL | O_RDWR, 0600);
	check("getpath_new", new_file_has_path(c, text), "open=%d errno=%d path=%s", c, errno, text);
	close(c);
	unlink(made);
	c = openat(d, "made", O_CREAT | O_EXCL | O_RDWR, 0600);
	check("getpath_new_openat", new_file_has_path(c, text), "open=%d errno=%d path=%s", c, errno, text);
	close(c);
	unlink(made);

	by_dir = openat(d, "file", O_RDONLY);
	r = by_dir >= 0 && fstat(by_dir, &folder) == 0 && folder.st_ino == file.st_ino;
	a = faccessat(d, "file", F_OK, 0);
	b = faccessat(d, "absent", F_OK, 0);
	check("openat", r && a == 0 && b == -1 && errno == ENOENT, "open=%d access=%d absent=%d", by_dir, a, b);
	if (by_dir >= 0)
		close(by_dir);
	close(d);
	errno = 0;
	r = openat(d, "file", O_RDONLY);
	check("openat_closed", r == -1 && errno == EBADF, "r=%d", r);
}

static void file_checks(void) {
	char dir[] = "/tmp/syscall-probe.XXXXXX";
	char path[128], other[128], fifo[128], text[64];
	struct timeval times[2];
	struct stat state;
	ssize_t length;
	mode_t previous;
	int fd, r, a, b, c;

	if (mkdtemp(dir) == NULL) {
		check("file_setup", 0, "mkdtemp");
		return;
	}
	snprintf(path, sizeof(path), "%s/file", dir);
	snprintf(other, sizeof(other), "%s/link", dir);
	snprintf(fifo, sizeof(fifo), "%s/fifo", dir);
	previous = umask(022);
	fd = open(path, O_RDWR | O_CREAT, 0600);

	r = truncate(path, 100);
	check("truncate", r == 0 && stat(path, &state) == 0 && state.st_size == 100, "r=%d", r);
	r = chmod(path, 0640);
	a = stat(path, &state) == 0 && (state.st_mode & 0777) == 0640;
	b = fchmod(fd, 0600);
	c = stat(path, &state) == 0 && (state.st_mode & 0777) == 0600;
	check("chmod", r == 0 && a && b == 0 && c, "chmod=%d fchmod=%d mode=%o", r, b, (int)state.st_mode);
	r = chown(path, getuid(), getgid());
	a = fchown(fd, getuid(), getgid());
	check("chown", r == 0 && a == 0, "chown=%d fchown=%d", r, a);
	r = link(path, other);
	check("link", r == 0 && stat(path, &state) == 0 && state.st_nlink == 2, "r=%d", r);
	r = mkfifo(fifo, 0600);
	check("mkfifo", r == 0 && stat(fifo, &state) == 0 && S_ISFIFO(state.st_mode), "r=%d", r);
	a = umask(previous);
	check("umask", a == 022, "umask=%o", a);

	/* half a second in both: a microsecond count taken for nanoseconds shows */
	times[0].tv_sec = 1000000000;
	times[0].tv_usec = 500000;
	times[1] = times[0];
	r = utimes(path, times);
	check("utimes", r == 0 && stat(path, &state) == 0 && state.st_mtimespec.tv_sec == 1000000000
	        && state.st_mtimespec.tv_nsec == 500000000, "r=%d mtime=%ld.%09ld", r, (long)state.st_mtimespec.tv_sec,
	    state.st_mtimespec.tv_nsec);
	times[1].tv_sec = 1100000000;
	r = futimes(fd, times);
	check("futimes", r == 0 && stat(path, &state) == 0 && state.st_mtimespec.tv_sec == 1100000000
	        && state.st_mtimespec.tv_nsec == 500000000, "r=%d mtime=%ld.%09ld", r, (long)state.st_mtimespec.tv_sec,
	    state.st_mtimespec.tv_nsec);

	errno = 0;
	r = fsetxattr(fd, "probe", "value", 5, 0, 0);
	if (r != 0 && errno == ENOTSUP) {
		++skipped;
		printf("skip xattr: the file system of /tmp has no extended attributes\n");
	} else {
		memset(text, 0, sizeof(text));
		length = fgetxattr(fd, "probe", text, sizeof(text) - 1, 0, 0);
		check("xattr_get", r == 0 && length == 5 && strcmp(text, "value") == 0, "set=%d length=%d", r, (int)length);
		memset(text, 0, sizeof(text));
		length = flistxattr(fd, text, sizeof(text), 0);
		check("xattr_list", length == 6 && strcmp(text, "probe") == 0, "length=%d", (int)length);
		r = fremovexattr(fd, "probe", 0);
		check("xattr_remove", r == 0 && flistxattr(fd, text, sizeof(text), 0) == 0, "r=%d", r);
		/* the same by path, where each wrapper expands the guest path itself */
		r = setxattr(path, "probe", "value", 5, 0, 0);
		length = listxattr(path, text, sizeof(text), 0);
		a = removexattr(path, "probe", 0);
		check("xattr_path", r == 0 && length == 6 && a == 0 && listxattr(path, text, sizeof(text), 0) == 0,
		    "set=%d length=%d remove=%d", r, (int)length, a);

		/* removing an attribute that is not there answers ENOATTR (93), not Linux ENODATA (61) */
		errno = 0;
		r = removexattr(path, "absent", 0);
		check("xattr_remove_missing_path", r == -1 && errno == ENOATTR, "r=%d errno=%d", r, errno);
		errno = 0;
		r = fremovexattr(fd, "absent", 0);
		check("xattr_remove_missing_fd", r == -1 && errno == ENOATTR, "r=%d errno=%d", r, errno);

		r = setxattr(path, "gone", "value", 5, 0, 0);
		errno = 0;
		a = removexattr(path, "gone", 0);
		errno = 0;
		b = removexattr(path, "gone", 0);
		check("xattr_remove_twice_path", r == 0 && a == 0 && b == -1 && errno == ENOATTR,
		    "set=%d first=%d second=%d errno=%d", r, a, b, errno);
		r = setxattr(path, "gone", "value", 5, 0, 0);
		errno = 0;
		a = fremovexattr(fd, "gone", 0);
		errno = 0;
		b = fremovexattr(fd, "gone", 0);
		check("xattr_remove_twice_fd", r == 0 && a == 0 && b == -1 && errno == ENOATTR,
		    "set=%d first=%d second=%d errno=%d", r, a, b, errno);

		errno = 0;
		r = setxattr(path, "gone", "value", 5, 0, XATTR_REPLACE);
		check("xattr_replace_missing_path", r == -1 && errno == ENOATTR, "r=%d errno=%d", r, errno);
		errno = 0;
		r = fsetxattr(fd, "gone", "value", 5, 0, XATTR_REPLACE);
		check("xattr_replace_missing_fd", r == -1 && errno == ENOATTR, "r=%d errno=%d", r, errno);
	}

	relative_path_checks(dir, fd);

	close(fd);
	unlink(path);
	unlink(other);
	unlink(fifo);
	rmdir(dir);
}

static void memory_checks(void) {
	size_t page = (size_t)getpagesize();
	char* memory = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	char resident = 0;
	int r;

	if (memory == MAP_FAILED) {
		check("memory_setup", 0, "mmap");
		return;
	}
	memory[0] = 1;
	r = madvise(memory, page, MADV_WILLNEED);
	check("madvise", r == 0, "r=%d", r);
	r = mincore(memory, page, &resident);
	check("mincore", r == 0 && (resident & 1), "r=%d resident=%d", r, resident);
	r = mlock(memory, page);
	check("mlock", r == 0 && munlock(memory, page) == 0, "r=%d", r);
	munmap(memory, page);
}
/* END_PROBE_CALLS */

/* START_PROBE_SOCKETS */
/* Addresses as they cross the boundary: every call that takes or returns one, without connect where possible. */

/* 1 when something arrives within a second: a datagram that was never sent must not hang the probe */
static int readable(int fd) {
	struct timeval limit = { 1, 0 };
	fd_set set;

	FD_ZERO(&set);
	FD_SET(fd, &set);
	return select(fd + 1, &set, NULL, NULL, &limit) == 1;
}

/* a socket bound to the loopback address of `family`, its address with the port it got in *name */
static int loopback_socket(int family, int type, struct sockaddr_storage* name, socklen_t* length) {
	int fd = socket(family, type, 0);

	memset(name, 0, sizeof(*name));
	if (family == AF_INET) {
		struct sockaddr_in* in = (struct sockaddr_in*)name;

		in->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		*length = sizeof(*in);
	} else {
		struct sockaddr_in6* in6 = (struct sockaddr_in6*)name;

		in6->sin6_addr = in6addr_loopback;
		*length = sizeof(*in6);
	}
	name->ss_len = *length;
	name->ss_family = family;
	if (fd >= 0) {
		bind(fd, (struct sockaddr*)name, *length);
		getsockname(fd, (struct sockaddr*)name, length);
	}
	return fd;
}

static int unix_socket(int type, const char* path, struct sockaddr_un* name) {
	int fd = socket(AF_UNIX, type, 0);

	memset(name, 0, sizeof(*name));
	name->sun_family = AF_UNIX;
	strlcpy(name->sun_path, path, sizeof(name->sun_path));
	name->sun_len = SUN_LEN(name);
	if (fd >= 0) {
		bind(fd, (struct sockaddr*)name, SUN_LEN(name));
	}
	return fd;
}

/* the address the system wrote is the one `want` names, in Darwin's layout */
static int same_address(const struct sockaddr_storage* found, socklen_t length, const struct sockaddr_storage* want) {
	if (found->ss_family != want->ss_family) {
		return 0;
	}
	if (want->ss_family == AF_INET) {
		const struct sockaddr_in* a = (const struct sockaddr_in*)found;
		const struct sockaddr_in* b = (const struct sockaddr_in*)want;

		return length == sizeof(*a) && a->sin_len == sizeof(*a) && a->sin_port == b->sin_port && a->sin_port != 0
		    && a->sin_addr.s_addr == b->sin_addr.s_addr;
	}
	if (want->ss_family == AF_INET6) {
		const struct sockaddr_in6* a = (const struct sockaddr_in6*)found;
		const struct sockaddr_in6* b = (const struct sockaddr_in6*)want;

		return length == sizeof(*a) && a->sin6_len == sizeof(*a) && a->sin6_port == b->sin6_port && a->sin6_port != 0
		    && memcmp(&a->sin6_addr, &b->sin6_addr, sizeof(a->sin6_addr)) == 0;
	}
	return strncmp(((const struct sockaddr_un*)found)->sun_path, ((const struct sockaddr_un*)want)->sun_path,
	    sizeof(((const struct sockaddr_un*)want)->sun_path)) == 0;
}

static void accept_check(const char* name, int family) {
	struct sockaddr_storage at, from, peer;
	socklen_t at_length, from_length, peer_length = sizeof(peer);
	int server = loopback_socket(family, SOCK_STREAM, &at, &at_length);
	int client = socket(family, SOCK_STREAM, 0);
	int accepted = -1;

	memset(&peer, 0, sizeof(peer));
	memset(&from, 0, sizeof(from));
	from_length = sizeof(from);
	if (listen(server, 1) == 0 && connect(client, (struct sockaddr*)&at, at_length) == 0 && readable(server)
	    && getsockname(client, (struct sockaddr*)&from, &from_length) == 0) {
		accepted = accept(server, (struct sockaddr*)&peer, &peer_length);
	}
	check(name, accepted >= 0 && same_address(&peer, peer_length, &from), "accepted=%d family=%d length=%d", accepted,
	    peer.ss_family, (int)peer_length);
	close(accepted);
	close(client);
	close(server);
}

/* one datagram each way of sending, and the sender's address each way of receiving; no socket is connected */
static void datagram_check(const char* kind, int receiver, int sender, const struct sockaddr_storage* to,
    socklen_t to_length, const struct sockaddr_storage* sender_name) {
	struct sockaddr_storage from;
	socklen_t from_length;
	struct msghdr message;
	struct iovec part;
	char name[64], text[8];
	ssize_t sent, taken;
	int use_message;

	for (use_message = 0; use_message < 2; use_message++) {
		memset(&message, 0, sizeof(message));
		part.iov_base = "ping";
		part.iov_len = 4;
		message.msg_name = (void*)to;
		message.msg_namelen = to_length;
		message.msg_iov = &part;
		message.msg_iovlen = 1;
		errno = 0;
		sent = use_message ? sendmsg(sender, &message, 0)
		                   : sendto(sender, "ping", 4, 0, (const struct sockaddr*)to, to_length);
		snprintf(name, sizeof(name), "%s_%s", kind, use_message ? "sendmsg" : "sendto");
		check(name, sent == 4, "sent=%d", (int)sent);

		memset(&from, 0, sizeof(from));
		memset(text, 0, sizeof(text));
		from_length = sizeof(from);
		taken = -1;
		if (sent == 4 && readable(receiver)) {
			if (use_message) {
				part.iov_base = text;
				part.iov_len = sizeof(text);
				message.msg_name = &from;
				message.msg_namelen = sizeof(from);
				taken = recvmsg(receiver, &message, 0);
				from_length = message.msg_namelen;
			} else {
				taken = recvfrom(receiver, text, sizeof(text), 0, (struct sockaddr*)&from, &from_length);
			}
		}
		snprintf(name, sizeof(name), "%s_%s_sender", kind, use_message ? "recvmsg" : "recvfrom");
		check(name, taken == 4 && memcmp(text, "ping", 4) == 0 && same_address(&from, from_length, sender_name),
		    "taken=%d family=%d length=%d", (int)taken, from.ss_family, (int)from_length);
	}
}

static void internet_datagrams(const char* kind, int family) {
	struct sockaddr_storage to, from;
	socklen_t to_length, from_length;
	int receiver = loopback_socket(family, SOCK_DGRAM, &to, &to_length);
	int sender = loopback_socket(family, SOCK_DGRAM, &from, &from_length);

	datagram_check(kind, receiver, sender, &to, to_length, &from);
	close(receiver);
	close(sender);
}

/* an address longer than the buffer: cut to it, the length says how long it is */
static void short_buffer_check(void) {
	struct sockaddr_storage to;
	socklen_t to_length, length = 4;
	int receiver = loopback_socket(AF_INET, SOCK_DGRAM, &to, &to_length);
	int sender = socket(AF_INET, SOCK_DGRAM, 0);
	unsigned char room[32];
	ssize_t taken = -1;
	char text[8];
	int i, untouched = 1;

	memset(room, 0xaa, sizeof(room));
	if (sendto(sender, "x", 1, 0, (struct sockaddr*)&to, to_length) == 1 && readable(receiver)) {
		taken = recvfrom(receiver, text, sizeof(text), 0, (struct sockaddr*)room, &length);
	}
	for (i = 4; i < (int)sizeof(room); i++) {
		untouched &= room[i] == 0xaa;
	}
	check("short_address_buffer", taken == 1 && length == sizeof(struct sockaddr_in)
	        && room[0] == sizeof(struct sockaddr_in) && room[1] == AF_INET && untouched,
	    "taken=%d length=%d bytes=%02x %02x untouched=%d", (int)taken, (int)length, room[0], room[1], untouched);
	close(receiver);
	close(sender);
}

static void unix_addresses(void) {
	char dir[] = "/tmp/socket-probe.XXXXXX";
	char first[64], second[64], third[64];
	struct sockaddr_un receiver_name, sender_name, listener_name, peer;
	struct sockaddr_storage to, from;
	socklen_t length = sizeof(peer);
	int receiver, sender, server, client, accepted = -1;

	if (mkdtemp(dir) == NULL) {
		check("unix_setup", 0, "mkdtemp");
		return;
	}
	snprintf(first, sizeof(first), "%s/r", dir);
	snprintf(second, sizeof(second), "%s/s", dir);
	snprintf(third, sizeof(third), "%s/l", dir);

	receiver = unix_socket(SOCK_DGRAM, first, &receiver_name);
	sender = unix_socket(SOCK_DGRAM, second, &sender_name);
	memset(&to, 0, sizeof(to));
	memcpy(&to, &receiver_name, sizeof(receiver_name));
	memset(&from, 0, sizeof(from));
	memcpy(&from, &sender_name, sizeof(sender_name));
	datagram_check("unixdg", receiver, sender, &to, SUN_LEN(&receiver_name), &from);

	server = unix_socket(SOCK_STREAM, third, &listener_name);
	client = socket(AF_UNIX, SOCK_STREAM, 0);
	memset(&peer, 0, sizeof(peer));
	if (listen(server, 1) == 0 && connect(client, (struct sockaddr*)&listener_name, SUN_LEN(&listener_name)) == 0
	    && readable(server)) {
		accepted = accept(server, (struct sockaddr*)&peer, &length);
	}
	/* a socket without a name: XNU answers with sixteen bytes, the family and no path */
	check("accept_address_unnamed", accepted >= 0 && length == 16 && peer.sun_family == AF_UNIX
	        && peer.sun_path[0] == '\0', "accepted=%d family=%d length=%d", accepted, peer.sun_family, (int)length);

	close(accepted);
	close(client);
	close(server);
	close(sender);
	close(receiver);
	unlink(first);
	unlink(second);
	unlink(third);
	rmdir(dir);
}

static void socket_checks(void) {
	accept_check("accept_address_inet", AF_INET);
	accept_check("accept_address_inet6", AF_INET6);
	internet_datagrams("udp4", AF_INET);
	internet_datagrams("udp6", AF_INET6);
	short_buffer_check();
	unix_addresses();
}
/* END_PROBE_SOCKETS */

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);

	timer_checks();
	select_checks();
	pselect_checks();
	signal_wait_checks();
	process_checks();
	io_checks();
	file_checks();
	memory_checks();
	socket_checks();

	if (failed) {
		printf("PROBE-FAIL " NAME " failed=%d/%d skipped=%d:%s\n", failed, total, skipped, failed_names);
		return 3;
	}
	printf("PROBE-OK " NAME " checks=%d skipped=%d\n", total, skipped);
	return 0;
}
