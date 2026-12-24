/* signal-knote-probe.c - EVFILT_SIGNAL counts every send of a signal and changes neither the mask nor the disposition.
 *
 * START_AI_HEADER
 * MODULE: tests/src/signal-knote-probe.c
 * PURPOSE: XNU tells a signal knote about a signal before it drops it as ignored (kern_sig.c, proc_knote), and counts
 *   the sends until the event is taken. A signal source over an ignored signal is the usual way to wait for one.
 *   ignored: a signal sent three times is one event carrying 3, then none; the mask and the disposition stay.
 *   caught, two queues: the handler runs for each send and each queue carries 2.
 *   blocked, default action: the queue carries 2 and the signal stays pending, so the queue took nothing.
 *   disabled and dispatch knotes go on counting and report what was sent meanwhile once enabled.
 *   added again keeps its count; deleted and added again starts from nothing.
 * INTERFACE: no arguments. One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK signal-knote: all checks
 *   PROBE-FAIL signal-knote: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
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
	say("signal-knote: %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, got);
	if (!ok) {
		++failures;
	}
}

/* 0, or the errno of the change */
static int change(int kq, int number, int flags) {
	struct kevent wanted;

	EV_SET(&wanted, number, EVFILT_SIGNAL, flags, 0, 0, NULL);
	return kevent(kq, &wanted, 1, NULL, 0, NULL) == 0 ? 0 : errno;
}

/* the count of the event for the signal, 0 when none comes within ms, -1 on anything else */
static long take(int kq, int number, int ms) {
	struct kevent event;
	struct timespec wait = { ms / 1000, (ms % 1000) * 1000000L };
	int n = kevent(kq, NULL, 0, &event, 1, &wait);

	if (n == 0) {
		return 0;
	}
	if (n != 1 || event.filter != EVFILT_SIGNAL || (int)event.ident != number || (event.flags & EV_ERROR) != 0) {
		return -1;
	}
	return (long)event.data;
}

static void send(int number, int times) {
	while (times-- > 0) {
		kill(getpid(), number);
	}
}

static void ignored_case(void) {
	struct sigaction action;
	sigset_t mask;
	long got;
	int kq = kqueue(), error;

	signal(SIGUSR1, SIG_IGN);
	error = change(kq, SIGUSR1, EV_ADD);
	check(error == 0, "ignored: added, errno", error);
	memset(&action, 0, sizeof(action));
	sigaction(SIGUSR1, NULL, &action);
	check(action.sa_handler == SIG_IGN, "ignored: disposition unchanged", (long)action.sa_handler);
	sigemptyset(&mask);
	sigprocmask(SIG_BLOCK, NULL, &mask);
	check(!sigismember(&mask, SIGUSR1), "ignored: not blocked by the add", sigismember(&mask, SIGUSR1));
	send(SIGUSR1, 3);
	got = take(kq, SIGUSR1, 2000);
	check(got == 3, "ignored: three sends counted", got);
	got = take(kq, SIGUSR1, 100);
	check(got == 0, "ignored: nothing left", got);
	send(SIGUSR1, 1);
	error = change(kq, SIGUSR1, EV_ADD);
	send(SIGUSR1, 1);
	got = take(kq, SIGUSR1, 2000);
	check(error == 0 && got == 2, "ignored: added again keeps its count", got);
	send(SIGUSR1, 2);
	error = change(kq, SIGUSR1, EV_DELETE);
	check(error == 0, "ignored: deleted, errno", error);
	send(SIGUSR1, 1);
	error = change(kq, SIGUSR1, EV_ADD);
	got = take(kq, SIGUSR1, 100);
	check(error == 0 && got == 0, "ignored: a new knote starts from nothing", got);
	send(SIGUSR1, 1);
	got = take(kq, SIGUSR1, 2000);
	check(got == 1, "ignored: the new knote counts", got);
	close(kq);
}

static volatile sig_atomic_t calls;

static void count_call(int number) {
	(void)number;
	++calls;
}

static void caught_case(void) {
	long first, second;
	int one = kqueue(), two = kqueue(), i;

	signal(SIGUSR2, count_call);
	calls = 0;
	check(change(one, SIGUSR2, EV_ADD) == 0 && change(two, SIGUSR2, EV_ADD) == 0, "caught: added to two queues", 0);
	send(SIGUSR2, 2);
	for (i = 0; i < 100 && calls < 2; ++i) {
		usleep(10000);
	}
	check(calls == 2, "caught: the handler ran for each send", calls);
	first = take(one, SIGUSR2, 2000);
	second = take(two, SIGUSR2, 2000);
	check(first == 2, "caught: the first queue counted", first);
	check(second == 2, "caught: the second queue counted", second);
	close(one);
	close(two);
}

static void blocked_case(void) {
	sigset_t wanted, pending;
	long got;
	int kq = kqueue(), error;

	sigemptyset(&wanted);
	sigaddset(&wanted, SIGTERM);
	sigprocmask(SIG_BLOCK, &wanted, NULL);
	error = change(kq, SIGTERM, EV_ADD);
	check(error == 0, "blocked: added, errno", error);
	send(SIGTERM, 2);
	got = take(kq, SIGTERM, 2000);
	check(got == 2, "blocked: sends counted", got);
	sigemptyset(&pending);
	sigpending(&pending);
	check(sigismember(&pending, SIGTERM), "blocked: still pending", sigismember(&pending, SIGTERM));
	/* ignoring discards the pending one */
	signal(SIGTERM, SIG_IGN);
	sigprocmask(SIG_UNBLOCK, &wanted, NULL);
	signal(SIGTERM, SIG_DFL);
	close(kq);
}

static void disabled_case(void) {
	long got;
	int kq = kqueue(), error;

	signal(SIGHUP, SIG_IGN);
	error = change(kq, SIGHUP, EV_ADD | EV_DISABLE);
	check(error == 0, "disabled: added, errno", error);
	send(SIGHUP, 2);
	got = take(kq, SIGHUP, 100);
	check(got == 0, "disabled: silent", got);
	error = change(kq, SIGHUP, EV_ENABLE);
	got = take(kq, SIGHUP, 2000);
	check(error == 0 && got == 2, "disabled: counted meanwhile", got);
	close(kq);

	kq = kqueue();
	signal(SIGWINCH, SIG_IGN);
	error = change(kq, SIGWINCH, EV_ADD | EV_DISPATCH);
	send(SIGWINCH, 1);
	got = take(kq, SIGWINCH, 2000);
	check(error == 0 && got == 1, "dispatch: reported once", got);
	send(SIGWINCH, 2);
	got = take(kq, SIGWINCH, 100);
	check(got == 0, "dispatch: silent until enabled", got);
	error = change(kq, SIGWINCH, EV_ENABLE);
	got = take(kq, SIGWINCH, 2000);
	check(error == 0 && got == 2, "dispatch: counted meanwhile", got);
	close(kq);
}

int main(void) {
	alarm(30);
	ignored_case();
	caught_case();
	blocked_case();
	disabled_case();
	if (failures == 0) {
		say("PROBE-OK signal-knote: all checks\n");
		return 0;
	}
	say("PROBE-FAIL signal-knote: %d checks failed\n", failures);
	return 3;
}
