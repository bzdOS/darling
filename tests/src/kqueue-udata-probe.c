/* kqueue-udata-probe.c - knotes named by their udata, and a queue with two waiters.
 *
 * START_AI_HEADER
 * MODULE: tests/src/kqueue-udata-probe.c
 * PURPOSE: what libdispatch relies on in kevent64().
 *   udata: one descriptor holds a knote for each udata of EV_UDATA_SPECIFIC, next to the one made without it, and a
 *   change finds only its own. close() takes them all.
 *   EV_DISPATCH2: a delete of a delivered knote answers EINPROGRESS until EV_ENABLE comes with it.
 *   waiters: an EV_DISPATCH knote is reported to one of four waiting threads, and the others wait out their time,
 *   for a pipe and for a user event (in a child: a knote taken twice may end the process). The user event is the
 *   one which the host does not disarm by itself, so it shows whether events are taken under the queue lock.
 *   wait: a timeout lasts its time, and an event which comes during the wait ends it.
 * INTERFACE: no arguments. One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK kqueue-udata: all checks
 *   PROBE-FAIL kqueue-udata: <n> checks failed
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
#include <sys/event.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef EV_UDATA_SPECIFIC
#define EV_UDATA_SPECIFIC 0x0100
#endif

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
	say("kqueue-udata: %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, got);
	if (!ok) {
		++failures;
	}
}

static void die(const char* what) {
	say("PROBE-FAIL kqueue-udata: %s: errno %d\n", what, errno);
	exit(3);
}

static void too_long(int number) {
	(void)number;
	static const char line[] = "PROBE-FAIL timeout kqueue-udata: a wait did not end\n";
	(void)!write(STDOUT_FILENO, line, sizeof(line) - 1);
	_exit(3);
}

static long milliseconds_since(uint64_t start) {
	mach_timebase_info_data_t timebase;

	mach_timebase_info(&timebase);
	return (long)((mach_absolute_time() - start) * timebase.numer / timebase.denom / 1000000);
}

/* a pipe with a byte in it, or an empty one, and a new queue */
static int ready(int ends[2], int with_data) {
	int kq = kqueue();

	if (kq < 0 || pipe(ends) != 0 || (with_data && write(ends[1], "x", 1) != 1)) {
		die("a queue and a pipe");
	}
	return kq;
}

static void done(int kq, int ends[2]) {
	close(kq);
	close(ends[0]);
	close(ends[1]);
}

/* one change of the read watch of fd: 0 or the errno */
static int change(int kq, int fd, uint16_t flags, uint64_t udata) {
	struct kevent64_s one;

	EV_SET64(&one, fd, EVFILT_READ, flags, 0, 0, udata, 0, 0);
	return kevent64(kq, &one, 1, NULL, 0, 0, NULL) == 0 ? 0 : errno;
}

static int take(int kq, struct kevent64_s* events, int count, int milliseconds) {
	struct timespec timeout = { milliseconds / 1000, (milliseconds % 1000) * 1000000L };

	return kevent64(kq, NULL, 0, events, count, 0, &timeout);
}

/* the udata values (single bits) which are reported now, together; -1 if one of them is there twice */
static long reported(int kq) {
	struct kevent64_s events[8];
	long mask = 0;
	int i, n = take(kq, events, 8, 200);

	for (i = 0; i < n; ++i) {
		if (mask & (long)events[i].udata) {
			return -1;
		}
		mask |= (long)events[i].udata;
	}
	return mask;
}

static void separate(void) {
	int ends[2], kq = ready(ends, 1), error;
	long mask;

	error = change(kq, ends[0], EV_ADD | EV_UDATA_SPECIFIC, 1);
	error |= change(kq, ends[0], EV_ADD | EV_UDATA_SPECIFIC, 2);
	error |= change(kq, ends[0], EV_ADD, 4);
	check(error == 0, "one descriptor is registered three times", error);
	mask = reported(kq);
	check(mask == 7, "each registration reports with its own udata", mask);
	error = change(kq, ends[0], EV_ADD, 16);
	mask = reported(kq);
	check(error == 0 && mask == 19, "the knote made without EV_UDATA_SPECIFIC takes a new udata", mask);
	error = change(kq, ends[0], EV_DELETE | EV_UDATA_SPECIFIC, 16);
	check(error == ENOENT, "a delete with EV_UDATA_SPECIFIC does not find the knote made without it", error);

	error = change(kq, ends[0], EV_DELETE | EV_UDATA_SPECIFIC, 8);
	check(error == ENOENT, "a delete with an unknown udata finds nothing", error);
	error = change(kq, ends[0], EV_DELETE | EV_UDATA_SPECIFIC, 1);
	mask = reported(kq);
	check(error == 0 && mask == 18, "a delete takes only the knote of its udata", mask);
	error = change(kq, ends[0], EV_DELETE, 0);
	mask = reported(kq);
	check(error == 0 && mask == 2, "a delete without EV_UDATA_SPECIFIC takes the knote made without it", mask);
	error = change(kq, ends[0], EV_DELETE, 0);
	check(error == ENOENT, "such a delete does not find a knote made with EV_UDATA_SPECIFIC", error);
	done(kq, ends);
}

