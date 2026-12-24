/* kqueue-changes-probe.c - what a change to a kqueue means: new values of a knote, errors, triggers, deadlines.
 *
 * START_AI_HEADER
 * MODULE: tests/src/kqueue-changes-probe.c
 * PURPOSE: XNU applies every part of a change and answers a change with its own result.
 *   timer: one EV_ADD | EV_ENABLE change moves the deadline and the udata; no delay and a passed absolute deadline
 *   fire at once.
 *   user: NOTE_TRIGGER given with EV_ADD or to a disabled knote is delivered; EV_ENABLE keeps a pending trigger.
 *   results: a receipt comes without pending events, an error keeps the flags of its change.
 *   dispatch: EV_ADD leaves a disabled knote disabled (in a child: a knote delivered while disabled ends it).
 *   wait: a timeout is not cut to whole milliseconds, nor ended by a knote with nothing to report.
 *   vnode: a second EV_ADD is accepted and keeps the event already there.
 *   numbers: dup2() onto itself and a dup2() which fails keep the watch of the target.
 *   errors: ESRCH for a process which is not there, EMFILE from a full descriptor table; a queue closed under a
 *   wait wakes it also when the table is full.
 * INTERFACE: no arguments. One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK kqueue-changes: all checks
 *   PROBE-FAIL kqueue-changes: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;

static void say(const char* format, ...) __attribute__((format(printf, 1, 2)));

static void say(const char* format, ...) {
	char line[300];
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

static void check(int ok, const char* what, long got) {
	say("kqueue-changes: %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, got);
	if (!ok) {
		++failures;
	}
}

static void broken(const char* what) {
	say("PROBE-FAIL kqueue-changes: %s: %d\n", what, errno);
	exit(3);
}

static void too_long(int signum) {
	static const char line[] = "PROBE-FAIL kqueue-changes: did not finish in time\n";

	(void)signum;
	(void)!write(STDOUT_FILENO, line, sizeof(line) - 1);
	_exit(3);
}

/* START_HELPERS */
static int new_queue(void) {
	int kq = kqueue();

	if (kq < 0) {
		broken("kqueue");
	}
	return kq;
}

static int change(int kq, uintptr_t ident, int filter, int flags, unsigned int fflags, intptr_t data, void* udata) {
	struct kevent event;

	EV_SET(&event, ident, filter, flags, fflags, data, udata);
	return kevent(kq, &event, 1, NULL, 0, NULL);
}

static int wait_one(int kq, struct kevent* event, long ms) {
	struct timespec timeout = { ms / 1000, (ms % 1000) * 1000000 };

	memset(event, 0, sizeof(*event));
	return kevent(kq, NULL, 0, event, 1, &timeout);
}
/* END_HELPERS */

/* START_TIMERS */
static void timers(void) {
	struct kevent event;
	struct timeval now;
	int kq = new_queue();
	int n;

	/* how a dispatch timer is re-armed */
	change(kq, 1, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT, 0, 5000, (void*)1);
	n = change(kq, 1, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT, 0, 50, (void*)2);
	check(n == 0, "timer: re-armed", n);
	n = wait_one(kq, &event, 1000);
	check(n == 1, "timer: an earlier deadline takes over", n);
	check(n == 1 && event.udata == (void*)2, "timer: with the new udata", (long)(intptr_t)event.udata);
	(void)change(kq, 1, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);

	change(kq, 2, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT, 0, 100, NULL);
	change(kq, 2, EVFILT_TIMER, EV_ADD | EV_ENABLE | EV_ONESHOT, 0, 5000, NULL);
	n = wait_one(kq, &event, 500);
	check(n == 0, "timer: a later deadline takes over", n);
	(void)change(kq, 2, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);

	change(kq, 3, EVFILT_TIMER, EV_ADD | EV_ONESHOT, 0, 0, NULL);
	n = wait_one(kq, &event, 500);
	check(n == 1 && event.ident == 3, "timer: no delay fires at once", n);
	(void)change(kq, 3, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);

	if (gettimeofday(&now, NULL) != 0) {
		broken("gettimeofday");
	}
	change(kq, 4, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_ABSOLUTE, (intptr_t)(now.tv_sec - 10) * 1000, NULL);
	n = wait_one(kq, &event, 500);
	check(n == 1 && event.ident == 4, "timer: a passed deadline in milliseconds fires at once", n);
	(void)change(kq, 4, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);

	change(kq, 5, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_ABSOLUTE | NOTE_SECONDS, now.tv_sec - 10, NULL);
	n = wait_one(kq, &event, 500);
	check(n == 1 && event.ident == 5, "timer: a passed deadline in seconds fires at once", n);
	close(kq);
}
/* END_TIMERS */

