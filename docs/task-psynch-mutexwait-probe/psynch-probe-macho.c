/*
 * psynch_mutexwait -111 probe — Mach-O x86_64 variant without host headers.
 * Built for Darling guest runtime via:
 *   clang -target x86_64-apple-macos10.12 -nostdinc -c <file>
 *   ld64.lld -arch x86_64 -platform_version macos 10.12 10.12
 *            -syslibroot <s2-overlay> -Z -o psynch-probe-macho <obj> <s2-overlay>/usr/lib/libSystem.B.dylib
 *
 * Source of declarations (for reproducibility):
 *   pthread types, PTHREAD_MUTEX_INITIALIZER, pthread_create/kill/join/lock/unlock:
 *     src/external/libpthread/include/pthread/pthread.h
 *       #define PTHREAD_MUTEX_INITIALIZER {_PTHREAD_MUTEX_SIG_init, {0}}
 *       int pthread_create(pthread_t * __restrict, const pthread_attr_t *, void *(*)(void *), void *);
 *       int pthread_join(pthread_t, void **);
 *       int pthread_mutex_lock(pthread_mutex_t *);
 *       int pthread_mutex_unlock(pthread_mutex_t *);
 *       int pthread_kill(pthread_t, int);
 *   _PTHREAD_MUTEX_SIG_init from:
 *     src/external/libpthread/src/types_internal.h: #define _PTHREAD_MUTEX_SIG_INIT 0x32AAABA7
 *   pthread_mutex_t opaque struct:
 *     Developer/Platforms/MacOSX.platform/.../_pthread_types.h: typedef struct _opaque_pthread_mutex_t __darwin_pthread_mutex_t;
 *     struct _opaque_pthread_mutex_t { char __opaque[__PTHREAD_MUTEX_SIZE__]; };
 *     __PTHREAD_MUTEX_SIZE__ = 56
 *   signal constants from:
 *     src/external/darlingserver/duct-tape/xnu/bsd/sys/signal.h:
 *       #define SIGUSR1 30
 *       #define SIGPIPE 13
 *   errno macro and ECONNREFUSED from:
 *     src/external/darlingserver/duct-tape/xnu/bsd/sys/errno.h
 *       extern int *__error(void); #define errno (*__error())
 *       #define ECONNREFUSED 61
 *   usleep from:
 *     Developer/Platforms/MacOSX.platform/SDK/usr/include/unistd.h
 *       int usleep(useconds_t)
 *   printf/fprintf from:
 *     Developer/Platforms/MacOSX.platform/SDK/usr/include/stdio.h
 *       int printf(const char *, ...); int fprintf(void *, const char *, ...)
 *   strerror from:
 *     Developer/Platforms/MacOSX.platform/SDK/usr/include/string.h
 *       char *strerror(int __errnum)
 *   signal from:
 *     Developer/Platforms/MacOSX.platform/SDK/usr/include/signal.h
 *       void (*signal(int, void (*)(int)))(int)
 *
 * This file deliberately avoids ALL #include directives — no stdlib at all.
 * All types are declared by hand so that the compiler never needs to consult
 * host-specific headers (which contain FreeBSD .symver directives).
 *
 * Three variants, all run under one live dserver:
 *   A (baseline): the waiter locks and unlocks a FREE mutex; main signals it.
 *     The waiter is not parked, so this only exercises the happy path.
 *   B: main locks the mutex and HOLDS it; the waiter blocks on the lock and
 *     really parks in psynch_mutexwait; main sends pthread_kill(waiter,
 *     SIGUSR1) to the parked thread and prints the code/errno before and
 *     after delivery; then unlock + join.
 *   C (dead channel): like B, but the waiter prints
 *     "PSYNCH_PROBE_C waiter parked" on stderr right before it blocks and
 *     "PSYNCH_PROBE_C waiter resumed code=..." right after the lock returns.
 *     The run wrapper watches the log for the parking marker and SIGKILLs
 *     darlingserver, so the pthread_kill is sent over a dead RPC channel.
 * Expected reproduction line for the defect (dserver_rpc_sigprocess returns
 * host ECONNREFUSED to a parked thread): PSYNCH_PROBE_SIGFAIL code=-111 (ECONNREFUSED=61)
 */

/* Opaque types — sized to match Darwin libpthread implementation. */
typedef struct __darwin_pthread_attr { unsigned long __opaque[13]; } __darwin_pthread_attr_t;
typedef struct __darwin_pthread_attr_t *pthread_attr_t;
typedef struct __darwin_pthread_t { unsigned long __opaque; } *pthread_t;
typedef struct { unsigned int sig; unsigned long __opaque[55]; } pthread_mutex_t;

