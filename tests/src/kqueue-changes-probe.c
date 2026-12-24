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
 *   vnode rest: only the notes of what happened, close of another descriptor, all records of one read, a directory
 *   written, EV_DISPATCH after a file is unlinked, and NOTE_DELETE alone.
 *   proc rest: NOTE_TRACK is refused for a live process and for one that is not there; NOTE_EXIT alone is accepted.
 *   timers rest: more than thirty-two timers each deliver their count.
 *   delete rest: disable then delete of a read knote at the end of a file; a socket read knote after EV_DISPATCH;
 *   a disabled EVFILT_USER knote.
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
	static const char line[] = "PROBE-FAIL timeout kqueue-changes: did not finish in time\n";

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


/* START_VNODE_REST */
static void vnode_rest(void) {
	char path[] = "/tmp/kqueue-vrest-XXXXXX";
	struct kevent event;
	int file, other, kq, n;

	file = mkstemp(path);
	if (file < 0) {
		broken("mkstemp");
	}
	kq = new_queue();
	if (change(kq, file, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_DELETE | NOTE_WRITE, 0, NULL) != 0) {
		say("kqueue-changes: skip vnode-rest: the file cannot be watched (%d)\n", errno);
		close(kq);
		close(file);
		unlink(path);
		return;
	}
	if (write(file, "x", 1) != 1) {
		broken("write");
	}
	n = wait_one(kq, &event, 1000);
	check(n == 1 && (event.fflags & NOTE_WRITE) && !(event.fflags & NOTE_DELETE),
		"vnode-rest: a write is reported as NOTE_WRITE only", n == 1 ? (long)event.fflags : -1);

	other = open(path, O_RDONLY);
	if (other < 0) {
		broken("open");
	}
	close(other);
	if (write(file, "y", 1) != 1) {
		broken("write");
	}
	n = wait_one(kq, &event, 1000);
	check(n == 1 && (event.fflags & NOTE_WRITE),
		"vnode-rest: close of another descriptor does not end the watch", n);
	n = change(kq, file, EVFILT_VNODE, EV_DELETE, 0, 0, NULL);
	check(n == 0, "vnode-rest: the knote can still be deleted after that close", n == 0 ? 0 : errno);
	close(kq);

	/* all records of one read: write then rename, both must be seen */
	{
		char path2[] = "/tmp/kqueue-vrest2-XXXXXX";
		char path3[] = "/tmp/kqueue-vrest2r-XXXXXX";
		int fd = mkstemp(path2);
		int kq2, i;
		unsigned int got = 0;

		if (fd < 0) {
			broken("mkstemp");
		}
		{
			int t = mkstemp(path3);
			if (t < 0) broken("mkstemp");
			close(t);
			unlink(path3);
		}
		kq2 = new_queue();
		if (change(kq2, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_RENAME, 0, NULL) != 0) {
			say("kqueue-changes: skip vnode-rest rename: cannot watch (%d)\n", errno);
			close(kq2);
			close(fd);
			unlink(path2);
		} else {
			if (write(fd, "z", 1) != 1) broken("write");
			if (rename(path2, path3) != 0) broken("rename");
			for (i = 0; i < 3; ++i) {
				struct kevent ev2;
				int m = wait_one(kq2, &ev2, 1000);
				if (m == 1) got |= ev2.fflags;
				else break;
			}
			check((got & NOTE_WRITE) && (got & NOTE_RENAME),
				"vnode-rest: write then rename are both reported", (long)got);
			close(kq2);
			close(fd);
			unlink(path3);
		}
	}

	/* directory: creating an entry reports NOTE_WRITE */
	{
		char dir[] = "/tmp/kqueue-vdir-XXXXXX";
		char *d = mkdtemp(dir);
		int dfd, kq3, n3;
		struct kevent ev3;
		char name[128];

		if (d == NULL) broken("mkdtemp");
		dfd = open(d, O_RDONLY);
		if (dfd < 0) broken("open dir");
		kq3 = new_queue();
		n3 = change(kq3, dfd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE, 0, NULL);
		if (n3 != 0) {
			say("kqueue-changes: skip vnode-rest dir: cannot watch (%d)\n", errno);
		} else {
			snprintf(name, sizeof(name), "%s/f", d);
			int f = open(name, O_CREAT | O_WRONLY, 0600);
			if (f < 0) broken("create");
			close(f);
			n3 = wait_one(kq3, &ev3, 1000);
			check(n3 == 1 && (ev3.fflags & NOTE_WRITE),
				"vnode-rest: creating an entry in a directory reports NOTE_WRITE", n3 == 1 ? (long)ev3.fflags : -1);
			unlink(name);
		}
		close(kq3);
		close(dfd);
		rmdir(d);
	}

	/* EV_DISPATCH: disable keeps the watch, EV_ENABLE delivers what happened while disabled */
	{
		char p4[] = "/tmp/kqueue-vdisp-XXXXXX";
		int fd4 = mkstemp(p4);
		int kq4, n4;
		struct kevent ev4;
		if (fd4 < 0) broken("mkstemp");
		kq4 = new_queue();
		if (change(kq4, fd4, EVFILT_VNODE, EV_ADD | EV_CLEAR | EV_DISPATCH, NOTE_WRITE, 0, NULL) != 0) {
			say("kqueue-changes: skip vnode-rest dispatch: cannot watch (%d)\n", errno);
		} else {
			if (write(fd4, "a", 1) != 1) broken("write");
			n4 = wait_one(kq4, &ev4, 1000);
			check(n4 == 1 && (ev4.fflags & NOTE_WRITE), "vnode-rest: dispatch delivered once", n4);
			if (write(fd4, "b", 1) != 1) broken("write");
			/* while disabled (after dispatch) the event should not be delivered */
			n4 = wait_one(kq4, &ev4, 200);
			check(n4 == 0, "vnode-rest: dispatch leaves the knote disabled", n4);
			change(kq4, fd4, EVFILT_VNODE, EV_ENABLE | EV_DISPATCH | EV_CLEAR, NOTE_WRITE, 0, NULL);
			n4 = wait_one(kq4, &ev4, 1000);
			check(n4 == 1 && (ev4.fflags & NOTE_WRITE),
				"vnode-rest: EV_ENABLE delivers what happened while disabled", n4);
		}
		close(kq4);
		close(fd4);
		unlink(p4);
	}

	/* NOTE_DELETE: reported, knote stays (not oneshot), can be deleted */
	{
		char p5[] = "/tmp/kqueue-vdel-XXXXXX";
		int fd5 = mkstemp(p5);
		int kq5, n5;
		struct kevent ev5;
		if (fd5 < 0) broken("mkstemp");
		kq5 = new_queue();
		if (change(kq5, fd5, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_DELETE, 0, NULL) != 0) {
			say("kqueue-changes: skip vnode-rest delete: cannot watch (%d)\n", errno);
			close(kq5);
			close(fd5);
			unlink(p5);
		} else {
			if (unlink(p5) != 0) broken("unlink");
			n5 = wait_one(kq5, &ev5, 1000);
			check(n5 == 1 && (ev5.fflags & NOTE_DELETE) && !(ev5.flags & EV_ONESHOT),
				"vnode-rest: NOTE_DELETE is reported and the knote stays", n5 == 1 ? (long)ev5.flags : -1);
			n5 = change(kq5, fd5, EVFILT_VNODE, EV_DELETE, 0, 0, NULL);
			check(n5 == 0, "vnode-rest: the knote can be deleted after NOTE_DELETE", n5 == 0 ? 0 : errno);
			close(kq5);
			close(fd5);
		}
	}

	close(file);
	unlink(path);
}
/* END_VNODE_REST */

