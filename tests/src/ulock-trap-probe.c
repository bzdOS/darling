/* ulock-trap-probe.c - lens-4: how does a second thread get past os_unfair_lock_lock()
 * without owning the word? Two measurements under the mldr syscall trap:
 *   (1) direct __ulock_wait / __ulock_wake on a word already held (value != NO_OWNER),
 *       with ULF_NO_ERRNO, exact return value and errno;
 *   (2) two-thread race: A holds os_unfair_lock, B calls os_unfair_lock_lock(); the probe
 *       records whether B entered the critical section while A still held it.
 * Output lines (all prefixed ULOCK-TRAP), then ULOCK-TRAP-VERDICT pass|FAIL. Exit 0 iff pass.
 * No fix: this only measures. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <os/lock.h>
#include <sys/ulock.h>

#ifndef UL_UNFAIR_LOCK
#define UL_UNFAIR_LOCK 2
#endif
#ifndef ULF_NO_ERRNO
#define ULF_NO_ERRNO 0x01000000
#endif

extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout_us);
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);

static int nchecks, nbad;

static void report(const char *name, int ok, long rc, int e)
{
	nchecks++;
	if (!ok) nbad++;
	printf("ULOCK-TRAP %s %s rc=%ld errno=%d\n", name, ok ? "ok" : "bad", rc, e);
	fflush(stdout);
}

/* ---- (1) direct calls on a word held by "another thread" (value held, not NO_OWNER) ---- */
static void direct_probe(void)
{
	static volatile uint32_t held = 0x0badc0de; /* a non-zero owner word */
	long rc;
	int e;

	errno = 0;
	rc = __ulock_wait(UL_UNFAIR_LOCK | ULF_NO_ERRNO, (void *)&held, 0x0badc0de, 40000);
	e = errno;
	/* ULF_NO_ERRNO contract: a negative errno as the return, not -1 through cerror.
	 * Any observed value is recorded; ok iff it is a negative errno (rc < -1). */
	report("direct-wait-held", rc < -1, rc, e);

	errno = 0;
	rc = __ulock_wake(UL_UNFAIR_LOCK | ULF_NO_ERRNO, (void *)&held, 0);
	e = errno;
	report("direct-wake-held", rc >= 0, rc, e);
}

/* ---- (2) two-thread os_unfair_lock race ---- */
static os_unfair_lock race_lock = OS_UNFAIR_LOCK_INIT;
static volatile int A_holds;      /* A is inside the critical section */
static volatile int B_entered;    /* B's lock() returned */
static volatile int B_saw_A_holds;/* A_holds value at the moment B's lock() returned */
static volatile int go_release;   /* main tells A to let go */

static void *thread_A(void *arg)
{
	(void)arg;
	printf("ULOCK-TRAP A-locking\n"); fflush(stdout);
	os_unfair_lock_lock(&race_lock);
	A_holds = 1;
	printf("ULOCK-TRAP A-holds\n"); fflush(stdout);
	/* hold until main says release, but never longer than ~2s */
	for (int i = 0; i < 200 && !go_release; i++) usleep(10000);
	A_holds = 0;
	os_unfair_lock_unlock(&race_lock);
	printf("ULOCK-TRAP A-released\n"); fflush(stdout);
	return NULL;
}

static void *thread_B(void *arg)
{
	(void)arg;
	while (!A_holds) usleep(1000); /* wait until A is inside */
	printf("ULOCK-TRAP B-calling-lock\n"); fflush(stdout);
	os_unfair_lock_lock(&race_lock);
	B_entered = 1;
	B_saw_A_holds = A_holds; /* snapshot the instant B got in */
	printf("ULOCK-TRAP B-entered A-holds=%d\n", A_holds); fflush(stdout);
	os_unfair_lock_unlock(&race_lock);
	return NULL;
}

static void race_probe(void)
{
	pthread_t a, b;

	A_holds = B_entered = B_saw_A_holds = go_release = 0;
	if (pthread_create(&a, NULL, thread_A, NULL) != 0) {
		report("race-spawn-A", 0, -1, errno);
		return;
	}
	/* wait for A to be inside */
	for (int i = 0; i < 200 && !A_holds; i++) usleep(1000);
	if (pthread_create(&b, NULL, thread_B, NULL) != 0) {
		report("race-spawn-B", 0, -1, errno);
		go_release = 1;
		pthread_join(a, NULL);
		return;
	}
	/* give B a window to (wrongly) enter while A still holds */
	usleep(200000); /* 200ms */
	int entered_during_hold = B_entered && B_saw_A_holds;
	go_release = 1;
	pthread_join(a, NULL);
	pthread_join(b, NULL);
	/* ok iff B did NOT enter while A held the lock */
	report("race-B-entered-during-hold", !entered_during_hold,
		B_entered, B_saw_A_holds);
}

int main(void)
{
	printf("ULOCK-TRAP begin\n"); fflush(stdout);
	direct_probe();
	race_probe();
	printf("ULOCK-TRAP-VERDICT %s n=%d bad=%d\n",
		nbad ? "FAIL" : "pass", nchecks, nbad);
	printf("PROBE-%s ulock-trap-probe n=%d bad=%d\n", nbad ? "FAIL" : "OK", nchecks, nbad);
	fflush(stdout);
	return nbad != 0;
}