/* kqueue-last-close-probe.c - a kqueue ends with its last descriptor, whatever takes that descriptor away.
 *
 * START_AI_HEADER
 * MODULE: tests/src/kqueue-last-close-probe.c
 * PURPOSE: XNU drops every knote when the last descriptor of a kqueue goes, and a knote goes with the descriptor it
 *   watches.
 *   rounds: a hundred queues with a Mach port knote, taken away in turn by close(), by dup() with two close() and by
 *   dup2() over the queue: the process has as many descriptors as before.
 *   dup: the queue lives while one of its descriptors does, also after its first number got another file.
 *   over: dup2() over a queue closes it; dup2() over a watched descriptor drops the knote.
 *   wait: closing a queue on which another thread waits ends the wait with EBADF and releases the knotes at once;
 *   closing one descriptor of two leaves the wait alone.
 *   filters: one knote of each filter, the queue duplicated and both descriptors closed.
 *   user: forty EVFILT_USER knotes all deliver, and a spawned program holds nothing of them.
 * INTERFACE: no arguments ("count" is the spawned side, its exit status is the number of its descriptors). One line
 *   per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK kqueue-last-close: all checks
 *   PROBE-FAIL kqueue-last-close: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern int _NSGetExecutablePath(char* buf, unsigned int* bufsize);
extern char** environ;

#define ROUNDS 100
#define USERS 40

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
	say("kqueue-last-close: %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, got);
	if (!ok) {
		++failures;
	}
}

static void broken(const char* what) {
	say("PROBE-FAIL kqueue-last-close: %s: %d\n", what, errno);
	exit(3);
}

static void too_long(int signum) {
	static const char line[] = "PROBE-FAIL timeout kqueue-last-close: did not finish in time\n";

	(void)signum;
	(void)!write(STDOUT_FILENO, line, sizeof(line) - 1);
	_exit(3);
}

/* START_DESCRIPTORS */
static int open_count(void) {
	int fd, n = 0;

	for (fd = 0; fd < 1024; ++fd) {
		if (fcntl(fd, F_GETFD) != -1) {
			++n;
		}
	}
	return n;
}

/* no descriptor over the given count, after up to a second for threads and their own descriptors to go */
static void no_more(int before, const char* what) {
	int i, now = 0;

	for (i = 0; i < 100; ++i) {
		now = open_count();
		if (now <= before) {
			break;
		}
		usleep(10000);
	}
	check(now <= before, what, now - before);
}

static void make_pipe(int ends[2]) {
	if (pipe(ends) != 0) {
		broken("pipe");
	}
	fcntl(ends[0], F_SETFD, FD_CLOEXEC);
	fcntl(ends[1], F_SETFD, FD_CLOEXEC);
}

/* whether every holder of the write end is gone */
static int at_end(int fd) {
	char byte;
	int i;

	fcntl(fd, F_SETFL, O_NONBLOCK);
	for (i = 0; i < 100; ++i) {
		ssize_t n = read(fd, &byte, 1);

		if (n == 0) {
			return 1;
		}
		if (n < 0 && errno != EAGAIN) {
			return 0;
		}
		usleep(10000);
	}
	return 0;
}

/* whether every holder of the read end is gone */
static int no_reader(int fd) {
	char byte = 0;
	int i;

	fcntl(fd, F_SETFL, O_NONBLOCK);
	for (i = 0; i < 100; ++i) {
		if (write(fd, &byte, 1) < 0 && errno == EPIPE) {
			return 1;
		}
		usleep(10000);
	}
	return 0;
}
/* END_DESCRIPTORS */

/* START_QUEUE_CALLS */
static int add(int kq, uintptr_t ident, int filter, int flags, unsigned int fflags, intptr_t data) {
	struct kevent wanted;

	EV_SET(&wanted, ident, filter, EV_ADD | flags, fflags, data, NULL);
	return kevent(kq, &wanted, 1, NULL, 0, NULL) == 0 ? 0 : errno;
}

/* whether an event of this filter and ident comes within a second */
static int sees(int kq, int filter, uintptr_t ident) {
	struct kevent events[8];
	struct timespec wait = { 0, 100000000 };
	int round, i, n;

	for (round = 0; round < 10; ++round) {
		n = kevent(kq, NULL, 0, events, 8, &wait);
		for (i = 0; i < n; ++i) {
			if (events[i].filter == filter && events[i].ident == ident) {
				return 1;
			}
		}
		if (n < 0) {
			return 0;
		}
	}
	return 0;
}