static void closed(void) {
	int ends[2], again[2], kq = ready(ends, 1), n, error;
	struct kevent64_s events[8];
	long mask;

	if (change(kq, ends[0], EV_ADD | EV_UDATA_SPECIFIC, 1) != 0 || change(kq, ends[0], EV_ADD | EV_UDATA_SPECIFIC, 2) != 0) {
		die("two watches");
	}
	if (pipe(again) != 0 || write(again[1], "x", 1) != 1) {
		die("a second pipe");
	}
	close(ends[0]);
	n = take(kq, events, 8, 0);
	check(n == 0, "close() takes every knote of the number", n);

	/* F_DUPFD and not dup2(): dup2() would drop the knotes of the number itself */
	if (fcntl(again[0], F_DUPFD, ends[0]) != ends[0]) {
		die("the number again");
	}
	error = change(kq, ends[0], EV_DELETE | EV_UDATA_SPECIFIC, 2);
	check(error == ENOENT, "no knote is left under a closed number", error);
	error = change(kq, ends[0], EV_ADD | EV_UDATA_SPECIFIC, 1);
	mask = reported(kq);
	check(error == 0 && mask == 1, "the number is watched anew", mask);

	close(again[0]);
	close(again[1]);
	close(kq);
	close(ends[0]);
	close(ends[1]);
}

static void deferred(uint16_t oneshot, const char* kind) {
	const uint16_t dispatch2 = EV_UDATA_SPECIFIC | EV_DISPATCH;
	int ends[2], kq = ready(ends, 1), n, error;
	struct kevent64_s events[8];
	char what[120];

	if (change(kq, ends[0], EV_ADD | dispatch2 | oneshot, 1) != 0) {
		die("an EV_DISPATCH2 watch");
	}
	n = take(kq, events, 8, 200);
	snprintf(what, sizeof(what), "%s: reported once", kind);
	check(n == 1 && events[0].udata == 1, what, n);

	error = change(kq, ends[0], EV_DELETE | EV_UDATA_SPECIFIC, 1);
	snprintf(what, sizeof(what), "%s: a delete while its handler has the event answers EINPROGRESS", kind);
	check(error == EINPROGRESS, what, error);
	error = change(kq, ends[0], EV_DELETE | EV_ENABLE | EV_UDATA_SPECIFIC, 1);
	snprintf(what, sizeof(what), "%s: a delete with EV_ENABLE is done", kind);
	check(error == 0, what, error);
	error = change(kq, ends[0], EV_DELETE | EV_UDATA_SPECIFIC, 1);
	snprintf(what, sizeof(what), "%s: the knote is gone", kind);
	check(error == ENOENT, what, error);
	done(kq, ends);
}

static void undelivered(void) {
	int ends[2], kq = ready(ends, 0), error;

	error = change(kq, ends[0], EV_ADD | EV_UDATA_SPECIFIC | EV_DISPATCH, 1);
	if (error == 0) {
		error = change(kq, ends[0], EV_DELETE | EV_UDATA_SPECIFIC, 1);
	}
	check(error == 0, "an EV_DISPATCH2 knote which reported nothing is deleted at once", error);
	done(kq, ends);
}

#define WAITERS 4

#define WAIT_MS 60

struct waiter {
	int kq;
	int events;
	uint64_t start;
	long took;
};

static void* wait_once(void* argument) {
	struct waiter* waiter = argument;
	struct kevent64_s event;

	waiter->start = mach_absolute_time();
	waiter->events = take(waiter->kq, &event, 1, WAIT_MS);
	waiter->took = milliseconds_since(waiter->start);
	return NULL;
}

/* one change of the user event 1: 0 or the errno */
static int user(int kq, uint16_t flags, uint32_t fflags) {
	struct kevent64_s one;

	EV_SET64(&one, 1, EVFILT_USER, flags, fflags, 0, 1, 0, 0);
	return kevent64(kq, &one, 1, NULL, 0, 0, NULL) == 0 ? 0 : errno;
}

/* START_LATE_EVENT */
/* An event made after every waiter's time was out finds nobody: such a round says nothing about the queue. A
 * waiter's own time starts after its .start, so an event made before .start + WAIT_MS of any waiter has to be
 * taken by one of them. */
static int made_too_late(const struct waiter* waiters, uint64_t made) {
	mach_timebase_info_data_t base;
	int i;

	mach_timebase_info(&base);
	for (i = 0; i < WAITERS; ++i) {
		if (made < waiters[i].start || (made - waiters[i].start) * base.numer / base.denom < WAIT_MS * 1000000ull) {
			return 0;
		}
	}
	return 1;
}
/* END_LATE_EVENT */

