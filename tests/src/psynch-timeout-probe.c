/* psynch-timeout-probe: a wait on a condition variable whose time is up.
 *
 *   absolute, relative   nobody signals: every wait answers ETIMEDOUT, not before its deadline, and with one call
 *   beside a waiter      waits time out next to a thread that waits without a limit; one signal still wakes that thread
 *   signalled            a signal inside the limit is a success, and the wait after it times out again
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define LIMIT_MS 20
#define ROUNDS 20

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int waiting, released, woken;
static int bad;

static long long now_us(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1000000LL + tv.tv_usec;
}

static int wait_ms(int relative, int ms)
{
	struct timespec ts;
	if (relative) {
		ts.tv_sec = ms / 1000;
		ts.tv_nsec = ms % 1000 * 1000000L;
		return pthread_cond_timedwait_relative_np(&cond, &mutex, &ts);
	}
	long long end = now_us() + ms * 1000LL;
	ts.tv_sec = end / 1000000;
	ts.tv_nsec = end % 1000000 * 1000;
	return pthread_cond_timedwait(&cond, &mutex, &ts);
}

static void check(const char *name, int wrong, int of)
{
	printf("PSYNCH-TIMEOUT %s wrong=%d of=%d\n", name, wrong, of);
	if (wrong)
		bad++;
}

/* waits nobody signals: how many were answered with anything but ETIMEDOUT, or too early */
static int expired(int relative, int rounds)
{
	int wrong = 0, shown = 0;
	pthread_mutex_lock(&mutex);
	for (int i = 0; i < rounds; i++) {
		long long start = now_us();
		int rc = wait_ms(relative, LIMIT_MS);
		long long took = now_us() - start;
		/* a tenth of the limit is left to the two clocks */
		if (rc == ETIMEDOUT && took >= LIMIT_MS * 900LL)
			continue;
		wrong++;
		if (shown++ < 3)
			printf("  round %d rc=%d (%s) after %lld us\n", i, rc, strerror(rc), took);
	}
	pthread_mutex_unlock(&mutex);
	return wrong;
}

static void *patient(void *unused)
{
	pthread_mutex_lock(&mutex);
	waiting = 1;
	while (!released)
		pthread_cond_wait(&cond, &mutex);
	woken = 1;
	pthread_mutex_unlock(&mutex);
	return NULL;
}

static int beside_waiter(void)
{
	pthread_t thread;
	int ready = 0, done = 0;

	waiting = released = woken = 0;
	if (pthread_create(&thread, NULL, patient, NULL) != 0)
		return 1;
	while (!ready) {
		usleep(1000);
		pthread_mutex_lock(&mutex);
		ready = waiting;
		pthread_mutex_unlock(&mutex);
	}
	int wrong = expired(1, 3) + expired(0, 3);
	pthread_mutex_lock(&mutex);
	released = 1;
	pthread_cond_signal(&cond);
	pthread_mutex_unlock(&mutex);
	for (int i = 0; i < 2000 && !done; i++) {
		usleep(1000);
		pthread_mutex_lock(&mutex);
		done = woken;
		pthread_mutex_unlock(&mutex);
	}
	if (!done) {
		/* a thread nobody can wake must not hold the verdict back */
		printf("  the signal after the timeouts woke nobody\n");
		pthread_detach(thread);
		return wrong + 1;
	}
	pthread_join(thread, NULL);
	return wrong;
}

static void *signaller(void *unused)
{
	usleep(LIMIT_MS * 1000);
	pthread_mutex_lock(&mutex);
	released = 1;
	pthread_cond_signal(&cond);
	pthread_mutex_unlock(&mutex);
	return NULL;
}

static int signalled(void)
{
	pthread_t thread;
	int rc = 0;

	pthread_mutex_lock(&mutex);
	released = 0;
	if (pthread_create(&thread, NULL, signaller, NULL) != 0) {
		pthread_mutex_unlock(&mutex);
		return 1;
	}
	while (!released && rc == 0)
		rc = wait_ms(1, 5000);
	pthread_mutex_unlock(&mutex);
	pthread_join(thread, NULL);
	if (rc != 0)
		printf("  a signalled wait answered %d (%s)\n", rc, strerror(rc));
	return (rc != 0) + expired(1, 1);
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	check("absolute", expired(0, ROUNDS), ROUNDS);
	check("relative", expired(1, ROUNDS), ROUNDS);

	int wrong = 0;
	for (int i = 0; i < ROUNDS / 2 && !wrong; i++)
		wrong = beside_waiter();
	check("beside-a-waiter", wrong, ROUNDS / 2);

	wrong = 0;
	for (int i = 0; i < ROUNDS; i++)
		wrong += signalled();
	check("signalled", wrong, ROUNDS);

	printf(bad ? "PROBE-FAIL bad=%d\n" : "PROBE-OK bad=%d\n", bad);
	return bad != 0;
}
