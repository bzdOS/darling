/*
 * ulock-spin-probe.c - can a lock wait turn into a loop without progress, and what does a lock cost?
 *
 * Three phases, each bounded in time:
 *   1. cost of an uncontended os_unfair_lock lock/unlock pair in a multithreaded process
 *      (a system call per operation, such as a trace write, shows up here);
 *   2. workers contend one os_unfair_lock while another thread interrupts them with
 *      thread_suspend/thread_resume and SIGUSR1;
 *   3. __ulock_wait/__ulock_wake rounds under the same interruptions: lost wakeups and the
 *      number of returns a waiter gets while its word has not changed.
 * One line: PROBE-OK ... (exit 0) or PROBE-FAIL ... (exit 3).  PROBE_LIMIT_US overrides the cost limit.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <pthread.h>
#include <dlfcn.h>
#include <os/lock.h>
#include <mach/mach.h>

#define UL_COMPARE_AND_WAIT 1
#define ULF_WAKE_ALL        0x00000100
#define ULF_NO_ERRNO        0x01000000
extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout_us);
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);

#define WORKERS    6
#define PAIRS      2000
#define PHASE_NS   (8ull * 1000000000ull)
#define SPIN_LIMIT 10000
#define STALL_SEC  20

typedef void (*lock_fn)(os_unfair_lock_t);
static lock_fn p_lock, p_unlock;
static os_unfair_lock g_lock = OS_UNFAIR_LOCK_INIT;

static volatile uint64_t g_progress;
static volatile int g_phase, g_stop, g_interrupt;
static pthread_t g_worker[WORKERS];

static volatile uint64_t g_counter;          /* protected by g_lock */
static volatile uint64_t g_own[WORKERS];

static volatile uint32_t g_gen;
static volatile uint64_t g_changed_ns;
static volatile int g_acks, g_lost, g_spin, g_badret;
static volatile uint64_t g_eintr, g_suspends, g_signals;

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void on_usr1(int sig) { (void)sig; }

/* START_PROBE_WATCHDOG */
static void *watchdog(void *arg)
{
	uint64_t last = 0;
	int quiet = 0;

	(void)arg;
	for (;;) {
		sleep(1);
		if (g_progress != last) {
			last = g_progress;
			quiet = 0;
		} else if (++quiet >= STALL_SEC) {
			printf("PROBE-FAIL timeout ulock-spin-probe reason=no-progress phase=%d progress=%llu\n",
				g_phase, (unsigned long long)last);
			fflush(stdout);
			_exit(3);
		}
	}
	return NULL;
}
/* END_PROBE_WATCHDOG */

/* START_PROBE_INTERRUPTER */
static void *interrupter(void *arg)
{
	unsigned i = 0;

	(void)arg;
	while (g_interrupt) {
		pthread_t t = g_worker[i++ % WORKERS];
		mach_port_t port = pthread_mach_thread_np(t);

		if (thread_suspend(port) == KERN_SUCCESS) {
			thread_resume(port);
			g_suspends++;
		}
		if (pthread_kill(t, SIGUSR1) == 0)
			g_signals++;
		usleep(1000);
	}
	return NULL;
}
/* END_PROBE_INTERRUPTER */

static void *contender(void *arg)
{
	int i = (int)(intptr_t)arg;

	while (!g_stop) {
		p_lock(&g_lock);
		g_counter++;
		p_unlock(&g_lock);
		g_own[i]++;
		__sync_fetch_and_add(&g_progress, 1);
	}
	return NULL;
}

/* START_PROBE_WAITER */
static void *waiter(void *arg)
{
	uint32_t seen = 0;
	uint64_t idle = 0;

	(void)arg;
	while (!g_stop) {
		if (g_gen != seen) {
			seen = g_gen;
			idle = 0;
			__sync_fetch_and_add(&g_acks, 1);
			__sync_fetch_and_add(&g_progress, 1);
			continue;
		}

		int rc = __ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, (void *)&g_gen, seen, 2000000);

		if (rc == -EINTR) {
			__sync_fetch_and_add(&g_eintr, 1);
		} else if (rc == -ETIMEDOUT) {
			/* the word changed long ago and the wake never arrived */
			if (g_gen != seen && now_ns() - g_changed_ns > 1000000000ull)
				g_lost = 1;
		} else if (rc < 0 && rc != -EFAULT) {
			g_badret = -rc;
			break;
		}
		if (rc != -ETIMEDOUT && g_gen == seen && ++idle > SPIN_LIMIT) {
			g_spin = 1;
			break;
		}
	}
	return NULL;
}
/* END_PROBE_WAITER */

