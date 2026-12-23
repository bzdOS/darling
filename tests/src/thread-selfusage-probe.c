/* thread-selfusage-probe.c - the CPU time of a thread is real, and a MAC policy that is not there says so.
 *
 * START_AI_HEADER
 * MODULE: tests/src/thread-selfusage-probe.c
 * PURPOSE: thread_selfusage (XNU bsd/kern/kern_resource.c), reached through clock_gettime_nsec_np
 *   (CLOCK_THREAD_CPUTIME_ID), and __mac_syscall (XNU security/mac_base.c). The thread clock must advance while the
 *   thread computes, stand nearly still while it sleeps and count one thread only. A request to a MAC policy that is
 *   not registered answers ENOPOLICY.
 * INTERFACE: no arguments. One line per failed check, then one verdict line, exit 0 or 3:
 *   PROBE-OK thread-selfusage: all checks
 *   PROBE-FAIL thread-selfusage: <n> of <m> checks
 * END_AI_HEADER
 */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NAME "thread-selfusage"
#define MSEC 1000000ull
#define BUSY_NS (200 * MSEC)
#define GIVE_UP_NS (10000 * MSEC)

extern int __mac_syscall(const char* policy, int call, void* arg);

static int checks;
static int failures;

/* START_CHECKS */
static void check(int ok, const char* what, unsigned long long value) {
	checks++;
	if (ok)
		return;
	failures++;
	printf("  failed: %s (value %llu, errno %d)\n", what, value, errno);
}

static uint64_t thread_ns(void) {
	return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
}

static uint64_t wall_ns(void) {
	return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

/* compute until the thread clock has moved by ns; the wall clock bounds a thread clock that does not move */
static uint64_t burn(uint64_t ns) {
	uint64_t start = thread_ns();
	uint64_t wall = wall_ns();
	uint64_t now = start;
	volatile unsigned int sink = 0;

	while (now - start < ns && wall_ns() - wall < GIVE_UP_NS) {
		for (unsigned int i = 0; i < 100000; i++)
			sink += i;
		now = thread_ns();
	}
	return now - start;
}
/* END_CHECKS */

/* START_THREAD_CLOCK */
static void* other_thread(void* result) {
	*(uint64_t*)result = thread_ns();
	return NULL;
}

static void thread_clock(void) {
	uint64_t before, after, wall, used, fresh = ~0ull;
	pthread_t thread;
	struct timespec ts;

	errno = 0;
	before = thread_ns();
	check(before != 0 && before != ~0ull, "the thread clock reads", before);

	wall = wall_ns();
	used = burn(BUSY_NS);
	wall = wall_ns() - wall;
	check(used >= BUSY_NS, "the thread clock advances while the thread computes", used);
	/* one thread cannot use more CPU time than has passed; the margin is for clock granularity */
	check(used <= wall + 50 * MSEC, "the thread clock is not ahead of the wall clock", used);

	before = thread_ns();
	usleep(300000);
	after = thread_ns();
	check(after >= before && after - before < 100 * MSEC, "the thread clock stands while the thread sleeps",
		after - before);

	errno = 0;
	check(clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0, "clock_gettime of the thread clock", 0);
	check((uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec >= after, "clock_gettime agrees", ts.tv_sec);

	check(pthread_create(&thread, NULL, other_thread, &fresh) == 0, "pthread_create", 0);
	check(pthread_join(thread, NULL) == 0, "pthread_join", 0);
	/* this thread has used more than BUSY_NS, a new one next to nothing */
	check(fresh < BUSY_NS / 2, "a new thread has its own clock", fresh);
}
/* END_THREAD_CLOCK */

/* START_MAC_POLICY */
static void mac_policy(void) {
	char name[64];
	int result;

	errno = 0;
	result = __mac_syscall("AMFI", 0x60, name);
	check(result == -1 && errno == ENOPOLICY, "AMFI is not registered", (unsigned long long)result);

	errno = 0;
	result = __mac_syscall("NoSuchPolicy", 0, NULL);
	check(result == -1 && errno == ENOPOLICY, "an unknown policy is not registered", (unsigned long long)result);

	errno = 0;
	result = __mac_syscall(NULL, 0, NULL);
	check(result == -1 && errno == EFAULT, "a null policy name faults", (unsigned long long)result);

	memset(name, 'x', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	errno = 0;
	result = __mac_syscall(name, 0, NULL);
	check(result == -1 && errno == ENAMETOOLONG, "a name that does not fit is too long", (unsigned long long)result);
}
/* END_MAC_POLICY */

int main(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);

	thread_clock();
	mac_policy();

	if (failures) {
		printf("PROBE-FAIL " NAME ": %d of %d checks\n", failures, checks);
		return 3;
	}
	printf("PROBE-OK " NAME ": all checks\n");
	return 0;
}
