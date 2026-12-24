/* thread-create-wait-probe.c - the creator of a thread sleeps until the thread runs.
 *
 * START_AI_HEADER
 * MODULE: tests/src/thread-create-wait-probe.c
 * PURPOSE: pthread_create() returns when the new thread is known to the server, which takes some exchanges with it.
 *   The creator must sleep meanwhile. Spinning on sched_yield() it gave up the processor hundreds of times for each
 *   thread and took a processor from the server and from the new thread.
 *   switches: voluntary context switches of the process for each thread made and joined. A sleep for each exchange and
 *   for each wait is a few of them, whatever the load of the host.
 *   ran: every thread ran, and got its own argument.
 * INTERFACE: no arguments. One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK thread-create-wait: all checks
 *   PROBE-FAIL thread-create-wait: <n> checks failed
 * END_AI_HEADER
 */
#include <pthread.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/time.h>

#define THREADS 200
#define SWITCHES 40

static int ran[THREADS];

static void *mark(void *arg)
{
	*(int *)arg += 1;
	return arg;
}

int main(void)
{
	struct rusage before, after;
	int failed = 0, once = 0;

	getrusage(RUSAGE_SELF, &before);
	for (int i = 0; i < THREADS; i++) {
		pthread_t t;
		void *answer = 0;
		if (pthread_create(&t, 0, mark, &ran[i]) != 0 || pthread_join(t, &answer) != 0) {
			printf("PROBE-FAIL thread-create-wait: no thread %d\n", i);
			return 3;
		}
		once += ran[i] == 1 && answer == &ran[i];
	}
	getrusage(RUSAGE_SELF, &after);

	long each = (after.ru_nvcsw - before.ru_nvcsw) / THREADS;
	long long used = (after.ru_utime.tv_sec + after.ru_stime.tv_sec - before.ru_utime.tv_sec - before.ru_stime.tv_sec)
		* 1000000LL + after.ru_utime.tv_usec + after.ru_stime.tv_usec - before.ru_utime.tv_usec - before.ru_stime.tv_usec;

	/* none at all is a getrusage() that does not count, not a thread made without a wait */
	int ok = each > 0 && each <= SWITCHES;
	failed += !ok;
	printf("%s switches: %ld for each thread, limit %d, %lld us of processor\n", ok ? "ok" : "FAILED", each, SWITCHES,
		used / THREADS);
	ok = once == THREADS;
	failed += !ok;
	printf("%s ran: %d of %d\n", ok ? "ok" : "FAILED", once, THREADS);

	if (failed) {
		printf("PROBE-FAIL thread-create-wait: %d checks failed\n", failed);
		return 3;
	}
	puts("PROBE-OK thread-create-wait: all checks");
	return 0;
}