static void start_workers(void *(*fn)(void *), pthread_t *intr)
{
	int i;

	g_stop = 0;
	for (i = 0; i < WORKERS; i++)
		pthread_create(&g_worker[i], NULL, fn, (void *)(intptr_t)i);
	g_interrupt = 1;
	pthread_create(intr, NULL, interrupter, NULL);
}

static void join_workers(void)
{
	int i;

	for (i = 0; i < WORKERS; i++)
		pthread_join(g_worker[i], NULL);
}

int main(void)
{
	const char *env = getenv("PROBE_LIMIT_US");
	double limit_us = env ? atof(env) : 20.0;
	double pair_us;
	uint64_t t0, end, incs = 0, rounds = 0;
	const char *reason = NULL;
	struct sigaction sa = { 0 };
	pthread_t dog, intr;
	void *h;
	int i;

	/* the real library: libSystem may bind these names to empty weak stubs */
	h = dlopen("/usr/lib/system/libsystem_platform.dylib", RTLD_NOW);
	p_lock = h ? (lock_fn)dlsym(h, "os_unfair_lock_lock") : NULL;
	p_unlock = h ? (lock_fn)dlsym(h, "os_unfair_lock_unlock") : NULL;
	if (!p_lock || !p_unlock) {
		printf("PROBE-FAIL ulock-spin-probe reason=dlsym\n");
		return 3;
	}

	sa.sa_handler = on_usr1;
	sigaction(SIGUSR1, &sa, NULL);
	pthread_create(&dog, NULL, watchdog, NULL);

	g_phase = 1;
	t0 = now_ns();
	for (i = 0; i < PAIRS; i++) {
		p_lock(&g_lock);
		p_unlock(&g_lock);
		__sync_fetch_and_add(&g_progress, 1);
	}
	pair_us = (double)(now_ns() - t0) / 1000.0 / PAIRS;

	g_phase = 2;
	start_workers(contender, &intr);
	usleep((useconds_t)(PHASE_NS / 1000));
	g_interrupt = 0;
	pthread_join(intr, NULL);
	g_stop = 1;
	join_workers();
	for (i = 0; i < WORKERS; i++)
		incs += g_own[i];

	g_phase = 3;
	start_workers(waiter, &intr);
	end = now_ns() + PHASE_NS;
	while (now_ns() < end && !g_lost && !g_spin && !g_badret) {
		g_acks = 0;
		g_changed_ns = now_ns();
		__sync_fetch_and_add(&g_gen, 1);
		__ulock_wake(UL_COMPARE_AND_WAIT | ULF_WAKE_ALL | ULF_NO_ERRNO, (void *)&g_gen, 0);
		while (g_acks < WORKERS && !g_lost && !g_spin && !g_badret)
			usleep(200);
		rounds++;
	}
	g_interrupt = 0;
	pthread_join(intr, NULL);
	g_stop = 1;
	__sync_fetch_and_add(&g_gen, 1);
	__ulock_wake(UL_COMPARE_AND_WAIT | ULF_WAKE_ALL | ULF_NO_ERRNO, (void *)&g_gen, 0);
	join_workers();

	if (g_spin) reason = "spin";
	else if (g_lost) reason = "lost-wake";
	else if (g_badret) reason = "bad-return";
	else if (incs == 0 || g_counter != incs) reason = "exclusion";
	else if (pair_us > limit_us) reason = "slow-lock";

	printf("PROBE-%s ulock-spin-probe%s%s pair_us=%.2f limit_us=%.0f incs=%llu counter=%llu rounds=%llu "
		"eintr=%llu suspends=%llu signals=%llu badret=%d\n",
		reason ? "FAIL" : "OK", reason ? " reason=" : "", reason ? reason : "",
		pair_us, limit_us, (unsigned long long)incs, (unsigned long long)g_counter,
		(unsigned long long)rounds, (unsigned long long)g_eintr,
		(unsigned long long)g_suspends, (unsigned long long)g_signals, g_badret);
	return reason ? 3 : 0;
}
