/* cvwait-timeout-probe.c - what does pthread_cond_timedwait return when its psynch_cvwait wait times out?
 * One mutex (default initializer => psynch, not ulock) + one condvar nobody signals, an absolute realtime
 * deadline CVWAIT_TMO_MS (default 300) ahead. The waiter must block until the kernel-side timeout fires -
 * elapsed_ms proves the deadline really passed - and then report the return code libpthread produced.
 * Reading under test: the server issues +60 (ETIMEDOUT) on THREAD_TIMED_OUT, the guest's psynch wrapper
 * only rejects ret < 0, the DARLING syscall stub only sends rax in [-4095,-1] to cerror, and libpthread's
 * updateval != -1 branch is a "Successful wait", so rc would be 0 while the wait did time out.
 * Prints exactly one line:
 *   CVWAIT-TIMEOUT-PROBE rc=%d errno=%d elapsed_ms=%ld timeout_ms=%d verdict=%s
 * verdict = timeout-taken-as-success (rc==0 and the deadline elapsed) | rc-is-ETIMEDOUT (rc==60) | other
 * Expected under the reading above:
 *   CVWAIT-TIMEOUT-PROBE rc=0 errno=0 elapsed_ms=~300 timeout_ms=300 verdict=timeout-taken-as-success */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;

static long mono_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

int main(void) {
	setbuf(stdout, NULL);
	const char* env = getenv("CVWAIT_TMO_MS");
	int timeout_ms = (env && *env) ? atoi(env) : 300;
	if (timeout_ms < 1 || timeout_ms > 60000) timeout_ms = 300;

	struct timespec abs;
	clock_gettime(CLOCK_REALTIME, &abs);
	abs.tv_sec += timeout_ms / 1000;
	abs.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
	if (abs.tv_nsec >= 1000000000L) {
		abs.tv_sec += 1;
		abs.tv_nsec -= 1000000000L;
	}

	pthread_mutex_lock(&mx);
	errno = 0;
	long t0 = mono_ms();
	int rc = pthread_cond_timedwait(&cv, &mx, &abs);
	int err = errno;
	long elapsed = mono_ms() - t0;
	pthread_mutex_unlock(&mx);

	const char* verdict;
	if (rc == 0 && elapsed >= (long)timeout_ms - 50)
		verdict = "timeout-taken-as-success";
	else if (rc == ETIMEDOUT)
		verdict = "rc-is-ETIMEDOUT";
	else
		verdict = "other";

	printf("CVWAIT-TIMEOUT-PROBE rc=%d errno=%d elapsed_ms=%ld timeout_ms=%d verdict=%s\n",
		rc, err, elapsed, timeout_ms, verdict);
	return 0;
}
