/*
 * Minimal guest probe for mldr timerfd ABSTIME clock handling.
 *
 * The probe arms a CLOCK_MONOTONIC timerfd with TFD_TIMER_ABSTIME set to
 * (CLOCK_MONOTONIC now + 2s). A correct implementation fires after ~2s.
 * The buggy mldr trap converts the absolute deadline by subtracting
 * CLOCK_REALTIME "now" instead of CLOCK_MONOTONIC "now"; because a
 * monotonic uptime value is far below the realtime epoch value, the delta
 * becomes negative, gets clamped to 1ns, and the timer fires immediately.
 *
 * Expected output (correct):  RESULT=OK elapsed_ms>=1500 fired_after_deadline
 * Expected output (buggy):    RESULT=BAD elapsed_ms<500 fired_immediately
 */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static int64_t diff_ms(struct timespec a, struct timespec b)
{
	return (int64_t)(b.tv_sec - a.tv_sec) * 1000 +
	       (b.tv_nsec - a.tv_nsec) / 1000000;
}

int main(void)
{
	int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (fd < 0) {
		printf("RESULT=ERR timerfd_create errno=%d (%s)\n", errno, strerror(errno));
		return 2;
	}

	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
		printf("RESULT=ERR clock_gettime errno=%d (%s)\n", errno, strerror(errno));
		return 2;
	}

	struct itimerspec its;
	memset(&its, 0, sizeof(its));
	its.it_value.tv_sec = now.tv_sec + 2;
	its.it_value.tv_nsec = now.tv_nsec;

	if (timerfd_settime(fd, TFD_TIMER_ABSTIME, &its, NULL) != 0) {
		printf("RESULT=ERR timerfd_settime errno=%d (%s)\n", errno, strerror(errno));
		return 2;
	}

	struct timespec start = now;
	uint64_t expirations = 0;
	int fired_immediately = 0;

	/* Poll for 500ms; a correct 2s absolute timer must not fire in this window. */
	for (int i = 0; i < 50; i++) {
		ssize_t n = read(fd, &expirations, sizeof(expirations));
		if (n == (ssize_t)sizeof(expirations)) {
			fired_immediately = 1;
			break;
		}
		if (n < 0 && errno != EAGAIN) {
			printf("RESULT=ERR read errno=%d (%s)\n", errno, strerror(errno));
			return 2;
		}
		struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000 };
		nanosleep(&ts, NULL);
	}

	struct timespec after;
	clock_gettime(CLOCK_MONOTONIC, &after);
	int64_t elapsed = diff_ms(start, after);

	if (fired_immediately) {
		printf("RESULT=BAD elapsed_ms=%" PRId64 " fired_immediately expirations=%" PRIu64 "\n",
		       elapsed, expirations);
		return 1;
	}

	/* Wait for the remaining time up to ~3s total. */
	for (int i = 0; i < 300; i++) {
		ssize_t n = read(fd, &expirations, sizeof(expirations));
		if (n == (ssize_t)sizeof(expirations)) {
			clock_gettime(CLOCK_MONOTONIC, &after);
			elapsed = diff_ms(start, after);
			printf("RESULT=OK elapsed_ms=%" PRId64 " fired_after_deadline expirations=%" PRIu64 "\n",
			       elapsed, expirations);
			return 0;
		}
		if (n < 0 && errno != EAGAIN) {
			printf("RESULT=ERR read errno=%d (%s)\n", errno, strerror(errno));
			return 2;
		}
		struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000 };
		nanosleep(&ts, NULL);
	}

	clock_gettime(CLOCK_MONOTONIC, &after);
	elapsed = diff_ms(start, after);
	printf("RESULT=BAD elapsed_ms=%" PRId64 " never_fired\n", elapsed);
	return 1;
}