/* FILE and NULL */
#define NULL ((void *)0)
typedef struct _FILE { int _unused; } FILE;
extern FILE *__stderrp; /* resolved at link time by libSystem.B.dylib as __stderrp */

/* Signal constants — source: duct-tape-xnu/bsd/sys/signal.h */
#define SIGUSR1		30	/* user defined signal 1 */
#define SIGPIPE		13	/* write on a pipe with no one to read it */

/* errno — source: duct-tape-xnu/bsd/sys/errno.h */
extern int *__error(void); /* resolved at link time by libSystem (reexports libsystem_kernel) */
#define errno (*__error())
#define ECONNREFUSED	61	/* Connection refused */

/* Mutex initializer — source: libpthread/src/types_internal.h + pthread.h */
#define _PTHREAD_MUTEX_SIG_INIT	0x32AAABA7
#define PTHREAD_MUTEX_INITIALIZER \
	{ _PTHREAD_MUTEX_SIG_INIT, {0} }

/* Function prototypes — signatures from Darwin pthread.h / unistd.h / stdio.h / string.h */
extern int	pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
extern int	pthread_join(pthread_t, void **);
extern int	pthread_mutex_lock(pthread_mutex_t *);
extern int	pthread_mutex_unlock(pthread_mutex_t *);
extern int	pthread_kill(pthread_t, int);
extern int	usleep(unsigned int);

extern int	printf(const char *, ...);
extern int	fprintf(FILE *, const char *, ...);
extern char	*strerror(int);
extern void	(*signal(int, void (*)(int)))(int);

/* struct timespec / CLOCK_MONOTONIC — source: SDK/usr/include/time.h and
 * sys/time.h: struct timespec { time_t tv_sec; long tv_nsec; };
 * CLOCK_MONOTONIC is 6 on Darwin. */
struct timespec { long tv_sec; long tv_nsec; };
#define CLOCK_MONOTONIC	6
extern int	clock_gettime(int, struct timespec *);

/* Busy-wait without sleeping: usleep goes through the RPC channel, so after
 * dserver is killed it never returns. clock_gettime is answered locally. */
static void busy_wait_ms(long ms) {
	struct timespec t0, t;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		long elapsed;
		clock_gettime(CLOCK_MONOTONIC, &t);
		elapsed = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
		if (elapsed >= ms)
			return;
	}
}

/* Test globals */
static pthread_mutex_t mtx_a = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t mtx_b = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t mtx_c = PTHREAD_MUTEX_INITIALIZER;
static pthread_t waiter;

/* Variant A (baseline) waiter: lock/unlock a free mutex, then exit. */
static void *waiter_a(void *arg) {
	(void)arg;
	pthread_mutex_lock(&mtx_a);
	pthread_mutex_unlock(&mtx_a);
	return NULL;
}

/* Variant B waiter: blocks on the mutex main holds, parks in psynch_mutexwait. */
static void *waiter_b(void *arg) {
	(void)arg;
	fprintf(__stderrp, "PSYNCH_PROBE_B waiter: entering mutex lock\n");
	pthread_mutex_lock(&mtx_b);
	fprintf(__stderrp, "PSYNCH_PROBE_B waiter: mutex lock returned\n");
	pthread_mutex_unlock(&mtx_b);
	return NULL;
}

/* Variant C waiter: like B, but announces the park and the resume so the run
 * wrapper can kill darlingserver while this thread is parked in
 * psynch_mutexwait. */
static void *waiter_c(void *arg) {
	int code;
	(void)arg;
	fprintf(__stderrp, "PSYNCH_PROBE_C waiter parked\n");
	code = pthread_mutex_lock(&mtx_c);
	fprintf(__stderrp, "PSYNCH_PROBE_C waiter resumed code=%d\n", code);
	if (code == 0)
		pthread_mutex_unlock(&mtx_c);
	return NULL;
}

/* No-op SIGUSR1 handler: lets variant B print the state after delivery
 * instead of the default action terminating the whole process. */
static void sigusr1_handler(int sig) {
	(void)sig;
}

