/* host-meter.c - how much of its processor the machine gets while probes run.
 *
 * START_AI_HEADER
 * MODULE: build-freebsd/host-meter.c
 * PURPOSE: on a virtual machine whose hypervisor takes the processor away, probes miss their time limits. The kernel is
 *   not told: the time taken away counts as time of the thread that was running, so no clock and no kern.cp_times shows
 *   it. A fixed amount of work that takes longer does.
 * INTERFACE: host-meter <seconds>. Every 100 ms a line "<seconds of the day> <ms the work took> <ms it woke late>" on
 *   stdout. The time of the work is processor time of the thread, so the machine's own load does not lengthen it, and
 *   the work follows a warm-up, so a processor woken from idle does not read as a slow one. Ends after the given time
 *   or when its parent is gone.
 * END_AI_HEADER
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define PERIOD_MS 100
#define WORK_STEPS 1000000
#define WARM_UP_STEPS (3 * WORK_STEPS)

static double milliseconds(clockid_t clock) {
	struct timespec now;

	clock_gettime(clock, &now);
	return (double)now.tv_sec * 1e3 + (double)now.tv_nsec / 1e6;
}

/* xorshift: every step needs the one before it, so the compiler cannot shorten the loop */
static uint64_t work(uint64_t state, long steps) {
	long i;

	for (i = 0; i < steps; i++) {
		state ^= state << 13;
		state ^= state >> 7;
		state ^= state << 17;
	}
	return state;
}

int main(int argc, char** argv) {
	const pid_t parent = getppid();
	const double until = milliseconds(CLOCK_MONOTONIC) + (argc > 1 ? atof(argv[1]) : 60) * 1e3;
	double next = milliseconds(CLOCK_MONOTONIC);
	volatile uint64_t state = 1;

	setvbuf(stdout, NULL, _IOLBF, 0);
	while (next < until && getppid() == parent) {
		struct timespec at;
		double late, before, took;

		next += PERIOD_MS;
		at.tv_sec = (time_t)(next / 1e3);
		at.tv_nsec = (long)((next - (double)at.tv_sec * 1e3) * 1e6);
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL);
		late = milliseconds(CLOCK_MONOTONIC) - next;
		state = work(state, WARM_UP_STEPS);
		before = milliseconds(CLOCK_THREAD_CPUTIME_ID);
		state = work(state, WORK_STEPS);
		took = milliseconds(CLOCK_THREAD_CPUTIME_ID) - before;
		printf("%.3f %.3f %.3f\n", milliseconds(CLOCK_REALTIME) / 1e3, took, late);
		/* a stall longer than the period is one late line, not a burst of lines that catch up */
		if (milliseconds(CLOCK_MONOTONIC) > next + PERIOD_MS)
			next = milliseconds(CLOCK_MONOTONIC);
	}
	return 0;
}