static int trigger(int kq, uintptr_t ident) {
	struct kevent wanted;

	EV_SET(&wanted, ident, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
	return kevent(kq, &wanted, 1, NULL, 0, NULL) == 0 ? 0 : errno;
}

/* 0 where the number names no queue any more, else the errno or -1 for a queue which answers */
static int not_a_queue(int kq) {
	struct kevent event;
	struct timespec none = { 0, 0 };

	if (kevent(kq, NULL, 0, &event, 1, &none) >= 0) {
		return -1;
	}
	return errno == EBADF ? 0 : errno;
}

static int new_queue(void) {
	int kq = kqueue();

	if (kq < 0) {
		broken("kqueue");
	}
	return kq;
}
/* END_QUEUE_CALLS */

/* START_ROUNDS_CASE */
static void one_round(mach_port_t port, int null, int way, int* refused) {
	int kq = new_queue();

	if (add(kq, port, EVFILT_MACHPORT, 0, 0, 0) != 0) {
		++*refused;
	}
	if (way == 0) {
		close(kq);
	} else if (way == 1) {
		int other = dup(kq);

		close(kq);
		close(other);
	} else {
		dup2(null, kq);
		close(kq);
	}
}

static void rounds_case(int null) {
	mach_port_t port = MACH_PORT_NULL;
	int i, before, refused = 0;

	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS) {
		broken("mach_port_allocate");
	}
	for (i = 0; i < 3; ++i) {
		one_round(port, null, i, &refused);
	}
	before = open_count();
	for (i = 0; i < ROUNDS; ++i) {
		one_round(port, null, i % 3, &refused);
	}
	check(refused == 0, "rounds: every port knote was added", refused);
	no_more(before, "rounds: no descriptor more after a hundred queues");
	mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
}
/* END_ROUNDS_CASE */

/* START_DUP_CASE */
static void dup_case(void) {
	int watched[2], before, kq, other, file;

	make_pipe(watched);
	before = open_count();
	kq = new_queue();
	check(add(kq, 1, EVFILT_USER, EV_CLEAR, 0, 0) == 0, "dup: user knote added", 0);
	other = dup(kq);
	check(other >= 0, "dup: the queue has a second descriptor", other);
	close(kq);
	check(not_a_queue(kq) == 0, "dup: the closed number is no queue", not_a_queue(kq));
	file = open("/dev/null", O_RDONLY);
	check(trigger(other, 1) == 0 && sees(other, EVFILT_USER, 1),
		"dup: the other descriptor still works, the first number reused", file);
	check(add(other, watched[1], EVFILT_WRITE, 0, 0, 0) == 0 && sees(other, EVFILT_WRITE, watched[1]),
		"dup: a knote added through it delivers", 0);
	close(file);
	close(other);
	close(watched[1]);
	check(at_end(watched[0]), "dup: the last close released the watched pipe", 0);
	close(watched[0]);
	no_more(before - 2, "dup: no descriptor more");
}
/* END_DUP_CASE */

/* START_OVER_CASE */
static void over_case(int null) {
	int watched[2], old[2], fresh[2], before, kq, second;

	make_pipe(watched);
	before = open_count();
	kq = new_queue();
	check(add(kq, watched[1], EVFILT_WRITE, 0, 0, 0) == 0, "over: write knote added", 0);
	check(dup2(null, kq) == kq, "over: dup2 over the queue", kq);
	check(not_a_queue(kq) == 0, "over: the number is no queue any more", not_a_queue(kq));
	close(watched[1]);
	check(at_end(watched[0]), "over: its knotes are gone", 0);
	close(watched[0]);
	close(kq);
	no_more(before - 2, "over: no descriptor more");

	/* one queue over another: the target goes, the source has both numbers */
	before = open_count();
	kq = new_queue();
	second = new_queue();
	check(add(kq, 2, EVFILT_USER, EV_CLEAR, 0, 0) == 0 && dup2(kq, second) == second,
		"over: one queue over another", second);
	check(dup2(kq, kq) == kq, "over: a queue over itself stays", kq);
	check(trigger(second, 2) == 0 && sees(kq, EVFILT_USER, 2), "over: both numbers name the source", 0);
	close(kq);
	close(second);
	no_more(before, "over: no descriptor more after queue over queue");

	/* dup2 over a watched descriptor closes it */
	make_pipe(old);
	make_pipe(fresh);
	kq = new_queue();
	check(add(kq, old[0], EVFILT_READ, 0, 0, 0) == 0, "over: read knote added", 0);
	check(dup2(fresh[0], old[0]) == old[0], "over: dup2 over the watched descriptor", old[0]);
	check(no_reader(old[1]), "over: the knote holds the old file no more", 0);
	close(kq);
	close(old[0]);
	close(old[1]);
	close(fresh[0]);
	close(fresh[1]);
}
/* END_OVER_CASE */