int main(void) {
	void *rval;
	int code;
	int err;

	printf("PSYNCH_PROBE starting...\n");

	/* ---- Variant A: baseline, waiter is not parked ---- */
	printf("PSYNCH_PROBE_A starting (baseline, waiter not parked)\n");

	if (pthread_create(&waiter, NULL, waiter_a, NULL) != 0) {
		fprintf(__stderrp, "A: failed to create waiter thread: %s\n", strerror(errno));
		return 1;
	}

	usleep(50000); /* 50 ms — give waiter time to enter mutex lock */

	if (pthread_kill(waiter, SIGUSR1) != 0) {
		printf("PSYNCH_PROBE_A pthread_kill(SIGUSR1) returned: %s (%d)\n", strerror(errno), errno);
	}

	usleep(5000);
	if (pthread_kill(waiter, SIGPIPE) != 0) {
		printf("PSYNCH_PROBE_A pthread_kill(SIGPIPE) returned: %s (%d)\n", strerror(errno), errno);
	}

	pthread_mutex_unlock(&mtx_a);

	pthread_join(waiter, &rval);

	printf("PSYNCH_PROBE_A_OK\n");

	/* ---- Variant B: main holds the mutex; waiter must park ---- */
	printf("PSYNCH_PROBE_B starting (main holds mutex, waiter must park)\n");

	signal(SIGUSR1, sigusr1_handler);
	pthread_mutex_lock(&mtx_b);

	if (pthread_create(&waiter, NULL, waiter_b, NULL) != 0) {
		fprintf(__stderrp, "B: failed to create waiter thread: %s\n", strerror(errno));
		pthread_mutex_unlock(&mtx_b);
		return 1;
	}

	usleep(100000); /* 100 ms — let the waiter really park in psynch_mutexwait */

	errno = 0;
	fprintf(__stderrp, "PSYNCH_PROBE_B main: pre-kill errno=%d\n", errno);

	code = pthread_kill(waiter, SIGUSR1);
	err = errno;

	fprintf(__stderrp, "PSYNCH_PROBE_B main: post-kill code=%d errno=%d\n", code, err);
	printf("PSYNCH_PROBE_B post-kill code=%d errno=%d (%s)\n", code, err, strerror(err));

	if (code != 0) {
		printf("PSYNCH_PROBE_SIGFAIL code=%d (ECONNREFUSED=%d)\n", code, ECONNREFUSED);
	} else {
		printf("PSYNCH_PROBE_B_OK\n");
	}

	pthread_mutex_unlock(&mtx_b);
	pthread_join(waiter, &rval);

	printf("PSYNCH_PROBE_B_DONE\n");

	/* ---- Variant C: dead channel -- the wrapper kills dserver on the
	 * parking marker, so this pthread_kill goes over a dead RPC channel ---- */
	printf("PSYNCH_PROBE_C starting (main holds mutex, waiter parks, wrapper kills dserver)\n");

	signal(SIGUSR1, sigusr1_handler);
	pthread_mutex_lock(&mtx_c);

	if (pthread_create(&waiter, NULL, waiter_c, NULL) != 0) {
		fprintf(__stderrp, "C: failed to create waiter thread: %s\n", strerror(errno));
		pthread_mutex_unlock(&mtx_c);
		return 1;
	}

	/* 1 s, not B's 100 ms: the wrapper polls the log every 200 ms and then
	 * SIGKILLs dserver, so the channel must be given time to actually die
	 * before pthread_kill is sent. Busy-wait, not usleep: usleep goes
	 * through the RPC channel and would never return once dserver is dead
	 * (measured: the guest hung before printing the pre-kill line). */
	busy_wait_ms(1000);

	errno = 0;
	fprintf(__stderrp, "PSYNCH_PROBE_C main: pre-kill errno=%d\n", errno);

	code = pthread_kill(waiter, SIGUSR1);
	err = errno;

	fprintf(__stderrp, "PSYNCH_PROBE_C main: post-kill code=%d errno=%d\n", code, err);
	printf("PSYNCH_PROBE_C post-kill code=%d errno=%d (%s)\n", code, err, strerror(err));

	if (code != 0) {
		printf("PSYNCH_PROBE_SIGFAIL code=%d (ECONNREFUSED=%d)\n", code, ECONNREFUSED);
		/* The channel is dead: unlock/join would only hang on it. */
		printf("PSYNCH_PROBE_C_DONE\n");
		printf("PSYNCH_PROBE_FINISHED\n");
		return 0;
	}
	printf("PSYNCH_PROBE_C_OK\n");

	pthread_mutex_unlock(&mtx_c);
	pthread_join(waiter, &rval);

	printf("PSYNCH_PROBE_C_DONE\n");
	printf("PSYNCH_PROBE_FINISHED\n");
	return 0;
}
