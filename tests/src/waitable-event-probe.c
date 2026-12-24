/* waitable-event-probe: the kernel contracts under a Mach-port event (a port with queue limit 1; signalled means
 * "a header-only message is queued"), the way Chromium's WaitableEvent uses it on macOS. The limit of 1 is set with
 * MPO_QLIMIT here; Chromium leaves the flag out, so by XNU's rules its port gets the default limit of 5.
 * A manual-reset wait is mach_msg(MACH_RCV_LARGE, rcv_size 0): success is MACH_RCV_TOO_LARGE and the message stays.
 * Waiting on several events is a kqueue with EVFILT_MACHPORT; a port set with MACH_RCV_LARGE_IDENTITY is the other way.
 * Cases:
 *   blocked-wait    signal reaches a blocked waiter; later waits and a second signal see the event still set
 *   all-waiters     one signal releases every blocked waiter
 *   signalled-first a signal sent before the wait is seen at once, with and without a timeout
 *   port-set        the set wait names the signalled member and leaves the message queued
 *   kqueue          EVFILT_MACHPORT reports an already signalled port and one signalled later, to every new kqueue
 *   storm-untimed   the waiter is signalled with SIGUSR1 a millisecond after it handled the last one; no wakeup is
 *                   lost, no error leaks out
 *   storm-timed     the same for a timed wait that asks for MACH_RCV_INTERRUPT and retries with the time left
 *   storm-kqueue    the same for kevent64, retried on EINTR
 *   timeout         without a signal a timed wait ends at its deadline, quiet and under the signal storm
 * Verdict: "PROBE-OK waitable-event 9/9 cases" or "PROBE-FAIL waitable-event <case>: <what>". No Mach headers: the
 * few prototypes are declared here (all exported by libSystem). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>

typedef unsigned int mp_t;
struct port_options { uint32_t flags; uint32_t qlimit; uint64_t reserved[2]; };
struct header { unsigned bits, size; mp_t remote, local, voucher; int id; };
struct buffer { struct header h; char trailer[64]; };
struct kev64 { uint64_t ident; int16_t filter; uint16_t flags; uint32_t fflags; int64_t data; uint64_t udata; uint64_t ext[2]; };

extern mp_t mach_task_self_;
extern int mach_port_construct(mp_t, struct port_options *, uint64_t, mp_t *);
extern int mach_port_allocate(mp_t, int, mp_t *);
extern int mach_port_insert_member(mp_t, mp_t, mp_t);
extern int mach_port_mod_refs(mp_t, mp_t, int, int);
extern int mach_port_destroy(mp_t, mp_t);
extern int mach_msg(void *, int, unsigned, unsigned, mp_t, unsigned, mp_t);
extern int kevent64(int, const struct kev64 *, int, struct kev64 *, int, unsigned, const struct timespec *);
extern int kqueue(void);

#define EVFILT_MACHPORT (-8)
#define EV_ADD 0x1
#define EV_ERROR 0x4000
#define MPO_QLIMIT 0x2
#define MPO_INSERT_SEND_RIGHT 0x10
#define MACH_SEND_MSG 0x1
#define MACH_RCV_MSG 0x2
#define MACH_RCV_LARGE 0x4
#define MACH_RCV_LARGE_IDENTITY 0x8
#define MACH_SEND_TIMEOUT 0x10
#define MACH_RCV_TIMEOUT 0x100
#define MACH_RCV_INTERRUPT 0x400
#define COPY_SEND 19
#define SEND_TIMED_OUT 0x10000004
#define RCV_TIMED_OUT 0x10004003
#define RCV_TOO_LARGE 0x10004004
#define RCV_INTERRUPTED 0x10004005

#define ROUNDS 200
#define WAITERS 4
/* less than the time limit of the run, or the run is cut before the watchdog can say which step is stuck */
#define WATCHDOG_S 15

static const char *current = "setup";
static volatile sig_atomic_t handled;

static void fail(const char *what, long long got)
{
	printf("PROBE-FAIL waitable-event %s: %s (0x%llx)\n", current, what, got);
	fflush(stdout);
	_exit(1);
}

static long long now_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, 0);
	return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static volatile int progress;
/* what the main thread and the thread that sends the late signal are doing, for the watchdog */
static const char *volatile step = "start", *volatile helper = "none";

