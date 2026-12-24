/*
 * START_AI_HEADER
 * MODULE: tests/src/gettimeofday-cost-probe.c
 * PURPOSE: what a million calls for the time cost in the guest: gettimeofday as a program asks the C library for the
 *   date, the system call with the third argument as mach_get_times passes it, and mach_absolute_time alone. A
 *   measurement to compare two trees by: it fails only when a call does.
 * INTERFACE: no arguments. One verdict line, exit 0 or 3:
 *   PROBE-OK gettimeofday-cost: 1000000 calls each: date <ms> ms, date and mach time <ms> ms, mach time alone <ms> ms
 *   PROBE-FAIL gettimeofday-cost: <n> calls failed
 * END_AI_HEADER
 */
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <unistd.h>

#define CALLS 1000000

/* START_ELAPSED */
static unsigned long long elapsed_ms(uint64_t from)
{
	uint64_t ticks = mach_absolute_time() - from;
	mach_timebase_info_data_t base;

	mach_timebase_info(&base);
	return ticks * base.numer / base.denom / 1000000;
}
/* END_ELAPSED */

/* START_MAIN */
int main(void)
{
	struct timeval tv = { 0, 0 };
	uint64_t mach = 0, from, last = 0;
	unsigned long long date, both, alone;
	long failed = 0;

	from = mach_absolute_time();
	for (int i = 0; i < CALLS; i++)
		failed += gettimeofday(&tv, NULL) != 0 || tv.tv_sec == 0;
	date = elapsed_ms(from);

	from = mach_absolute_time();
	for (int i = 0; i < CALLS; i++)
		failed += syscall(SYS_gettimeofday, &tv, NULL, &mach) != 0 || mach == 0;
	both = elapsed_ms(from);

	from = mach_absolute_time();
	for (int i = 0; i < CALLS; i++) {
		uint64_t now = mach_absolute_time();
		failed += now < last;
		last = now;
	}
	alone = elapsed_ms(from);

	if (failed) {
		printf("PROBE-FAIL gettimeofday-cost: %ld calls failed\n", failed);
		return 3;
	}
	printf("PROBE-OK gettimeofday-cost: %d calls each: date %llu ms, date and mach time %llu ms, mach time alone %llu ms\n",
		CALLS, date, both, alone);
	return 0;
}
/* END_MAIN */
