/* signal-host-only-probe.c - SIGEMT and SIGINFO, the signals Linux has no number for, are sent and received.
 *
 * START_AI_HEADER
 * MODULE: tests/src/signal-host-only-probe.c
 * PURPOSE: kill() and raise() of SIGEMT and SIGINFO succeed; a handler is called; the default action of SIGINFO is to
 *   do nothing and that of SIGEMT ends the process, its parent being told SIGEMT; a blocked one is pending and arrives
 *   when let through; sigwait() takes it; a process gets SIGINFO from another with the sender named.
 *   Each case runs in a child of its own.
 * INTERFACE: no arguments. One line per case, then one verdict line, exit 0 or 3:
 *   PROBE-OK signal-host-only: all cases
 *   PROBE-FAIL signal-host-only: <n> of <m> cases: <case>: <what happened>; ...
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "signal-host-only"
#define CASE_MS 10000

/* what a case exits with */
enum { OK = 0, NOT_SENT = 21, NO_SETUP = 22, NOT_HANDLED = 23, NOT_PENDING = 24, TOO_EARLY = 25, WRONG_INFO = 26,
	SURVIVED = 27, NO_WAIT = 28 };

static const char* const reason[] = { "", "the signal was not sent", "the case could not be set up",
	"the handler was not called", "the blocked signal is not pending", "the blocked signal was delivered",
	"siginfo names another signal or sender", "the default action did not end the process",
	"sigwait did not return the signal" };

static volatile sig_atomic_t got;
static volatile sig_atomic_t got_signo;
static volatile sig_atomic_t got_pid;

static void handler(int signum, siginfo_t* info, void* context) {
	got = signum;
	got_signo = info->si_signo;
	got_pid = info->si_pid;
}

static void nap(int ms) {
	struct timeval wait = { ms / 1000, (ms % 1000) * 1000 };
	select(0, NULL, NULL, NULL, &wait);
}

static int install(int signum) {
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	got = got_signo = got_pid = 0;
	return sigaction(signum, &sa, NULL);
}

/* a signal for the own process may be delivered a moment after the call which sends it */
static int arrived(int signum) {
	for (int i = 0; i < 200 && got != signum; i++)
		nap(10);
	return got == signum;
}

/* START_CASES */
static int handled_by_kill(int signum) {
	if (install(signum) != 0)
		return NO_SETUP;
	if (kill(getpid(), signum) != 0)
		return NOT_SENT;
	return arrived(signum) && got_signo == signum ? OK : NOT_HANDLED;
}

static int handled_by_raise(int signum) {
	if (install(signum) != 0)
		return NO_SETUP;
	if (raise(signum) != 0)
		return NOT_SENT;
	return arrived(signum) ? OK : NOT_HANDLED;
}

static int default_outlived(int signum) {
	if (kill(getpid(), signum) != 0)
		return NOT_SENT;
	nap(200);
	/* a handler set afterwards still gets it */
	return handled_by_kill(signum);
}

static int default_ends(int signum) {
	const struct rlimit no_core = { 0, 0 };
	const int null = open("/dev/null", O_WRONLY);

	setrlimit(RLIMIT_CORE, &no_core);
	if (null >= 0)
		dup2(null, STDERR_FILENO);
	if (kill(getpid(), signum) != 0)
		return NOT_SENT;
	nap(2000);
	return SURVIVED;
}

static int blocked(int signum) {
	sigset_t set, pending;

	sigemptyset(&set);
	sigaddset(&set, signum);
	if (install(signum) != 0 || sigprocmask(SIG_BLOCK, &set, NULL) != 0)
		return NO_SETUP;
	if (kill(getpid(), signum) != 0)
		return NOT_SENT;
	nap(100);
	if (got != 0)
		return TOO_EARLY;
	if (sigpending(&pending) != 0 || !sigismember(&pending, signum))
		return NOT_PENDING;
	if (sigprocmask(SIG_UNBLOCK, &set, NULL) != 0)
		return NO_SETUP;
	return arrived(signum) ? OK : NOT_HANDLED;
}