/* A lost wakeup shows as a step that never ends: a case, or one round under the signal storm. */
static void *watchdog(void *arg)
{
	for (int seen = -1, idle = 0; idle < WATCHDOG_S; idle++) {
		if (seen != progress) {
			seen = progress;
			idle = 0;
		}
		sleep(1);
	}
	printf("PROBE-FAIL timeout waitable-event %s: no progress for %d s, main thread: %s, sender: %s, step %d, handled=%d\n",
		current, WATCHDOG_S, step, helper, progress, (int)handled);
	fflush(stdout);
	_exit(1);
	return arg;
}

static mp_t event_new(void)
{
	struct port_options o = { MPO_QLIMIT | MPO_INSERT_SEND_RIGHT, 1, { 0, 0 } };
	mp_t port = 0;
	int kr = mach_port_construct(mach_task_self_, &o, 0, &port);
	if (kr)
		fail("mach_port_construct", kr);
	return port;
}

/* The whole name: a refused signal leaves the sender one more reference to the send right. */
static void event_free(mp_t port)
{
	mach_port_destroy(mach_task_self_, port);
}

static int event_signal(mp_t port)
{
	struct header h = { COPY_SEND, sizeof h, port, 0, 0, 0 };
	return mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, 0, 0, 0);
}

/* One manual-reset wait; extra is 0 or MACH_RCV_TIMEOUT[|MACH_RCV_INTERRUPT]. */
static int wait_once(mp_t port, int extra, unsigned timeout)
{
	struct buffer b;
	memset(&b, 0, sizeof b);
	return mach_msg(&b.h, MACH_RCV_MSG | MACH_RCV_LARGE | extra, 0, 0, port, timeout, 0);
}

/* A timed wait that retries an interrupted call with the time left. */
static int wait_until(mp_t port, unsigned timeout_ms, int *interrupts)
{
	long long end = now_ms() + timeout_ms;
	unsigned left = timeout_ms;
	int kr;
	while ((kr = wait_once(port, MACH_RCV_TIMEOUT | MACH_RCV_INTERRUPT, left)) == RCV_INTERRUPTED) {
		long long rest = end - now_ms();
		left = rest > 0 ? (unsigned)rest : 0;
		if (interrupts)
			++*interrupts;
	}
	return kr;
}

static void drain(mp_t port)
{
	struct buffer b;
	int kr = mach_msg(&b.h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof b, port, 0, 0);
	if (kr)
		fail("the queued message could not be taken", kr);
}

static void expect(int got, int want, const char *what)
{
	if (got != want)
		fail(what, got);
}

struct delayed { mp_t port; int delay_us; };

static void *signal_later(void *arg)
{
	struct delayed *d = arg;
	helper = "sleeping";
	usleep(d->delay_us);
	helper = "sending";
	int kr = event_signal(d->port);
	if (kr)
		fail("signal", kr);
	helper = "sent";
	return 0;
}

static pthread_t later(struct delayed *d, mp_t port, int delay_us)
{
	pthread_t t;
	d->port = port;
	d->delay_us = delay_us;
	helper = "starting";
	if (pthread_create(&t, 0, signal_later, d))
		fail("pthread_create", errno);
	return t;
}

static void case_blocked_wait(void)
{
	struct delayed d;
	mp_t e = event_new();
	long long start = now_ms();
	pthread_t t = later(&d, e, 200000);
	expect(wait_once(e, 0, 0), RCV_TOO_LARGE, "blocked wait");
	if (now_ms() - start < 150)
		fail("returned before the signal, ms", now_ms() - start);
	pthread_join(t, 0);
	for (int i = 0; i < 3; i++)
		expect(wait_once(e, 0, 0), RCV_TOO_LARGE, "repeated wait");
	expect(event_signal(e), SEND_TIMED_OUT, "second signal to a set event");
	expect(wait_once(e, MACH_RCV_TIMEOUT, 0), RCV_TOO_LARGE, "poll after repeated waits");
	drain(e);
	expect(wait_once(e, MACH_RCV_TIMEOUT, 0), RCV_TIMED_OUT, "poll after reset");
	event_free(e);
}

static void *waiter(void *arg)
{
	return (void *)(intptr_t)wait_once((mp_t)(uintptr_t)arg, 0, 0);
}

