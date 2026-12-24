/* kqueue-private-fd-probe.c - what a kqueue keeps for itself stays with its owner and goes with it.
 *
 * START_AI_HEADER
 * MODULE: tests/src/kqueue-private-fd-probe.c
 * PURPOSE: XNU passes no kqueue to a forked child, its knotes hold no descriptor a program could see, and closing it
 *   leaves nothing behind.
 *   fork: with a forked child alive, which closed what it was given, the parent closes its ends and their peers see
 *   the end of file; the child cannot use the parent's kqueue and has one of its own; the parent's still delivers.
 *   spawn: a spawned program holds nothing of the queue either.
 *   close: after close(kqueue) with write, read, timer, user and signal knotes the process has as many descriptors
 *   as before kqueue(), and the peers of the watched ends, closed later, see the end of file.
 * INTERFACE: no arguments ("hold" is the spawned side). One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK kqueue-private-fd: all checks
 *   PROBE-FAIL kqueue-private-fd: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern int _NSGetExecutablePath(char* buf, unsigned int* bufsize);
extern char** environ;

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
	say("kqueue-private-fd: %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, got);
	if (!ok) {
		++failures;
	}
}

/* START_DESCRIPTORS */
static void keep(int fd) {
	fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static void make_pipe(int ends[2]) {
	if (pipe(ends) != 0) {
		say("PROBE-FAIL kqueue-private-fd: pipe: %d\n", errno);
		exit(3);
	}
	keep(ends[0]);
	keep(ends[1]);
}

static void make_pair(int ends[2]) {
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0) {
		say("PROBE-FAIL kqueue-private-fd: socketpair: %d\n", errno);
		exit(3);
	}
	keep(ends[0]);
	keep(ends[1]);
}

static int open_count(void) {
	int fd, n = 0;

	for (fd = 0; fd < 1024; ++fd) {
		if (fcntl(fd, F_GETFD) != -1) {
			++n;
		}
	}
	return n;
}

