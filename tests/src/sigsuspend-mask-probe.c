/* sigsuspend-mask-probe.c - the masks around a handler which ends sigsuspend() or pselect() are those of XNU.
 *
 * START_AI_HEADER
 * MODULE: tests/src/sigsuspend-mask-probe.c
 * PURPOSE: XNU sigsuspend_nocancel: the handler runs under the mask of the call with its sa_mask and the signal
 *   itself, what the thread had blocked before the call is not added; its context and the thread after the return have
 *   the mask from before the call. The same for pselect() with a mask. A handler which leaves by siglongjmp leaves
 *   nothing behind for the next signal.
 * INTERFACE: no arguments. One line per case, then one verdict line, exit 0 or 3:
 *   PROBE-OK sigsuspend-mask: all cases
 *   PROBE-FAIL sigsuspend-mask: <n> of <m> cases: <case>: <what happened>; ...
 * END_AI_HEADER
 */
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/ucontext.h>
#include <time.h>
#include <unistd.h>

#define NAME "sigsuspend-mask"
#define BIT(signum) (1u << ((signum) - 1))
/* the signals the cases block or name; anything else in a mask is none of their business */
#define WATCHED (BIT(SIGUSR1) | BIT(SIGUSR2) | BIT(SIGHUP) | BIT(SIGTERM) | BIT(SIGALRM))

/* blocked by the thread before each call */
#define BEFORE (BIT(SIGUSR1) | BIT(SIGUSR2))
/* the mask of the call */
#define WAITING (BIT(SIGTERM))
/* and in the handler: the mask of the call, its sa_mask and the signal itself */
#define IN_HANDLER (WAITING | BIT(SIGHUP) | BIT(SIGUSR1))

static volatile sig_atomic_t calls;
static volatile unsigned int in_handler;
static volatile unsigned int in_context;
static sigjmp_buf out;
static volatile sig_atomic_t leave;

static unsigned int current(void) {
	sigset_t set;

	sigprocmask(SIG_BLOCK, NULL, &set);
	return (unsigned int)set & WATCHED;
}

static void handler(int signum, siginfo_t* info, void* context) {
	calls++;
	in_handler = current();
	in_context = (unsigned int)((ucontext_t*)context)->uc_sigmask & WATCHED;
	if (leave)
		siglongjmp(out, 1);
}

static char failures[1200];
static int failed;
static int total;

static void report(const char* name, const char* what) {
	total++;
	if (what == NULL) {
		printf("%s: ok\n", name);
		return;
	}
	const size_t used = strlen(failures);
	printf("%s: %s\n", name, what);
	snprintf(failures + used, sizeof(failures) - used, "%s%s: %s", used ? "; " : "", name, what);
	failed++;
}

static const char* mask_is(const char* where, unsigned int got, unsigned int expected) {
	static char what[96];

	if (got == expected)
		return NULL;
	snprintf(what, sizeof(what), "mask %s 0x%x, expected 0x%x", where, got, expected);
	return what;
}

/* SIGUSR1 pending and blocked, as the call is about to unblock it */
static void prepare(void) {
	const sigset_t before = BEFORE;

	sigprocmask(SIG_SETMASK, &before, NULL);
	calls = 0;
	in_handler = in_context = 0;
	raise(SIGUSR1);
}

static int wait_by_sigsuspend(void) {
	const sigset_t waiting = WAITING;

	return sigsuspend(&waiting);
}

static int wait_by_pselect(void) {
	const sigset_t waiting = WAITING;
	const struct timespec limit = { 5, 0 };

	return pselect(0, NULL, NULL, NULL, &limit, &waiting);
}

/* START_CASES */
static void returns(const char* name, int (*wait)(void)) {
	const char* wrong = NULL;
	char what[96];

	prepare();
	errno = 0;
	const int result = wait();
	const int error = errno;
	const unsigned int after = current();

	if (result != -1 || error != EINTR) {
		snprintf(what, sizeof(what), "returned %d, errno %d", result, error);
		wrong = what;
	} else if (calls != 1) {
		snprintf(what, sizeof(what), "%d calls of the handler", (int)calls);
		wrong = what;
	}
	if (wrong == NULL)
		wrong = mask_is("in the handler", in_handler, IN_HANDLER);
	if (wrong == NULL)
		wrong = mask_is("of its context", in_context, BEFORE);
	if (wrong == NULL)
		wrong = mask_is("after the return", after, BEFORE);
	report(name, wrong);
}

static void leaves(const char* name, int (*wait)(void)) {
	const char* wrong = NULL;

	prepare();
	leave = 1;
	if (sigsetjmp(out, 1) == 0) {
		wait();
		wrong = "the handler did not leave";
	}
	leave = 0;
	if (wrong == NULL)
		wrong = mask_is("after siglongjmp", current(), BEFORE);
	if (wrong == NULL) {
		/* the next signal is an ordinary one: its handler adds to the mask of the thread */
		calls = 0;
		raise(SIGALRM);
		for (int i = 0; i < 200 && calls == 0; i++) {
			struct timeval wait_a_bit = { 0, 10000 };
			select(0, NULL, NULL, NULL, &wait_a_bit);
		}
		if (calls != 1)
			wrong = "the next signal did not arrive";
		if (wrong == NULL)
			wrong = mask_is("in the next handler", in_handler, BEFORE | BIT(SIGALRM) | BIT(SIGHUP));
		if (wrong == NULL)
			wrong = mask_is("after it", current(), BEFORE);
	}
	report(name, wrong);
}
/* END_CASES */

int main(void) {
	struct sigaction sa;

	setvbuf(stdout, NULL, _IONBF, 0);
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	sigaddset(&sa.sa_mask, SIGHUP);
	sigaction(SIGUSR1, &sa, NULL);
	sigaction(SIGALRM, &sa, NULL);

	returns("sigsuspend", wait_by_sigsuspend);
	returns("pselect", wait_by_pselect);
	leaves("sigsuspend-siglongjmp", wait_by_sigsuspend);
	leaves("pselect-siglongjmp", wait_by_pselect);

	if (failed == 0) {
		printf("PROBE-OK " NAME ": all cases\n");
		return 0;
	}
	printf("PROBE-FAIL " NAME ": %d of %d cases: %s\n", failed, total, failures);
	return 3;
}
