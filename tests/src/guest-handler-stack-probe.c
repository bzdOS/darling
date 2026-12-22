/* guest-handler-stack-probe.c - a guest signal handler runs on a guest stack, at whatever moment the signal comes.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-handler-stack-probe.c
 * PURPOSE: the guest's system calls are executed by the loader on a signal stack of its own, and a signal can arrive
 *   while one is being entered or left. One thread makes system calls without a pause; another sends it SIGCHLD,
 *   SIGUSR1 and SIGUSR2 (SA_ONSTACK, with a guest sigaltstack). Every handler checks that its own frame is on the
 *   thread's stack or on that sigaltstack, then waits in an interruptible call, so that the other signals land on top
 *   of it. Its own signal must not: without SA_NODEFER it is blocked until the handler returns. The signals come in
 *   bursts: after each one the target must return to its own calls.
 * INTERFACE: env STORM_SECONDS (20) - how long to run. Prints one verdict line, exit 0 or 3:
 *   PROBE-OK guest-handler-stack-probe calls=<N> chld=<N> usr1=<N> usr2=<N> nested=<N>
 *   PROBE-FAIL guest-handler-stack-probe <what is wrong> ...
 * END_AI_HEADER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/time.h>

#define NAME "guest-handler-stack-probe"
#define ALT_SIZE (128 * 1024)
#define STALL_SECONDS 15
#define BURST 24 /* signals sent without waiting for the target */

static char* thread_stack;
static size_t stack_size;
static char alt_stack[ALT_SIZE];
static volatile sig_atomic_t chld, usr1, usr2, nested, depth, stop, ready;
static volatile unsigned long calls;
static volatile sig_atomic_t running[NSIG]; /* the handler of this signal has not returned */

static int inside(const volatile void* p, const char* base, size_t size) {
	return (uintptr_t)p >= (uintptr_t)base && (uintptr_t)p < (uintptr_t)base + size;
}

/* the process may not survive what made it fail: the verdict is written where the failure is seen */
static void fail_now(const char* what, int detail, const volatile void* at) {
	char line[240];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL " NAME " %s (%d) at=%p calls=%lu chld=%d usr1=%d usr2=%d\n", what,
	    detail, (const void*)at, calls, (int)chld, (int)usr1, (int)usr2);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}

/* START_STACK_HANDLER */
static void on_signal(int number) {
	volatile unsigned char mark[256];
	struct timeval wait = { 0, 200 };
	int saved = errno;
	size_t i;

	if (!inside(mark, thread_stack, stack_size) && !inside(mark, alt_stack, ALT_SIZE)) {
		fail_now("handler on a stack the guest does not own, signal", number, mark);
	}
	if (running[number]) {
		fail_now("handler entered again while its signal is blocked, signal", number, mark);
	}
	running[number] = 1;
	for (i = 0; i < sizeof(mark); ++i) {
		mark[i] = (unsigned char)(number + i);
	}
	if (depth++ > 0) {
		++nested;
	}
	select(0, NULL, NULL, NULL, &wait);
	(void)getppid();
	for (i = 0; i < sizeof(mark); ++i) {
		if (mark[i] != (unsigned char)(number + i)) {
			fail_now("handler frame overwritten, signal", number, &mark[i]);
		}
	}
	--depth;
	running[number] = 0;
	if (number == SIGCHLD) {
		++chld;
	} else if (number == SIGUSR1) {
		++usr1;
	} else {
		++usr2;
	}
	errno = saved;
}
/* END_STACK_HANDLER */

/* START_STACK_TARGET */
static void* target(void* unused) {
	stack_t alt;
	volatile char here = 0;
	int sink = open("/dev/null", O_WRONLY);
	(void)unused;

	stack_size = pthread_get_stacksize_np(pthread_self());
	thread_stack = (char*)pthread_get_stackaddr_np(pthread_self()) - stack_size;
	memset(&alt, 0, sizeof(alt));
	alt.ss_sp = alt_stack;
	alt.ss_size = ALT_SIZE;
	if (sink < 0 || sigaltstack(&alt, NULL) != 0 || !inside(&here, thread_stack, stack_size)) {
		fail_now("setup of the target thread, errno", errno, &here);
	}
	ready = 1;
	while (!stop) {
		(void)getppid();
		(void)write(sink, "x", 1);
		++calls;
	}
	return NULL;
}
/* END_STACK_TARGET */

static double now(void) {
	struct timeval t;
	gettimeofday(&t, NULL);
	return t.tv_sec + t.tv_usec / 1e6;
}

int main(void) {
	static const int signals[] = { SIGCHLD, SIGUSR1, SIGUSR2 };
	const char* env = getenv("STORM_SECONDS");
	struct sigaction action;
	pthread_t thread;
	unsigned long round = 0, seen;
	double end, last;
	size_t i;
	int err;

	setvbuf(stdout, NULL, _IONBF, 0);
	for (i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
		memset(&action, 0, sizeof(action));
		action.sa_handler = on_signal;
		action.sa_flags = signals[i] == SIGUSR2 ? SA_RESTART | SA_ONSTACK : SA_RESTART;
		if (sigaction(signals[i], &action, NULL) != 0) {
			printf("PROBE-FAIL " NAME " sigaction errno=%d\n", errno);
			return 3;
		}
	}
	if ((err = pthread_create(&thread, NULL, target, NULL)) != 0) {
		printf("PROBE-FAIL " NAME " pthread_create err=%d\n", err);
		return 3;
	}
	while (!ready) {
		usleep(100);
	}

	end = now() + (env ? atoi(env) : 20);
	while (now() < end) {
		err = pthread_kill(thread, signals[round % 3]);
		if (err != 0) {
			fail_now("pthread_kill err", err, NULL);
		}
		usleep((useconds_t)((round * 7919) % 300));
		++round;
		if (round % BURST != 0) {
			continue;
		}
		/* START_BURST_DRAIN: a signal that is always pending again runs its handler for ever, over the unfinished
		 * ones and the main loop. Between bursts the target has to get back to its own calls */
		for (seen = calls, last = now(); calls == seen; usleep(1000)) {
			if (now() - last > STALL_SECONDS) {
				fail_now("the target stalled, rounds", (int)round, NULL);
			}
		}
		/* END_BURST_DRAIN */
	}
	stop = 1;
	pthread_join(thread, NULL);

	if (chld == 0 || usr1 == 0 || usr2 == 0 || calls == 0 || nested == 0) {
		fail_now("nothing was exercised, rounds", (int)round, NULL);
	}
	printf("PROBE-OK " NAME " calls=%lu chld=%d usr1=%d usr2=%d nested=%d\n", calls, (int)chld, (int)usr1, (int)usr2,
	    (int)nested);
	return 0;
}