static void case_all_waiters(void)
{
	for (int round = 0; round < 20; round++) {
		pthread_t t[WAITERS];
		mp_t e = event_new();
		for (int i = 0; i < WAITERS; i++)
			if (pthread_create(&t[i], 0, waiter, (void *)(uintptr_t)e))
				fail("pthread_create", errno);
		usleep(20000);
		expect(event_signal(e), 0, "signal");
		for (int i = 0; i < WAITERS; i++) {
			void *r = 0;
			pthread_join(t[i], &r);
			expect((int)(intptr_t)r, RCV_TOO_LARGE, "one of the waiters");
		}
		event_free(e);
	}
}

static void case_signalled_first(void)
{
	for (int i = 0; i < ROUNDS; i++) {
		mp_t e = event_new();
		expect(event_signal(e), 0, "signal");
		expect(wait_once(e, MACH_RCV_TIMEOUT, 0), RCV_TOO_LARGE, "poll");
		expect(wait_once(e, 0, 0), RCV_TOO_LARGE, "untimed wait");
		expect(wait_until(e, 5000, 0), RCV_TOO_LARGE, "timed wait");
		event_free(e);
	}
}

static int set_wait(mp_t set, mp_t *which)
{
	struct buffer b;
	memset(&b, 0, sizeof b);
	/* room for the header only: the message plus its trailer does not fit, so it stays queued */
	int kr = mach_msg(&b.h, MACH_RCV_MSG | MACH_RCV_LARGE | MACH_RCV_LARGE_IDENTITY, 0, sizeof b.h, set, 0, 0);
	*which = b.h.local;
	return kr;
}

static void case_port_set(void)
{
	for (int round = 0; round < 20; round++) {
		struct delayed d;
		mp_t set = 0, got = 0, a = event_new(), b = event_new();
		expect(mach_port_allocate(mach_task_self_, 3 /* port set */, &set), 0, "set allocate");
		expect(mach_port_insert_member(mach_task_self_, a, set), 0, "insert a");
		/* odd rounds: the second member joins already signalled */
		if (round & 1)
			expect(event_signal(b), 0, "signal before joining");
		expect(mach_port_insert_member(mach_task_self_, b, set), 0, "insert b");
		pthread_t t = 0;
		if (!(round & 1))
			t = later(&d, b, 20000);
		for (int i = 0; i < 3; i++) {
			expect(set_wait(set, &got), RCV_TOO_LARGE, "set wait");
			if (got != b)
				fail("set wait named the wrong member", got);
		}
		if (t)
			pthread_join(t, 0);
		expect(wait_once(b, MACH_RCV_TIMEOUT, 0), RCV_TOO_LARGE, "member after the set waits");
		event_free(a);
		event_free(b);
		mach_port_mod_refs(mach_task_self_, set, 3 /* port set */, -1);
	}
}

/* Waits for the port through a new kqueue; returns the number of events, retrying EINTR. */
static int kq_wait(mp_t port, const struct timespec *timeout, int *eintr)
{
	struct kev64 change = { port, EVFILT_MACHPORT, EV_ADD, 0, 0, 7, { 0, 0 } }, out;
	int kq = kqueue(), n;
	if (kq < 0)
		fail("kqueue", errno);
	memset(&out, 0, sizeof out);
	while ((n = kevent64(kq, &change, 1, &out, 1, 0, timeout)) < 0 && errno == EINTR)
		if (eintr)
			++*eintr;
	if (n < 0)
		fail("kevent64", errno);
	if (n == 1 && ((out.flags & EV_ERROR) || out.udata != 7))
		fail("kevent64 returned an error event", out.data);
	close(kq);
	return n;
}

static void case_kqueue(void)
{
	const struct timespec zero = { 0, 0 };
	for (int round = 0; round < 50; round++) {
		struct delayed d;
		mp_t e = event_new();
		if (round & 1) {
			expect(event_signal(e), 0, "signal");
			expect(kq_wait(e, &zero, 0), 1, "already signalled port, zero timeout");
		} else {
			expect(kq_wait(e, &zero, 0), 0, "unsignalled port, zero timeout");
			pthread_t t = later(&d, e, 10000);
			expect(kq_wait(e, 0, 0), 1, "port signalled while waiting");
			pthread_join(t, 0);
		}
		expect(kq_wait(e, 0, 0), 1, "second kqueue on a set event");
		event_free(e);
	}
}

