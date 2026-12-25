/* wait-timer-probe.c - a wait that ends before its timeout must not leave the timeout behind.
 *
 * START_AI_HEADER
 * MODULE: tests/src/wait-timer-probe.c
 * PURPOSE: catch a wait timeout left armed in darlingserver after the wait was over: it fired into the next wait of
 *   the same thread, and semaphore_wait(), which has no timeout, returned KERN_OPERATION_TIMED_OUT. And a timeout which
 *   the server drops: its deadline passes and the wait does not return.
 * INTERFACE: no arguments, about 8 s. Two rounds: a timed wait of 1 s is ended after 0.1 s by semaphore_signal, then by
 *   a signal handler; each is followed by an untimed wait that is signalled 2 s later. Then pairs of short timed waits
 *   with another thread arming short timeouts beside them, then pairs with a condition wait of the largest relative time
 *   entered after them. Prints one line, exit 0 or 3:
 *   PROBE-OK wait-timer-probe timed=<kr of the signalled wait>,<kr of the interrupted wait> late_ms=<worst lateness>
 *   PROBE-FAIL wait-timer-probe <which wait> kr=<kr>
 * END_AI_HEADER
 */
#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/semaphore.h>
#include <mach/task.h>

#define MS 1000000ull
/* a timed wait which has not returned this long after its deadline has lost it; a busy node is late by far less */
#define LOST_AFTER (5000 * MS)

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

/* a semaphore nobody signals: a wait on it ends by its timeout only */
static semaphore_t silent;
static uint64_t worst_lateness;

static uint64_t now_ns(void) {
	static mach_timebase_info_data_t base;
	if (base.denom == 0) {
		mach_timebase_info(&base);
	}
	return mach_absolute_time() * base.numer / base.denom;
}

/* sleeps in the host: a server timer armed to watch the others would bring a dropped one back with it */
static void pause_without_timer(uint64_t ns) {
	mach_timebase_info_data_t base;
	mach_timebase_info(&base);
	mach_wait_until(mach_absolute_time() + ns * base.denom / base.numer);
}

struct sleeper {
	unsigned int ms;
	pthread_t thread;
	_Atomic uint64_t deadline;
	_Atomic int done;
	kern_return_t kr;
};

static void* sleeper(void* arg) {
	struct sleeper* self = arg;
	mach_timespec_t timeout = { self->ms / 1000, (self->ms % 1000) * MS };
	atomic_store(&self->deadline, now_ns() + self->ms * MS);
	self->kr = semaphore_timedwait(silent, timeout);
	atomic_store(&self->done, 1);
	return NULL;
}

static void* churner(void* until) {
	mach_timespec_t short_one = { 0, MS };
	while (now_ns() < *(const uint64_t*)until) {
		semaphore_timedwait(silent, short_one);
	}
	return NULL;
}

static pthread_mutex_t endless_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t endless_cond = PTHREAD_COND_INITIALIZER;
static int endless_over;

/* the largest relative time there is: the server's deadline saturates, which means never */
static void* endless(void* unused) {
	const struct timespec longest = { LONG_MAX, 0 };
	int result = 0;
	(void)unused;
	pthread_mutex_lock(&endless_mutex);
	while (!endless_over && result == 0) {
		result = pthread_cond_timedwait_relative_np(&endless_cond, &endless_mutex, &longest);
	}
	pthread_mutex_unlock(&endless_mutex);
	return (void*)(intptr_t)result;
}

static void returns_by_its_deadline(struct sleeper* wait, const char* what) {
	while (!atomic_load(&wait->done)) {
		const uint64_t deadline = atomic_load(&wait->deadline);
		if (deadline != 0 && now_ns() > deadline + LOST_AFTER) {
			fail(what, 0);
		}
		pause_without_timer(5 * MS);
	}
	const uint64_t lateness = now_ns() - atomic_load(&wait->deadline);
	if ((int64_t)lateness > 0 && lateness > worst_lateness) {
		worst_lateness = lateness;
	}
	pthread_join(wait->thread, NULL);
	if (wait->kr != KERN_OPERATION_TIMED_OUT) {
		fail("the result of a timed wait nobody signals", wait->kr);
	}
}

/* two timed waits of ms and a little more; beside them either short timeouts for churn_ms, or a wait without end */
static void deadlines_round(unsigned int ms, unsigned int churn_ms, int with_endless) {
	struct sleeper waits[2] = { { .ms = ms }, { .ms = ms + 7 } };
	pthread_t other;
	uint64_t churn_until = now_ns() + churn_ms * MS;
	void* result = NULL;

	for (int i = 0; i < 2; i++) {
		if (pthread_create(&waits[i].thread, NULL, sleeper, &waits[i]) != 0) {
			fail("pthread_create", 0);
		}
	}
	if (with_endless) {
		/* after the two are armed: it is their deadlines the server must keep */
		pause_without_timer(100 * MS);
		endless_over = 0;
	}
	if (pthread_create(&other, NULL, with_endless ? endless : churner, with_endless ? NULL : &churn_until) != 0) {
		fail("pthread_create", 0);
	}
	for (int i = 0; i < 2; i++) {
		returns_by_its_deadline(&waits[i], with_endless ? "deadline passed and no return beside a wait without end"
				: "deadline passed and no return beside short timeouts");
	}
	if (with_endless) {
		pthread_mutex_lock(&endless_mutex);
		endless_over = 1;
		pthread_cond_signal(&endless_cond);
		pthread_mutex_unlock(&endless_mutex);
	}
	pthread_join(other, &result);
	if (result != NULL) {
		fail("a wait without end ran out", (kern_return_t)(intptr_t)result);
	}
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

	if ((kr = semaphore_create(mach_task_self(), &silent, SYNC_POLICY_FIFO, 0)) != KERN_SUCCESS) {
		fail("semaphore_create", kr);
	}
	for (unsigned int round = 0; round < 25; round++) {
		deadlines_round(30, 18 + round, 0);
	}
	for (int round = 0; round < 3; round++) {
		deadlines_round(500, 0, 1);
	}

	printf("PROBE-OK wait-timer-probe timed=0x%x,0x%x late_ms=%llu\n", first[0], first[1],
			(unsigned long long)(worst_lateness / MS));
	return 0;
}
