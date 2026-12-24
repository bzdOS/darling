/* ulock-race-trace-probe.c - lens-5 (probe, no fix): trace the os_unfair_lock
 * race that flipped after the ULF_NO_ERRNO runtime fix (B enters the critical
 * section while A still holds it, 3/3). This probe does NOT fix anything; it
 * measures. Two modes (argv[1]):
 *
 *   stub (default): call the os_unfair_lock_lock/unlock the probe is linked to.
 *     NOTE: in the current overlay these bind to libsystem_kernel's EMPTY weak
 *     stubs (0x43df0/0x43e00: push rbp; mov rdi,-8(rbp); pop rbp; ret), so the
 *     lock word is never written and B "enters during hold" trivially. The trace
 *     proves this: word stays 0x00000000 and there is no ULOCK-W/ULOCK-OP line.
 *
 *   real: resolve the REAL libsystem_platform _os_unfair_lock_lock/unlock via
 *     dlopen+dlsym and call through those pointers, so the race runs the actual
 *     _os_unfair_lock_lock_slow / _os_unfair_lock_unlock_slow (with the
 *     instrumented __ulock_wait / __ulock_wake). This is the mode that can
 *     distinguish candidate (a) futex/nowaiters fake-waiter in sys_ulock_wait
 *     from candidate (b) the unlock fast-path that issues no __ulock_wake.
 *
 * For N iterations (argv[2], default 3) it prints, with a monotonic timestamp and
 * the raw 32-bit lock word, the enter/exit of both critical sections:
 *   ULOCK-RT mode=<m> iter=<i> ev=A-lock|A-holds|B-call|B-enter|A-release|verdict ...
 * The per-call __ulock_wait / __ulock_wake trace (tid/ret/word) is emitted by the
 * instrumented libsystem_platform (ULOCK-W lines) into the same log; correlating
 * ULOCK-RT and ULOCK-W by lock address/iteration names the call through which B
 * got in. Final line: ULOCK-RT-VERDICT pass|FAIL n=<iters> bad=<count>. Exit 0 iff pass. */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <dlfcn.h>
#include <os/lock.h>

static int nchecks, nbad;
static const char *g_mode = "stub";

typedef void (*lock_fn)(os_unfair_lock_t);
static lock_fn p_lock, p_unlock;

static os_unfair_lock rt_lock;

static uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void ev(int iter, const char *name, uint64_t t, int extra)
{
	nchecks++;
	printf("ULOCK-RT mode=%s iter=%d ev=%s t=%llu lock=%p word=0x%08x",
		g_mode, iter, name, (unsigned long long)t, (void *)&rt_lock,
		(unsigned)(*(volatile uint32_t *)&rt_lock));
	if (extra >= 0) printf(" A-holds=%d", extra);
	printf("\n");
	fflush(stdout);
}

static void do_lock(os_unfair_lock_t l) { p_lock(l); }
static void do_unlock(os_unfair_lock_t l) { p_unlock(l); }

/* per-iteration shared state */
static volatile int A_holds;
static volatile int B_entered;
static volatile int B_saw_A_holds;
static volatile int go_release;
static int cur_iter;

static void *thread_A(void *arg)
{
	(void)arg;
	ev(cur_iter, "A-lock", now_ns(), -1);
	do_lock(&rt_lock);
	A_holds = 1;
	ev(cur_iter, "A-holds", now_ns(), -1);
	for (int i = 0; i < 200 && !go_release; i++) usleep(10000);
	A_holds = 0;
	ev(cur_iter, "A-release", now_ns(), -1);
	do_unlock(&rt_lock);
	return NULL;
}

static void *thread_B(void *arg)
{
	(void)arg;
	while (!A_holds) usleep(1000);
	ev(cur_iter, "B-call", now_ns(), -1);
	do_lock(&rt_lock);
	B_entered = 1;
	B_saw_A_holds = A_holds;
	ev(cur_iter, "B-enter", now_ns(), A_holds);
	do_unlock(&rt_lock);
	return NULL;
}

static int race_once(int iter)
{
	pthread_t a, b;

	cur_iter = iter;
	A_holds = B_entered = B_saw_A_holds = go_release = 0;
	rt_lock = (os_unfair_lock)OS_UNFAIR_LOCK_INIT;
	if (pthread_create(&a, NULL, thread_A, NULL) != 0) return -1;
	for (int i = 0; i < 200 && !A_holds; i++) usleep(1000);
	if (pthread_create(&b, NULL, thread_B, NULL) != 0) {
		go_release = 1;
		pthread_join(a, NULL);
		return -1;
	}
	usleep(200000); /* 200ms window for B to (wrongly) enter during hold */
	int bad = B_entered && B_saw_A_holds;
	go_release = 1;
	pthread_join(a, NULL);
	pthread_join(b, NULL);
	ev(iter, "verdict", now_ns(), bad);
	if (bad) nbad++;
	return bad;
}

int main(int argc, char **argv)
{
	int iters = 3;
	const char *env_mode = getenv("ULOCK_RT_MODE");
	const char *env_iters = getenv("ULOCK_RT_ITERS");
	const char *mode = (argc > 1) ? argv[1] : (env_mode ? env_mode : "stub");
	if (env_iters) iters = atoi(env_iters);

	if (strcmp(mode, "real") == 0) {
		void *h = dlopen("/usr/lib/system/libsystem_platform.dylib",
			RTLD_NOW | RTLD_NOLOAD);
		if (!h) h = dlopen("/usr/lib/system/libsystem_platform.dylib", RTLD_NOW);
		if (!h) { printf("ULOCK-RT dlopen-platform failed: %s\n", dlerror()); printf("PROBE-FAIL ulock-race-trace-probe: dlopen\n"); return 2; }
		p_lock = (lock_fn)dlsym(h, "os_unfair_lock_lock");
		if (!p_lock) p_lock = (lock_fn)dlsym(h, "_os_unfair_lock_lock");
		p_unlock = (lock_fn)dlsym(h, "os_unfair_lock_unlock");
		if (!p_unlock) p_unlock = (lock_fn)dlsym(h, "_os_unfair_lock_unlock");
		if (!p_lock || !p_unlock) { printf("ULOCK-RT dlsym failed lock=%p unlock=%p err=%s\n", (void*)p_lock,(void*)p_unlock, dlerror()); printf("PROBE-FAIL ulock-race-trace-probe: dlsym\n"); return 2; }
		g_mode = "real";
		if (argc > 2) iters = atoi(argv[2]);
	} else {
		p_lock = os_unfair_lock_lock;
		p_unlock = os_unfair_lock_unlock;
		if (argc > 1 && strcmp(argv[1], "stub") != 0) iters = atoi(argv[1]);
		g_mode = "stub";
	}
	if (iters < 1) iters = 1;

	printf("ULOCK-RT begin mode=%s iters=%d\n", g_mode, iters); fflush(stdout);
	for (int i = 0; i < iters; i++) {
		int r = race_once(i);
		if (r < 0) {
			printf("ULOCK-RT mode=%s iter=%d ev=spawn-fail errno=%d\n",
				g_mode, i, errno);
			fflush(stdout);
			nbad++;
		}
	}
	printf("ULOCK-RT-VERDICT %s n=%d bad=%d\n",
		nbad ? "FAIL" : "pass", iters, nbad);
	printf("PROBE-%s ulock-race-trace-probe mode=%s n=%d bad=%d\n",
		nbad ? "FAIL" : "OK", g_mode, iters, nbad);
	fflush(stdout);
	return nbad != 0;
}