/* whether every holder of the other end is gone */
static int at_end(int fd) {
	char byte;
	int i;

	fcntl(fd, F_SETFL, O_NONBLOCK);
	for (i = 0; i < 200; ++i) {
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
/* END_DESCRIPTORS */

static int add(int kq, uintptr_t ident, int filter, intptr_t data) {
	struct kevent wanted;

	EV_SET(&wanted, ident, filter, EV_ADD, 0, data, NULL);
	return kevent(kq, &wanted, 1, NULL, 0, NULL) == 0 ? 0 : errno;
}

/* whether an event of this filter and ident comes within two seconds */
static int sees(int kq, int filter, uintptr_t ident) {
	struct kevent events[8];
	struct timespec wait = { 0, 100000000 };
	int round, i, n;

	for (round = 0; round < 20; ++round) {
		n = kevent(kq, NULL, 0, events, 8, &wait);
		for (i = 0; i < n; ++i) {
			if (events[i].filter == filter && events[i].ident == ident) {
				return 1;
			}
		}
		usleep(10000);
	}
	return 0;
}

/* START_FORK_CASE */
static void forked_side(int parents_queue, int watched, int pair, int ready, int hold) {
	struct kevent event;
	struct timespec none = { 0, 0 };
	char byte = 0;
	int bits = 0, own;

	if (kevent(parents_queue, NULL, 0, &event, 1, &none) != -1) {
		bits |= 1;
	}
	own = kqueue();
	if (own < 0 || add(own, 1, EVFILT_USER, 0) != 0) {
		bits |= 2;
	} else {
		EV_SET(&event, 1, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
		if (kevent(own, &event, 1, NULL, 0, NULL) != 0 || !sees(own, EVFILT_USER, 1)) {
			bits |= 2;
		}
	}
	close(own);
	close(watched);
	close(pair);
	(void)!write(ready, &byte, 1);
	(void)!read(hold, &byte, 1);
	_exit(bits);
}

static void fork_case(void) {
	int watched[2], pair[2], extra[2], ready[2], hold[2], status = 0, kq;
	char byte = 0;
	pid_t child;

	make_pipe(watched);
	make_pair(pair);
	make_pipe(extra);
	make_pipe(ready);
	make_pipe(hold);
	kq = kqueue();
	check(add(kq, watched[1], EVFILT_WRITE, 0) == 0 && add(kq, pair[0], EVFILT_READ, 0) == 0 &&
		add(kq, extra[0], EVFILT_READ, 0) == 0, "fork: knotes added", 0);

	child = fork();
	if (child == 0) {
		close(ready[0]);
		close(hold[1]);
		forked_side(kq, watched[1], pair[0], ready[1], hold[0]);
	}
	close(ready[1]);
	close(hold[0]);
	check(child > 0 && read(ready[0], &byte, 1) == 1, "fork: the child is ready", child);
	close(watched[1]);
	close(pair[0]);
	check(at_end(watched[0]), "fork: the child holds no write end of the pipe", 0);
	check(at_end(pair[1]), "fork: the child holds no end of the socket pair", 0);
	(void)!write(extra[1], &byte, 1);
	check(sees(kq, EVFILT_READ, (uintptr_t)extra[0]), "fork: the parent's queue delivers", 0);
	close(hold[1]);
	waitpid(child, &status, 0);
	check(WIFEXITED(status) && (WEXITSTATUS(status) & 1) == 0, "fork: the child cannot use the parent's queue", status);
	check(WIFEXITED(status) && (WEXITSTATUS(status) & 2) == 0, "fork: the child has a queue of its own", status);
	close(kq);
	close(watched[0]);
	close(pair[1]);
	close(extra[0]);
	close(extra[1]);
	close(ready[0]);
}
/* END_FORK_CASE */

static void spawn_case(const char* self) {
	int watched[2], ready[2], hold[2], status = 0, kq, error;
	char* arguments[] = { (char*)self, "hold", NULL };
	posix_spawn_file_actions_t actions;
	char byte = 0;
	pid_t child = 0;

	make_pipe(watched);
	make_pipe(ready);
	make_pipe(hold);
	kq = kqueue();
	check(add(kq, watched[1], EVFILT_WRITE, 0) == 0, "spawn: knote added", 0);
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, hold[0], STDIN_FILENO);
	posix_spawn_file_actions_adddup2(&actions, ready[1], STDOUT_FILENO);
	error = posix_spawn(&child, self, &actions, NULL, arguments, environ);
	posix_spawn_file_actions_destroy(&actions);
	close(ready[1]);
	close(hold[0]);
	check(error == 0 && read(ready[0], &byte, 1) == 1, "spawn: the program is ready", error);
	close(watched[1]);
	check(at_end(watched[0]), "spawn: the program holds no write end", 0);
	close(hold[1]);
	if (error == 0) {
		waitpid(child, &status, 0);
	}
	close(kq);
	close(watched[0]);
	close(ready[0]);
}

/* START_CLOSE_CASE */
/* 0 when the knotes this probe checks were all added */
static int knotes(int kq, int write_end, int socket_end) {
	int error = 0;

	error |= add(kq, (uintptr_t)write_end, EVFILT_WRITE, 0);
	error |= add(kq, (uintptr_t)socket_end, EVFILT_READ, 0);
	error |= add(kq, 1, EVFILT_TIMER, 100000);
	error |= add(kq, 2, EVFILT_USER, 0);
	/* its own probe says whether this one works; here it only has to leave nothing */
	(void)add(kq, SIGUSR1, EVFILT_SIGNAL, 0);
	return error;
}

static void close_case(void) {
	int watched[2], pair[2], kq, before, after, error;

	signal(SIGUSR1, SIG_IGN);
	make_pipe(watched);
	make_pair(pair);
	/* the first round makes whatever a process makes once */
	kq = kqueue();
	knotes(kq, watched[1], pair[0]);
	close(kq);

	before = open_count();
	kq = kqueue();
	error = knotes(kq, watched[1], pair[0]);
	check(error == 0, "close: knotes added", error);
	close(kq);
	after = open_count();
	check(after == before, "close: no descriptor stays", (long)after - before);
	close(watched[1]);
	close(pair[0]);
	check(at_end(watched[0]), "close: the write end of the pipe is free", 0);
	check(at_end(pair[1]), "close: the end of the socket pair is free", 0);
	close(watched[0]);
	close(pair[1]);
}
/* END_CLOSE_CASE */

int main(int argc, char** argv) {
	char self[4096];
	unsigned int size = sizeof(self);
	char byte = 'r';

	if (argc > 1 && strcmp(argv[1], "hold") == 0) {
		(void)!write(STDOUT_FILENO, &byte, 1);
		while (read(STDIN_FILENO, &byte, 1) > 0) {
		}
		return 0;
	}
	alarm(30);
	signal(SIGPIPE, SIG_IGN);
	fork_case();
	if (_NSGetExecutablePath(self, &size) == 0) {
		spawn_case(self);
	} else {
		check(0, "spawn: own path", size);
	}
	close_case();
	if (failures == 0) {
		say("PROBE-OK kqueue-private-fd: all checks\n");
		return 0;
	}
	say("PROBE-FAIL kqueue-private-fd: %d checks failed\n", failures);
	return 3;
}