/* 0: every round was right, 1: an event reported twice or lost, 2: another waiter came back early, 3: no
 * round could be measured */
static int waiters_rounds(int16_t filter, int rounds) {
	int ends[2], kq = ready(ends, 0), round, i, twice = 0, lost = 0, early = 0, late = 0;
	int error = filter == EVFILT_USER ? user(kq, EV_ADD | EV_DISPATCH, 0) : change(kq, ends[0], EV_ADD | EV_DISPATCH, 1);
	char byte;

	if (error != 0) {
		die("an EV_DISPATCH watch");
	}
	for (round = 0; round < rounds; ++round) {
		struct waiter waiters[WAITERS];
		pthread_t threads[WAITERS];
		struct kevent64_s event;
		uint64_t made;
		int got = 0, sum = 0;

		for (i = 0; i < WAITERS; ++i) {
			waiters[i].kq = kq;
			waiters[i].events = 0;
			waiters[i].took = 0;
			if (pthread_create(&threads[i], NULL, wait_once, &waiters[i]) != 0) {
				die("a waiter");
			}
		}
		usleep(10000);
		if (filter == EVFILT_USER ? user(kq, 0, NOTE_TRIGGER) != 0 : write(ends[1], "x", 1) != 1) {
			die("the event");
		}
		made = mach_absolute_time();
		for (i = 0; i < WAITERS; ++i) {
			pthread_join(threads[i], NULL);
			sum += waiters[i].events;
			got += waiters[i].events != 0;
			if (waiters[i].events == 0 && waiters[i].took < 50) {
				++early;
			}
		}
		if (got == 0 && made_too_late(waiters, made) && take(kq, &event, 1, 1000) == 1) {
			++late;
			--round;
		} else if (got == 0) {
			++lost;
		} else if (got != 1 || sum != 1) {
			++twice;
		}
		if (filter == EVFILT_USER ? user(kq, EV_ENABLE, 0) != 0
				: read(ends[0], &byte, 1) != 1 || change(kq, ends[0], EV_ENABLE, 1) != 0) {
			die("the next round");
		}
		if (late > rounds) {
			break;
		}
	}
	if (twice != 0 || lost != 0 || early != 0 || late != 0) {
		say("kqueue-udata: waiters of filter %d: %d events taken twice, %d lost, %d early returns, %d events made too late to measure\n",
				filter, twice, lost, early, late);
	}
	return twice != 0 || lost != 0 ? 1 : early != 0 ? 2 : late > rounds ? 3 : 0;
}

static void several_waiters(int16_t filter, int rounds, const char* what) {
	int status = 0;
	pid_t child = fork();

	if (child < 0) {
		die("fork");
	}
	if (child == 0) {
		_exit(waiters_rounds(filter, rounds));
	}
	if (waitpid(child, &status, 0) != child) {
		die("waitpid");
	}
	check(status == 0, what, status);
}

static void* write_later(void* argument) {
	usleep(20000);
	(void)!write(*(int*)argument, "x", 1);
	return NULL;
}

static void waits(void) {
	int ends[2], kq = ready(ends, 0), n;
	struct kevent64_s event;
	pthread_t thread;
	uint64_t start;
	long took;

	if (change(kq, ends[0], EV_ADD, 1) != 0) {
		die("a watch");
	}
	n = take(kq, &event, 1, 0);
	check(n == 0, "a poll of a silent queue returns nothing", n);
	start = mach_absolute_time();
	n = take(kq, &event, 1, 100);
	took = milliseconds_since(start);
	check(n == 0 && took >= 90, "a wait with nothing to report lasts its time", took);

	if (pthread_create(&thread, NULL, write_later, &ends[1]) != 0) {
		die("a writer");
	}
	start = mach_absolute_time();
	n = take(kq, &event, 1, 5000);
	took = milliseconds_since(start);
	pthread_join(thread, NULL);
	check(n == 1 && took < 2000, "an event which comes during the wait ends it", took);
	done(kq, ends);
}

int main(void) {
	signal(SIGALRM, too_long);
	alarm(40);

	/* the children first: they are forked before there is a second thread */
	several_waiters(EVFILT_READ, 50, "waiters of a pipe: one takes the event, the others wait out their time");
	several_waiters(EVFILT_USER, 100, "waiters of a user event: one takes it, the others wait out their time");
	separate();
	closed();
	deferred(0, "EV_DISPATCH2");
	deferred(EV_ONESHOT, "EV_DISPATCH2 | EV_ONESHOT");
	undelivered();
	waits();

	if (failures != 0) {
		say("PROBE-FAIL kqueue-udata: %d checks failed\n", failures);
		return 3;
	}
	say("PROBE-OK kqueue-udata: all checks\n");
	return 0;
}
