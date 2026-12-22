/* wait-timer-probe.c - a wait that ends before its timeout must not leave the timeout behind.
 *
 * START_AI_HEADER
 * MODULE: tests/src/wait-timer-probe.c
 * PURPOSE: catch a wait timeout left armed in darlingserver after the wait was over: it fired into the next wait of
 *   the same thread, and semaphore_wait(), which has no timeout, returned KERN_OPERATION_TIMED_OUT.
 * INTERFACE: no arguments, about 5 s. Two rounds: a timed wait of 1 s is ended after 0.1 s by semaphore_signal, then by
 *   a signal handler; each is followed by an untimed wait that is signalled 2 s later. Prints one line, exit 0 or 3:
 *   PROBE-OK wait-timer-probe timed=<kr of the signalled wait>,<kr of the interrupted wait>
 *   PROBE-FAIL wait-timer-probe <which wait> kr=<kr>
 * END_AI_HEADER
 */
#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <mach/mach.h>
#include <mach/semaphore.h>
#include <mach/task.h>

static semaphore_t timed;
static semaphore_t untimed;
static pthread_t waiter;

static void on_signal(int sig) {
	(void)sig;
}

static int fail(const char* what, kern_return_t kr) {
	printf("PROBE-FAIL wait-timer-probe %s kr=0x%x\n", what, kr);
	fflush(stdout);
	_exit(3);
}

/* ends the timed wait long before its timeout and the untimed one long after it */
static void* waker(void* by_signal) {
	usleep(100 * 1000);
	if (by_signal) {
		pthread_kill(waiter, SIGUSR1);
	} else {
		semaphore_signal(timed);
	}
	usleep(2000 * 1000);
	semaphore_signal(untimed);
	return NULL;
}

int main(void) {
	struct sigaction action = { .sa_handler = on_signal };
	mach_timespec_t second = { 1, 0 };
	kern_return_t first[2];
	kern_return_t kr;

	sigaction(SIGUSR1, &action, NULL);
	waiter = pthread_self();
	if ((kr = semaphore_create(mach_task_self(), &timed, SYNC_POLICY_FIFO, 0)) != KERN_SUCCESS
			|| (kr = semaphore_create(mach_task_self(), &untimed, SYNC_POLICY_FIFO, 0)) != KERN_SUCCESS) {
		fail("semaphore_create", kr);
	}

	for (int by_signal = 0; by_signal < 2; by_signal++) {
		pthread_t thread;
		if (pthread_create(&thread, NULL, waker, by_signal ? &waiter : NULL) != 0) {
			fail("pthread_create", 0);
		}
		first[by_signal] = semaphore_timedwait(timed, second);
		kr = semaphore_wait(untimed);
		if (kr != KERN_SUCCESS) {
			fail(by_signal ? "untimed wait after an interrupted timed wait" : "untimed wait after a signalled timed wait", kr);
		}
		if (!by_signal && first[0] != KERN_SUCCESS) {
			fail("signalled timed wait", first[0]);
		}
		pthread_join(thread, NULL);
	}

	printf("PROBE-OK wait-timer-probe timed=0x%x,0x%x\n", first[0], first[1]);
	return 0;
}
