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
 *
 * This file deliberately avoids ALL #include directives — no stdlib at all.
 * All types are declared by hand so that the compiler never needs to consult
 * host-specific headers (which contain FreeBSD .symver directives).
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
static __inline__ int *__errno(void) { return 0; } /* resolved at link time by libSystem */
#define errno (*__errno())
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

/* Test globals */
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_t waiter;

/* Waiter thread function */
static void *waiter_fn(void *arg) {
	(void)arg;
	pthread_mutex_lock(&mtx);
	pthread_mutex_unlock(&mtx);
	return NULL;
}

int main(void) {
	int ret = 0;

	printf("PSYNCH_PROBE starting...\n");

	if (pthread_create(&waiter, NULL, waiter_fn, NULL) != 0) {
		fprintf(__stderrp, "Failed to create waiter thread: %s\n", strerror(errno));
		return 1;
	}

	usleep(50000); /* 50 ms — give waiter time to enter mutex lock */

	if (pthread_kill(waiter, SIGUSR1) != 0) {
		printf("pthread_kill(SIGUSR1) returned: %s (%d)\n", strerror(errno), errno);
	}

	usleep(5000);
	if (pthread_kill(waiter, SIGPIPE) != 0) {
		printf("pthread_kill(SIGPIPE) returned: %s (%d)\n", strerror(errno), errno);
	}

	pthread_mutex_unlock(&mtx);

	void *rval;
	pthread_join(waiter, &rval);

	printf("PSYNCH_PROBE_OK\n");
	return 0;
}