static int waited(int signum) {
	sigset_t set;
	int taken = 0;

	sigemptyset(&set);
	sigaddset(&set, signum);
	if (sigprocmask(SIG_BLOCK, &set, NULL) != 0)
		return NO_SETUP;
	if (kill(getpid(), signum) != 0)
		return NOT_SENT;
	return sigwait(&set, &taken) == 0 && taken == signum ? OK : NO_WAIT;
}

static int from_child(int signum) {
	int status = 0;

	if (install(signum) != 0)
		return NO_SETUP;
	const pid_t child = fork();
	if (child < 0)
		return NO_SETUP;
	if (child == 0)
		_exit(kill(getppid(), signum) == 0 ? OK : NOT_SENT);
	if (!arrived(signum)) {
		while (waitpid(child, &status, 0) < 0 && errno == EINTR)
			;
		return WIFEXITED(status) && WEXITSTATUS(status) == NOT_SENT ? NOT_SENT : NOT_HANDLED;
	}
	while (waitpid(child, &status, 0) < 0 && errno == EINTR)
		;
	return got_signo == signum && got_pid == child ? OK : WRONG_INFO;
}
/* END_CASES */

static const struct {
	const char* name;
	int (*run)(int);
	int signum;
	int ends_by; /* the signal the child is to die of, 0 if it is to exit */
} cases[] = {
	{ "info-kill-handler", handled_by_kill, SIGINFO, 0 },
	{ "info-default", default_outlived, SIGINFO, 0 },
	{ "info-blocked", blocked, SIGINFO, 0 },
	{ "info-from-child", from_child, SIGINFO, 0 },
	{ "emt-kill-handler", handled_by_kill, SIGEMT, 0 },
	{ "emt-raise-handler", handled_by_raise, SIGEMT, 0 },
	{ "emt-blocked", blocked, SIGEMT, 0 },
	{ "emt-sigwait", waited, SIGEMT, 0 },
	{ "emt-default", default_ends, SIGEMT, SIGEMT },
};

int main(void) {
	const int total = (int)(sizeof(cases) / sizeof(cases[0]));
	char failures[1200] = "";
	int failed = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	for (int i = 0; i < total; i++) {
		char what[128] = "";
		int status = 0;
		pid_t done = 0;
		const pid_t child = fork();

		if (child == 0)
			_exit(cases[i].run(cases[i].signum));
		if (child < 0) {
			snprintf(what, sizeof(what), "fork: %s", strerror(errno));
		} else {
			for (int ms = 0; ms < CASE_MS; ms += 10) {
				done = waitpid(child, &status, WNOHANG);
				if (done == child)
					break;
				nap(10);
			}
			if (done != child) {
				kill(child, SIGKILL);
				waitpid(child, &status, 0);
				snprintf(what, sizeof(what), "no end in %d ms", CASE_MS);
			} else if (cases[i].ends_by != 0 && WIFSIGNALED(status)) {
				if (WTERMSIG(status) != cases[i].ends_by)
					snprintf(what, sizeof(what), "ended by signal %d", WTERMSIG(status));
			} else if (WIFSIGNALED(status)) {
				snprintf(what, sizeof(what), "ended by signal %d", WTERMSIG(status));
			} else if (cases[i].ends_by != 0 || WEXITSTATUS(status) != OK) {
				const int code = WEXITSTATUS(status);
				snprintf(what, sizeof(what), "%s",
					code > 20 && code <= NO_WAIT ? reason[code - 20] : "unexpected exit status");
			}
		}
		if (what[0] == '\0') {
			printf("%s: ok\n", cases[i].name);
		} else {
			const size_t used = strlen(failures);

			printf("%s: %s\n", cases[i].name, what);
			snprintf(failures + used, sizeof(failures) - used, "%s%s: %s", used ? "; " : "", cases[i].name, what);
			failed++;
		}
	}

	if (failed == 0) {
		printf("PROBE-OK " NAME ": all cases\n");
		return 0;
	}
	printf("PROBE-FAIL " NAME ": %d of %d cases: %s\n", failed, total, failures);
	return 3;
}
