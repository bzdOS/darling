/* stopped-thread-signal-probe.c - a thread stopped by thread_suspend runs no signal handler until it is resumed.
 * A second thread stops the target, sends it SIGUSR1, looks for QUIET_MS whether the handler ran, and resumes it.
 *   running, waiting      the target runs in its own code / sleeps in a call: no handler while stopped, one after it
 *   stop-in-handler       that handler waits until the target has been stopped and resumed twice more
 *   stop-after-jump       that handler leaves by siglongjmp; afterwards the target can still be stopped
 * Output: one STS line for each case, then PROBE-OK/PROBE-FAIL stopped-thread-signal: ... A watchdog ends a hung case. */
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>

#define QUIET_MS 200
#define ARRIVAL_MS 5000
#define WATCHDOG_S 60

enum handling { COUNT, WAIT_FOR_STOPS, JUMP };

static const char *volatile current_case = "start";
static volatile int handling, handled, left, stops, finished, sleeping;
static volatile unsigned long turns;
static sigjmp_buf outside;
static int failures;

static void on_usr1(int number)
{
	(void)number;
	++handled;
	if (handling == WAIT_FOR_STOPS) {
		const int before = stops;
		while (stops - before < 2)
			usleep(100);
	} else if (handling == JUMP) {
		siglongjmp(outside, 1);
	}
	++left;
}

static void *target(void *unused)
{
	(void)unused;
	if (sigsetjmp(outside, 1) != 0)
		++left;
	while (!finished) {
		++turns;
		if (sleeping)
			usleep(20000);
	}
	return NULL;
}

static void *watchdog(void *unused)
{
	(void)unused;
	sleep(WATCHDOG_S);
	printf("PROBE-FAIL timeout stopped-thread-signal: hung in case %s handled=%d left=%d stops=%d\n", current_case, handled,
		left, stops);
	_exit(3);
}

static void check(kern_return_t kr, const char *what)
{
	if (kr == KERN_SUCCESS)
		return;
	printf("PROBE-FAIL stopped-thread-signal: %s is %d in case %s\n", what, kr, current_case);
	_exit(3);
}

static int reaches(const volatile int *value, int wanted)
{
	int ms;
	for (ms = 0; *value < wanted && ms < ARRIVAL_MS; ++ms)
		usleep(1000);
	return *value >= wanted;
}

static void run(const char *name, pthread_t thread, int asleep, int what)
{
	const mach_port_t act = pthread_mach_thread_np(thread);
	int early, arrived, returned, more = 0, moved, moves;
	unsigned long before;

	current_case = name;
	sleeping = asleep;
	handling = what;
	handled = left = 0;
	usleep(50000);

	check(thread_suspend(act), "thread_suspend");
	before = turns;
	check(pthread_kill(thread, SIGUSR1), "pthread_kill");
	usleep(QUIET_MS * 1000);
	early = handled;
	moved = turns != before;
	check(thread_resume(act), "thread_resume");

	arrived = reaches(&handled, 1);
	/* the handler, or what it jumped to, is stopped as any other code */
	for (more = 0; more < 4; ++more) {
		check(thread_suspend(act), "thread_suspend");
		check(thread_resume(act), "thread_resume");
		++stops;
		usleep(1000);
	}
	returned = reaches(&left, 1);
	before = turns;
	usleep(100000);
	moves = turns != before;

	int bad = early != 0 || moved || !arrived || handled != 1 || !returned || !moves;

	printf("STS %s early=%d moved=%d handled=%d left=%d moves=%d%s\n", name, early, moved, handled, left, moves,
		bad ? " BAD" : "");
	if (bad)
		++failures;
}

int main(void)
{
	struct sigaction action;
	pthread_t thread, guard;

	setvbuf(stdout, NULL, _IONBF, 0);
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_usr1;
	action.sa_flags = SA_RESTART;
	if (sigaction(SIGUSR1, &action, NULL) != 0 || pthread_create(&thread, NULL, target, NULL) != 0 ||
	    pthread_create(&guard, NULL, watchdog, NULL) != 0) {
		printf("PROBE-FAIL stopped-thread-signal: no thread\n");
		return 3;
	}

	run("running", thread, 0, COUNT);
	run("waiting", thread, 1, COUNT);
	run("stop-in-handler", thread, 0, WAIT_FOR_STOPS);
	run("stop-in-handler-waiting", thread, 1, WAIT_FOR_STOPS);
	run("stop-after-jump", thread, 0, JUMP);
	run("stop-after-jump-waiting", thread, 1, JUMP);
	finished = 1;
	pthread_join(thread, NULL);

	if (failures != 0) {
		printf("PROBE-FAIL stopped-thread-signal: %d of 6 cases\n", failures);
		return 3;
	}
	printf("PROBE-OK stopped-thread-signal: 6 cases\n");
	return 0;
}