/* START_USER */
static void user(void) {
	struct kevent event;
	int kq, n;

	kq = new_queue();
	change(kq, 1, EVFILT_USER, EV_ADD | EV_CLEAR, NOTE_TRIGGER, 0, NULL);
	n = wait_one(kq, &event, 500);
	check(n == 1, "user: a trigger given with EV_ADD is delivered", n);
	close(kq);

	kq = new_queue();
	change(kq, 2, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
	change(kq, 2, EVFILT_USER, EV_DISABLE, 0, 0, NULL);
	change(kq, 2, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
	n = wait_one(kq, &event, 100);
	check(n == 0, "user: a disabled knote stays quiet", n);
	change(kq, 2, EVFILT_USER, EV_ENABLE, 0, 0, NULL);
	n = wait_one(kq, &event, 500);
	check(n == 1, "user: its trigger is delivered once enabled", n);
	close(kq);

	kq = new_queue();
	change(kq, 3, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
	change(kq, 3, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
	change(kq, 3, EVFILT_USER, EV_ENABLE, 0, 0, NULL);
	n = wait_one(kq, &event, 500);
	check(n == 1, "user: EV_ENABLE of an enabled knote keeps its trigger", n);
	n = wait_one(kq, &event, 100);
	check(n == 0, "user: and it is delivered once", n);
	close(kq);
}
/* END_USER */

/* START_RESULTS */
static void results(void) {
	struct kevent event, out[4];
	struct timespec second = { 1, 0 };
	int kq = new_queue();
	int n;

	change(kq, 1, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
	change(kq, 1, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
	EV_SET(&event, 2, EVFILT_USER, EV_ADD | EV_RECEIPT, 0, 0, NULL);
	n = kevent(kq, &event, 1, out, 4, &second);
	check(n == 1 && out[0].ident == 2 && (out[0].flags & EV_ERROR) && out[0].data == 0, "results: a receipt comes alone", n);
	n = wait_one(kq, &event, 500);
	check(n == 1 && event.ident == 1, "results: the pending event comes with the next call", n);

	EV_SET(&event, 9, EVFILT_USER, EV_DELETE, 0, 0, NULL);
	n = kevent(kq, &event, 1, out, 1, &second);
	check(n == 1 && out[0].data == ENOENT && out[0].flags == (EV_DELETE | EV_ERROR),
		"results: an error keeps the flags of its change", n == 1 ? (long)out[0].flags : -1);
	close(kq);
}
/* END_RESULTS */

/* START_DISPATCH */
static void dispatch_child(void) {
	struct kevent event;
	int ends[2];
	int kq = new_queue();
	int n;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0) {
		broken("socketpair");
	}
	change(kq, ends[0], EVFILT_READ, EV_ADD | EV_DISPATCH, 0, 0, NULL);
	if (write(ends[1], "x", 1) != 1) {
		broken("write");
	}
	n = wait_one(kq, &event, 500);
	check(n == 1, "dispatch: delivered once", n);
	change(kq, ends[0], EVFILT_READ, EV_ADD | EV_DISPATCH, 0, 0, NULL);
	n = wait_one(kq, &event, 100);
	check(n == 0, "dispatch: EV_ADD leaves the knote disabled", n);
	change(kq, ends[0], EVFILT_READ, EV_ENABLE, 0, 0, NULL);
	n = wait_one(kq, &event, 500);
	check(n == 1, "dispatch: EV_ENABLE delivers again", n);
}

static void dispatch(void) {
	int status = 0;
	pid_t pid = fork();

	if (pid < 0) {
		broken("fork");
	}
	if (pid == 0) {
		failures = 0;
		dispatch_child();
		_exit(failures);
	}
	if (waitpid(pid, &status, 0) != pid) {
		broken("waitpid");
	}
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "dispatch: the child passed", status);
}
/* END_DISPATCH */

/* START_WAIT */
static void timeouts(void) {
	mach_timebase_info_data_t timebase;
	struct timespec short_wait = { 0, 1900000 };
	struct kevent event;
	uint64_t least = UINT64_MAX;
	int kq = new_queue();
	int i;

	mach_timebase_info(&timebase);
	for (i = 0; i < 30; ++i) {
		uint64_t began = mach_absolute_time();
		uint64_t took;

		if (kevent(kq, NULL, 0, &event, 1, &short_wait) != 0) {
			broken("kevent on an empty queue");
		}
		took = (mach_absolute_time() - began) * timebase.numer / timebase.denom / 1000;
		if (took < least) {
			least = took;
		}
	}
	check(least >= 1900, "wait: 1.9 ms are not cut short (us)", (long)least);

	// a file at its end has nothing to report: its knote must not end the wait
	{
		char path[] = "/tmp/kqueue-changes-XXXXXX";
		struct timespec timeout = { 0, 200000000 };
		int file = mkstemp(path);
		uint64_t began, took;
		int n;

		if (file < 0) {
			broken("mkstemp");
		}
		unlink(path);
		if (change(kq, file, EVFILT_READ, EV_ADD, 0, 0, NULL) != 0) {
			broken("a read knote on a file");
		}
		began = mach_absolute_time();
		n = kevent(kq, NULL, 0, &event, 1, &timeout);
		took = (mach_absolute_time() - began) * timebase.numer / timebase.denom / 1000000;
		check(n == 0 && took >= 200, "wait: a file at its end does not end the wait (ms)", (long)took);
		close(file);
	}
	close(kq);
}
/* END_WAIT */

/* START_VNODE */
static void vnode(void) {
	char path[] = "/tmp/kqueue-changes-XXXXXX";
	int file = mkstemp(path);
	int kq = new_queue();
	int n;

	if (file < 0) {
		broken("mkstemp");
	}
	if (change(kq, file, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_DELETE, 0, NULL) != 0) {
		say("kqueue-changes: skip vnode: the file cannot be watched (%d)\n", errno);
	} else {
		n = change(kq, file, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_DELETE | NOTE_WRITE, 0, NULL);
		check(n == 0, "vnode: a second EV_ADD is accepted", n == 0 ? 0 : errno);

		struct kevent event;

		if (write(file, "x", 1) != 1) {
			broken("write");
		}
		change(kq, file, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_DELETE | NOTE_WRITE | NOTE_ATTRIB, 0, NULL);
		n = wait_one(kq, &event, 1000);
		check(n == 1 && (event.fflags & NOTE_WRITE), "vnode: other notes keep the event already there", n);
	}
	close(kq);
	close(file);
	unlink(path);
}
/* END_VNODE */

/* START_NUMBERS */
/* dup2() drops the watches of its target only when it closes one */
static void numbers(void) {
	struct kevent event;
	int ends[2];
	int kq = new_queue();
	int closed, n;

	if (pipe(ends) != 0) {
		broken("pipe");
	}
	change(kq, ends[0], EVFILT_READ, EV_ADD, 0, 0, NULL);
	n = dup2(ends[0], ends[0]);
	check(n == ends[0], "numbers: dup2 onto itself", n);
	if (write(ends[1], "x", 1) != 1) {
		broken("write");
	}
	n = wait_one(kq, &event, 500);
	check(n == 1, "numbers: the watch stays after dup2 onto itself", n);

	closed = dup(ends[1]);
	if (closed < 0 || close(closed) != 0) {
		broken("dup");
	}
	n = dup2(closed, ends[0]);
	check(n == -1 && errno == EBADF, "numbers: dup2 from a closed number fails", n);
	n = wait_one(kq, &event, 500);
	check(n == 1, "numbers: and the watch of its target stays", n);
	close(ends[0]);
	close(ends[1]);
	close(kq);
}
/* END_NUMBERS */

/* START_ERRORS */
struct waiter {
	int kq;
	int result;
	int error;
	volatile int done;
};

static void* wait_forever(void* argument) {
	struct waiter* waiter = argument;
	struct kevent event;

	waiter->result = kevent(waiter->kq, NULL, 0, &event, 1, NULL);
	waiter->error = errno;
	waiter->done = 1;
	return NULL;
}

static void errors(void) {
	static int held[1024];
	static struct waiter waiter;
	struct rlimit limit, small;
	pthread_t thread;
	int ends[2];
	int kq = new_queue();
	int count = 0, fd = -1, i, n;

	n = change(kq, 0x7ffffff0, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, NULL);
	check(n == -1 && errno == ESRCH, "errors: a process which is not there is ESRCH", n == -1 ? errno : 0);

	waiter.kq = new_queue();
	if (pthread_create(&thread, NULL, wait_forever, &waiter) != 0) {
		broken("pthread_create");
	}
	usleep(200000);

	if (pipe(ends) != 0) {
		broken("pipe");
	}
	if (getrlimit(RLIMIT_NOFILE, &limit) != 0) {
		broken("getrlimit");
	}
	small = limit;
	small.rlim_cur = 256;
	if (setrlimit(RLIMIT_NOFILE, &small) != 0) {
		broken("setrlimit");
	}
	while (count < 1024 && (fd = open("/dev/null", O_RDONLY)) >= 0) {
		held[count++] = fd;
	}
	check(fd < 0 && errno == EMFILE, "errors: the descriptor table is full", count);

	n = change(kq, 6, EVFILT_TIMER, EV_ADD, 0, 1000, NULL);
	check(n == -1 && errno == EMFILE, "errors: a timer in a full table is EMFILE", n == -1 ? errno : 0);
	n = change(kq, ends[0], EVFILT_READ, EV_ADD, 0, 0, NULL);
	check(n == -1 && errno == EMFILE, "errors: a read knote in a full table is EMFILE", n == -1 ? errno : 0);

	close(waiter.kq);
	for (i = 0; i < 300 && !waiter.done; ++i) {
		usleep(10000);
	}
	check(waiter.done && waiter.result == -1 && waiter.error == EBADF,
		"errors: closing a queue in a full table ends its wait", waiter.done ? waiter.error : -1);

	while (count > 0) {
		close(held[--count]);
	}
	(void)setrlimit(RLIMIT_NOFILE, &limit);
	if (waiter.done) {
		pthread_join(thread, NULL);
	}
	close(kq);
}
/* END_ERRORS */

int main(void) {
	signal(SIGALRM, too_long);
	alarm(40);

	/* the child first: it is forked before there is a second thread */
	dispatch();
	timers();
	user();
	results();
	timeouts();
	vnode();
	numbers();
	errors();

	if (failures != 0) {
		say("PROBE-FAIL kqueue-changes: %d checks failed\n", failures);
		return 3;
	}
	say("PROBE-OK kqueue-changes: all checks\n");
	return 0;
}