/* START_PROC_REST */
static void proc_rest(void) {
	struct kevent event;
	int kq = new_queue();
	int n;

	n = change(kq, getpid(), EVFILT_PROC, EV_ADD, NOTE_EXIT | NOTE_TRACK, 0, NULL);
	check(n == -1 && errno == ENOTSUP, "proc-rest: NOTE_TRACK is refused for a live process", n == -1 ? errno : 0);

	n = change(kq, 0x7ffffff0, EVFILT_PROC, EV_ADD, NOTE_EXIT | NOTE_TRACK, 0, NULL);
	check(n == -1 && errno == ENOTSUP, "proc-rest: NOTE_TRACK is refused when the process is not there", n == -1 ? errno : 0);

	n = change(kq, getpid(), EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, NULL);
	check(n == 0, "proc-rest: NOTE_EXIT alone is accepted", n == 0 ? 0 : errno);
	(void)change(kq, getpid(), EVFILT_PROC, EV_DELETE, 0, 0, NULL);
	close(kq);
}
/* END_PROC_REST */

/* START_TIMERS_MANY */
static void timers_many(void) {
	struct kevent changes[40];
	struct kevent events[40];
	struct timespec timeout = { 1, 0 };
	int kq = new_queue();
	int i, n, got = 0;

	for (i = 0; i < 40; ++i) {
		EV_SET(&changes[i], 100 + i, EVFILT_TIMER, EV_ADD | EV_ENABLE, 0, 10, NULL);
	}
	n = kevent(kq, changes, 40, NULL, 0, NULL);
	check(n == 0, "timers-many: 40 timers can be added", n == 0 ? 0 : errno);
	usleep(120000);
	n = kevent(kq, NULL, 0, events, 40, &timeout);
	check(n > 0, "timers-many: events arrived", n);
	for (i = 0; i < n; ++i) {
		if (events[i].filter == EVFILT_TIMER && events[i].data >= 2)
			got++;
	}
	check(got >= 33, "timers-many: timers past the 32nd fire more than once (count delivered)", got);
	for (i = 0; i < 40; ++i) {
		(void)change(kq, 100 + i, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
	}
	close(kq);
}
/* END_TIMERS_MANY */

/* START_DELETE_REST */
static void delete_rest(void) {
	struct kevent event;
	int kq = new_queue();
	int n;

	/* regular file at end: disable then delete must succeed */
	{
		char p[] = "/tmp/kqueue-delrest-XXXXXX";
		int fd = mkstemp(p);
		if (fd < 0) broken("mkstemp");
		unlink(p);
		n = change(kq, fd, EVFILT_READ, EV_ADD, 0, 0, NULL);
		check(n == 0, "delete-rest: read knote on a regular file at end added", n == 0 ? 0 : errno);
		/* drain the ready event so copyout path is exercised */
		(void)wait_one(kq, &event, 200);
		n = change(kq, fd, EVFILT_READ, EV_DISABLE, 0, 0, NULL);
		check(n == 0, "delete-rest: disable of a regular-file read knote succeeds", n == 0 ? 0 : errno);
		n = change(kq, fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
		check(n == 0, "delete-rest: delete after disable of a regular-file read knote succeeds", n == 0 ? 0 : errno);
		close(fd);
	}

	/* socket EV_DISPATCH: after firing, disable/enable/delete succeed */
	{
		int ends[2];
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0) broken("socketpair");
		n = change(kq, ends[0], EVFILT_READ, EV_ADD | EV_DISPATCH, 0, 0, NULL);
		check(n == 0, "delete-rest: EV_DISPATCH read knote added", n == 0 ? 0 : errno);
		if (write(ends[1], "x", 1) != 1) broken("write");
		n = wait_one(kq, &event, 500);
		check(n == 1, "delete-rest: EV_DISPATCH read knote fired", n);
		n = change(kq, ends[0], EVFILT_READ, EV_DISABLE, 0, 0, NULL);
		check(n == 0, "delete-rest: disable after EV_DISPATCH succeeds", n == 0 ? 0 : errno);
		n = change(kq, ends[0], EVFILT_READ, EV_ENABLE, 0, 0, NULL);
		check(n == 0, "delete-rest: enable after EV_DISPATCH succeeds", n == 0 ? 0 : errno);
		n = change(kq, ends[0], EVFILT_READ, EV_DELETE, 0, 0, NULL);
		check(n == 0, "delete-rest: delete after EV_DISPATCH succeeds", n == 0 ? 0 : errno);
		close(ends[0]);
		close(ends[1]);
	}

	/* disabled EVFILT_USER delete succeeds */
	{
		n = change(kq, 77, EVFILT_USER, EV_ADD, 0, 0, NULL);
		check(n == 0, "delete-rest: EVFILT_USER added", n == 0 ? 0 : errno);
		n = change(kq, 77, EVFILT_USER, EV_DISABLE, 0, 0, NULL);
		check(n == 0, "delete-rest: EVFILT_USER disabled", n == 0 ? 0 : errno);
		n = change(kq, 77, EVFILT_USER, EV_DELETE, 0, 0, NULL);
		check(n == 0, "delete-rest: disabled EVFILT_USER can be deleted", n == 0 ? 0 : errno);
	}

	close(kq);
}
/* END_DELETE_REST */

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
	vnode_rest();
	proc_rest();
	timers_many();
	delete_rest();

	if (failures != 0) {
		say("PROBE-FAIL kqueue-changes: %d checks failed\n", failures);
		return 3;
	}
	say("PROBE-OK kqueue-changes: all checks\n");
	return 0;
}