/* START_WAIT_CASE */
struct waiter {
	int kq;
	volatile int done;
	int got;
	int error;
	uintptr_t ident;
};

static void* wait_in_queue(void* argument) {
	struct waiter* w = argument;
	struct kevent event;
	struct timespec limit = { 4, 0 };

	w->got = kevent(w->kq, NULL, 0, &event, 1, &limit);
	w->error = w->got < 0 ? errno : 0;
	w->ident = w->got > 0 ? event.ident : 0;
	w->done = 1;
	return NULL;
}

/* whether the wait ended within the given time */
static int ended(const struct waiter* w, int milliseconds) {
	int i;

	for (i = 0; i < milliseconds / 10 && !w->done; ++i) {
		usleep(10000);
	}
	return w->done;
}

static void wait_case(void) {
	struct waiter w;
	pthread_t thread;
	int watched[2], before, kq, other;

	/* the last descriptor closed under a wait */
	before = open_count();
	make_pipe(watched);
	kq = new_queue();
	check(add(kq, watched[0], EVFILT_READ, 0, 0, 0) == 0, "wait: read knote added", 0);
	memset(&w, 0, sizeof(w));
	w.kq = kq;
	if (pthread_create(&thread, NULL, wait_in_queue, &w) != 0) {
		broken("pthread_create");
	}
	usleep(300000);
	close(kq);
	check(ended(&w, 1500), "wait: close ends the wait of another thread", w.done);
	close(watched[0]);
	check(no_reader(watched[1]), "wait: and releases the knotes at once", 0);
	pthread_join(thread, NULL);
	check(w.got == -1 && w.error == EBADF, "wait: the wait answers EBADF", w.got < 0 ? w.error : w.got);
	close(watched[1]);
	no_more(before, "wait: no descriptor more");

	/* the number waited on stays: XNU ends a wait whose own number is closed, another descriptor or not */
	kq = new_queue();
	check(add(kq, 3, EVFILT_USER, EV_CLEAR, 0, 0) == 0, "wait: user knote added", 0);
	other = dup(kq);
	memset(&w, 0, sizeof(w));
	w.kq = other;
	if (pthread_create(&thread, NULL, wait_in_queue, &w) != 0) {
		broken("pthread_create");
	}
	usleep(300000);
	close(kq);
	check(!ended(&w, 300), "wait: closing one of two descriptors leaves the wait alone", w.done);
	check(trigger(other, 3) == 0 && ended(&w, 1500), "wait: an event through the other one ends it", w.done);
	pthread_join(thread, NULL);
	check(w.got == 1 && w.ident == 3, "wait: with that event", w.got);
	close(other);
}
/* END_WAIT_CASE */

/* START_FILTERS_CASE */
/* one knote in a queue which is then duplicated and closed twice; what the knote needs was opened by the caller */
static void one_filter(const char* name, uintptr_t ident, int filter, unsigned int fflags, intptr_t data,
	int may_refuse) {
	char what[80];
	int before, kq, other, error;

	before = open_count();
	kq = new_queue();
	error = add(kq, ident, filter, 0, fflags, data);
	snprintf(what, sizeof(what), "filters: %s knote added", name);
	if (may_refuse && error != 0) {
		say("kqueue-last-close: note %s (%d)\n", what, error);
	} else {
		check(error == 0, what, error);
	}
	other = dup(kq);
	close(kq);
	close(other);
	snprintf(what, sizeof(what), "filters: %s, no descriptor more", name);
	no_more(before, what);
}