static volatile int storming;
static pthread_t storm_target;

static void on_signal(int sig) { (void)sig; handled++; }

/* The next signal goes out only after the last one was handled: signals sent faster than the guest handles them keep
 * the target in its handler for good, on XNU too, and the wait under test never runs */
static void *storm(void *arg)
{
	/* counted here: the handler may have run before pthread_kill returns */
	const sig_atomic_t before = handled;
	sig_atomic_t sent = 0;
	while (storming) {
		if (handled - before >= sent && pthread_kill(storm_target, SIGUSR1) == 0)
			sent++;
		usleep(1000);
	}
	return arg;
}

static pthread_t storm_start(void)
{
	pthread_t t;
	storm_target = pthread_self();
	storming = 1;
	if (pthread_create(&t, 0, storm, 0))
		fail("pthread_create", errno);
	return t;
}

static void storm_stop(pthread_t t)
{
	storming = 0;
	pthread_join(t, 0);
}

enum mode { UNTIMED, TIMED, KQ };

static void case_storm(enum mode mode)
{
	int interrupts = 0;
	long long slowest = 0;
	sig_atomic_t before = handled;
	pthread_t s = storm_start();
	for (int i = 0; i < ROUNDS; i++) {
		struct delayed d;
		long long start = now_ms();
		step = "making the port";
		mp_t e = event_new();
		progress++;
		/* 0..19 ms: the signal lands before, during and between the restarts of the wait */
		step = "starting the sender";
		pthread_t t = later(&d, e, (i * 7919) % 20000);
		step = "waiting";
		if (mode == UNTIMED)
			expect(wait_once(e, 0, 0), RCV_TOO_LARGE, "wait under signals");
		else if (mode == TIMED)
			expect(wait_until(e, 10000, &interrupts), RCV_TOO_LARGE, "timed wait under signals");
		else
			expect(kq_wait(e, 0, &interrupts), 1, "kevent64 under signals");
		step = "joining the sender";
		pthread_join(t, 0);
		step = "freeing the port";
		event_free(e);
		if (now_ms() - start > slowest)
			slowest = now_ms() - start;
	}
	step = "stopping the storm";
	storm_stop(s);
	step = "between cases";
	printf("waitable-event %s: handled=%d interrupted-returns=%d slowest-round=%lld ms\n", current,
		(int)(handled - before), interrupts, slowest);
	if (handled - before < ROUNDS)
		fail("too few signals arrived for the case to mean anything", handled - before);
}

static void check_timeout(const char *what, int interrupted)
{
	pthread_t s = interrupted ? storm_start() : 0;
	int interrupts = 0;
	mp_t e = event_new();
	long long start = now_ms();
	expect(wait_until(e, 300, &interrupts), RCV_TIMED_OUT, what);
	long long took = now_ms() - start;
	if (interrupted)
		storm_stop(s);
	printf("waitable-event %s: %s took %lld ms, interrupted-returns=%d\n", current, what, took, interrupts);
	if (took < 290 || took > 3000)
		fail(what, took);
	if (interrupted && !interrupts)
		fail("no interrupted return under signals", 0);
	event_free(e);
}

static void case_timeout(void)
{
	check_timeout("quiet timeout", 0);
	check_timeout("timeout under signals", 1);
}

int main(void)
{
	struct sigaction sa;
	pthread_t dog;
	setvbuf(stdout, 0, _IOLBF, 0);
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_signal;
	sigaction(SIGUSR1, &sa, 0);
	if (pthread_create(&dog, 0, watchdog, 0))
		fail("pthread_create", errno);

#define RUN(name, call) do { current = name; progress++; printf("waitable-event case %s\n", current); call; } while (0)
	RUN("blocked-wait", case_blocked_wait());
	RUN("all-waiters", case_all_waiters());
	RUN("signalled-first", case_signalled_first());
	RUN("port-set", case_port_set());
	RUN("kqueue", case_kqueue());
	RUN("storm-untimed", case_storm(UNTIMED));
	RUN("storm-timed", case_storm(TIMED));
	RUN("storm-kqueue", case_storm(KQ));
	RUN("timeout", case_timeout());

	printf("PROBE-OK waitable-event 9/9 cases\n");
	return 0;
}
