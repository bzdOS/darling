/*
 * START_AI_HEADER
 * MODULE: tests/src/host-call-cost-probe.c
 * PURPOSE: what one call costs in the guest, for the calls a busy process makes without end: the clocks, getpid, a
 *   one-byte read, a mach_msg poll, against an empty function and pthread_self, which never leave the process. The
 *   clocks must not leave it either: each has to cost less than half of a read, which always does. The monotonic
 *   clock is read for long enough to cross second boundaries and must never step backward.
 * INTERFACE: no arguments. A line per case, then one verdict line, exit 0 or 3:
 *   PROBE-DETAIL host-call-cost: <case> ns <per call> calls <n>
 *   PROBE-OK host-call-cost: ns per call: <case> <ns>, ...; monotonic backward steps <n>
 *   PROBE-FAIL host-call-cost: <case>: <n> of <m> calls failed
 *   PROBE-FAIL host-call-cost: <case> <ns> ns against <ns> ns of a read: it enters the kernel
 *   PROBE-FAIL host-call-cost: monotonic clock stepped backward <n> times
 * END_AI_HEADER
 */
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define BATCH 1000
#define CASE_MS 500
#define MONOTONIC_MS 2500

static int null_fd = -1;
static mach_port_t port = MACH_PORT_NULL;
static uint64_t last_monotonic;
static long backward;

/* START_CASES
 * contract: one call of the kind measured; 0 when it answered as it must. */
static int call_nothing(void)
{
	return 0;
}

static int call_pthread_self(void)
{
	return pthread_self() == NULL;
}

static int call_mach_time(void)
{
	return mach_absolute_time() == 0;
}

static int call_gettimeofday(void)
{
	struct timeval tv = { 0, 0 };

	return gettimeofday(&tv, NULL) != 0 || tv.tv_sec == 0;
}

static int call_monotonic(void)
{
	struct timespec ts;
	uint64_t now;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 1;
	now = (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
	backward += now < last_monotonic;
	last_monotonic = now;
	return 0;
}

static int call_thread_time(void)
{
	struct timespec ts;

	return clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0;
}

static int call_getpid(void)
{
	return getpid() <= 0;
}

static int call_read_null(void)
{
	char byte;

	return read(null_fd, &byte, 1) != 0;
}

static int call_mach_poll(void)
{
	struct {
		mach_msg_header_t header;
		char room[64];
	} message;

	return mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(message), port, 0,
		MACH_PORT_NULL) != MACH_RCV_TIMED_OUT;
}
/* END_CASES */

/* START_MEASURE
 * contract: calls the case in batches for at least span_ms; nanoseconds per call, the calls made and those
 * that failed. */
static double measure(int (*volatile call)(void), unsigned span_ms, long *calls, long *failed)
{
	mach_timebase_info_data_t base;
	uint64_t span, from, spent;

	mach_timebase_info(&base);
	span = (uint64_t)span_ms * 1000000 * base.denom / base.numer;
	*calls = 0;
	*failed = 0;
	from = mach_absolute_time();
	do {
		for (int i = 0; i < BATCH; i++)
			*failed += call() != 0;
		*calls += BATCH;
		spent = mach_absolute_time() - from;
	} while (spent < span);

	return (double)spent * base.numer / base.denom / *calls;
}
/* END_MEASURE */

/* START_MAIN */
int main(void)
{
	static const struct {
		const char *name;
		int (*call)(void);
		unsigned span_ms;
	} cases[] = {
		{ "empty_function", call_nothing, CASE_MS },
		{ "pthread_self", call_pthread_self, CASE_MS },
		{ "mach_absolute_time", call_mach_time, CASE_MS },
		{ "gettimeofday", call_gettimeofday, CASE_MS },
		{ "clock_monotonic", call_monotonic, MONOTONIC_MS },
		{ "clock_thread_cputime", call_thread_time, CASE_MS },
		{ "getpid", call_getpid, CASE_MS },
		{ "read_dev_null", call_read_null, CASE_MS },
		{ "mach_msg_poll", call_mach_poll, CASE_MS },
	};
	enum { CASES = sizeof(cases) / sizeof(cases[0]) };
	double ns[CASES];
	long calls, failed;

	null_fd = open("/dev/null", O_RDONLY);
	if (null_fd < 0 || mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS) {
		printf("PROBE-FAIL host-call-cost: setup\n");
		return 3;
	}

	for (int i = 0; i < CASES; i++) {
		ns[i] = measure(cases[i].call, cases[i].span_ms, &calls, &failed);
		printf("PROBE-DETAIL host-call-cost: %s ns %.1f calls %ld\n", cases[i].name, ns[i], calls);
		if (failed) {
			printf("PROBE-FAIL host-call-cost: %s: %ld of %ld calls failed\n", cases[i].name, failed, calls);
			return 3;
		}
	}

	/* cases 2..4 are the clocks, 7 is the read */
	for (int i = 2; i <= 4; i++) {
		if (ns[i] * 2 >= ns[7]) {
			printf("PROBE-FAIL host-call-cost: %s %.1f ns against %.1f ns of a read: it enters the kernel\n",
				cases[i].name, ns[i], ns[7]);
			return 3;
		}
	}
	if (backward != 0) {
		printf("PROBE-FAIL host-call-cost: monotonic clock stepped backward %ld times\n", backward);
		return 3;
	}

	printf("PROBE-OK host-call-cost: ns per call:");
	for (int i = 0; i < CASES; i++)
		printf(" %s %.1f,", cases[i].name, ns[i]);
	printf(" monotonic backward steps %ld\n", backward);
	return 0;
}
/* END_MAIN */
