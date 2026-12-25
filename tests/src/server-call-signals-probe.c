/*
 * server-call-signals-probe: what a server call of the guest costs the process in signals. A system call of the guest is
 * a signal, so a call has the two of its send and its receive; one which also asks for its ids and holds its signals by
 * system calls takes six. getppid(), one system call, shows that ru_nsignals counts them. The hold of a call is checked
 * by what it leaves: the signal mask is the one from before the calls, first empty and then with SIGUSR1 alone.
 * One verdict line, exit 0 or 3:
 *   PROBE-OK server-call-signals: <n> signals in <calls> server calls, <n> in as many getppid(), masks kept
 *   PROBE-FAIL server-call-signals: ...
 */
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <sys/resource.h>
#include <unistd.h>

#define CALLS 5000

static long counted(void)
{
	struct rusage usage;

	return getrusage(RUSAGE_SELF, &usage) == 0 ? usage.ru_nsignals : -1;
}

static sigset_t mask_now(void)
{
	sigset_t mask = 0;

	pthread_sigmask(SIG_BLOCK, NULL, &mask);
	return mask;
}

int main(void)
{
	semaphore_t semaphore;
	sigset_t mask, own;
	long before, traps, calls;
	int failed = 0, changed = 0;

	if (semaphore_create(mach_task_self(), &semaphore, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) {
		printf("PROBE-FAIL server-call-signals: no semaphore\n");
		return 3;
	}

	before = counted();
	for (int i = 0; i < CALLS; i++)
		getppid();
	traps = counted() - before;

	sigemptyset(&own);
	pthread_sigmask(SIG_SETMASK, &own, NULL);
	mask = mask_now();
	before = counted();
	for (int i = 0; i < CALLS; i++)
		failed += semaphore_signal(semaphore) != KERN_SUCCESS;
	calls = counted() - before;
	changed += mask_now() != mask;

	sigaddset(&own, SIGUSR1);
	pthread_sigmask(SIG_BLOCK, &own, NULL);
	mask = mask_now();
	for (int i = 0; i < CALLS; i++)
		failed += semaphore_signal(semaphore) != KERN_SUCCESS;
	changed += mask_now() != mask || !sigismember(&mask, SIGUSR1);

	/* two signals a call, with room for what else reaches the process: a third per call is one trap too many */
	if (failed || changed || traps < CALLS || calls > CALLS * 5L / 2) {
		printf("PROBE-FAIL server-call-signals: %ld signals in %d server calls, %ld in as many getppid(), "
			"%d calls failed, %d masks changed\n", calls, CALLS, traps, failed, changed);
		return 3;
	}
	printf("PROBE-OK server-call-signals: %ld signals in %d server calls, %ld in as many getppid(), masks kept\n",
		calls, CALLS, traps);
	return 0;
}