static void filters_case(void) {
	int watched[2], file, i;
	mach_port_t port = MACH_PORT_NULL;
	char path[] = "/tmp/kqueue-last-close.XXXXXX";
	pid_t child;

	make_pipe(watched);
	file = mkstemp(path);
	if (file < 0) {
		broken("mkstemp");
	}
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS) {
		broken("mach_port_allocate");
	}
	child = fork();
	if (child == 0) {
		for (i = 0; i < 30; ++i) {
			sleep(1);
		}
		_exit(0);
	}

	one_filter("read of a pipe", watched[0], EVFILT_READ, 0, 0, 0);
	one_filter("read of a file", file, EVFILT_READ, 0, 0, 0);
	one_filter("write", watched[1], EVFILT_WRITE, 0, 0, 0);
	one_filter("timer", 1, EVFILT_TIMER, 0, 60000, 0);
	one_filter("user", 1, EVFILT_USER, 0, 0, 0);
	one_filter("signal", SIGUSR2, EVFILT_SIGNAL, 0, 0, 0);
	one_filter("vnode", file, EVFILT_VNODE, NOTE_DELETE, 0, 1);
	one_filter("process", child, EVFILT_PROC, NOTE_EXIT, 0, 0);
	one_filter("Mach port", port, EVFILT_MACHPORT, 0, 0, 0);

	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
	mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
	close(file);
	unlink(path);
	close(watched[0]);
	close(watched[1]);
}
/* END_FILTERS_CASE */

/* START_USER_CASE */
/* descriptors a spawned copy of this program starts with */
static int spawned_count(void) {
	char path[1024];
	unsigned int size = sizeof(path);
	char* argv[] = { path, "count", NULL };
	int status = 0;
	pid_t child;

	if (_NSGetExecutablePath(path, &size) != 0) {
		broken("executable path");
	}
	if (posix_spawn(&child, path, NULL, NULL, argv, environ) != 0) {
		broken("posix_spawn");
	}
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
		broken("spawned side");
	}
	return WEXITSTATUS(status);
}

static void user_case(void) {
	struct kevent events[USERS];
	struct timespec wait = { 0, 100000000 };
	char seen[USERS], path[] = "/tmp/kqueue-last-close.XXXXXX";
	int before, plain, kq, file, i, n, round, count = 0, errors = 0;

	before = open_count();
	plain = spawned_count();
	file = mkstemp(path);
	if (file < 0) {
		broken("mkstemp");
	}
	fcntl(file, F_SETFD, FD_CLOEXEC);
	kq = new_queue();
	/* a regular file is read through an event descriptor of the library's own, as EVFILT_USER is */
	errors += add(kq, file, EVFILT_READ, EV_CLEAR, 0, 0) != 0;
	for (i = 0; i < USERS; ++i) {
		errors += add(kq, 100 + i, EVFILT_USER, EV_CLEAR, 0, 0) != 0;
	}
	check(errors == 0, "user: forty knotes and a file knote added", errors);
	check(spawned_count() == plain, "user: a spawned program holds nothing of them", spawned_count() - plain);

	for (i = 0; i < USERS; ++i) {
		trigger(kq, 100 + i);
	}
	memset(seen, 0, sizeof(seen));
	for (round = 0; round < 30 && count < USERS; ++round) {
		n = kevent(kq, NULL, 0, events, USERS, &wait);
		for (i = 0; i < n; ++i) {
			if (events[i].filter == EVFILT_USER && events[i].ident >= 100 && events[i].ident < 100 + USERS &&
				!seen[events[i].ident - 100]) {
				seen[events[i].ident - 100] = 1;
				++count;
			}
		}
	}
	check(count == USERS, "user: all forty deliver", count);
	close(kq);
	close(file);
	unlink(path);
	no_more(before, "user: no descriptor more");
}
/* END_USER_CASE */

int main(int argc, char** argv) {
	int null;

	if (argc > 1 && strcmp(argv[1], "count") == 0) {
		return open_count();
	}
	signal(SIGPIPE, SIG_IGN);
	signal(SIGALRM, too_long);
	alarm(50);
	null = open("/dev/null", O_RDWR);
	if (null < 0) {
		broken("/dev/null");
	}
	fcntl(null, F_SETFD, FD_CLOEXEC);

	rounds_case(null);
	dup_case();
	over_case(null);
	wait_case();
	filters_case();
	user_case();

	if (failures) {
		say("PROBE-FAIL kqueue-last-close: %d checks failed\n", failures);
		return 3;
	}
	say("PROBE-OK kqueue-last-close: all checks\n");
	return 0;
}
