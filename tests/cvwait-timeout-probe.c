/*
 * cvwait-timeout-probe.c — evidence probe for psynch_cvwait timeout return.
 *
 * Purpose (no fix): show what pthread_cond_timedwait() returns when the
 * server-side psynch_cvwait times out (server maps THREAD_TIMED_OUT -> ETIMEDOUT=60
 * and returns it as the syscall error; guest sys_psynch_cvwait returns `ret ? ret : retval`).
 *
 * Expected output line (timeout path):
 *   cvwait-timeout rc=60 errno=0
 *
 * Build (Darwin/Mach-O guest, run under mldr):
 *   cc -static -O2 -Wall -o /tmp/s2-cvwait-probe tests/cvwait-timeout-probe.c
 * Run:
 *   <mldr> /tmp/s2-cvwait-probe
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

int main(void) {
	pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
	pthread_cond_t c = PTHREAD_COND_INITIALIZER;
	struct timespec ts;
	struct timeval tv;
	int rc;

	if (gettimeofday(&tv, NULL) != 0) {
		printf("gettimeofday failed errno=%d(%s)\n", errno, strerror(errno));
		return 2;
	}
	/* absolute timeout already in the past -> immediate timeout */
	ts.tv_sec = tv.tv_sec - 1;
	ts.tv_nsec = 0;

	rc = pthread_mutex_lock(&m);
	if (rc != 0) {
		printf("mutex_lock rc=%d\n", rc);
		return 2;
	}
	errno = 0;
	rc = pthread_cond_timedwait(&c, &m, &ts);
	printf("cvwait-timeout rc=%d errno=%d(%s)\n", rc, errno, strerror(errno));
	pthread_mutex_unlock(&m);
	return 0;
}
