/* thread-cancel-probe.c - pthread_cancel as POSIX and XNU have it: the mark acts at a cancellation point, wakes a
 * thread already sleeping in one, leaves every other call alone and loses no data a call has taken.
 *
 * Style/verdict lines follow tests/src/thread-create-wait-probe.c. Every case has its own 5s bound: pthread_join runs
 * in a helper thread and the main waits on a relative timed condition, so a failing build prints FAIL/TIMEOUT
 * instead of hanging.
 */
#include <pthread.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <time.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <mach-o/dyld.h>

#ifndef PTHREAD_CANCELED
#define PTHREAD_CANCELED ((void *)1)
#endif

/* the variants which are no cancellation points */
extern ssize_t read_nocancel(int, void *, size_t) __asm("_read$NOCANCEL");
extern int poll_nocancel(struct pollfd *, nfds_t, int) __asm("_poll$NOCANCEL");

static int checks, failed;

#define CHECK(name, cond) do { \
	checks++; \
	if (cond) { printf("TC ok %s\n", name); } \
	else { failed++; printf("TC FAIL %s line=%d errno=%d\n", name, __LINE__, errno); } \
	fflush(stdout); \
} while (0)

/* ---- 5s bounded join: run pthread_join in a helper, main waits on a relative timed cond ---- */
struct join_slot {
	pthread_t target, joiner;
	pthread_mutex_t m;
	pthread_cond_t c;
	int done, jrc;
	void *res;
};

static void *joiner_fn(void *a)
{
	struct join_slot *s = (struct join_slot *)a;
	void *r = NULL;
	int rc = pthread_join(s->target, &r);

	pthread_mutex_lock(&s->m);
	s->jrc = rc;
	s->res = r;
	s->done = 1;
	pthread_cond_signal(&s->c);
	pthread_mutex_unlock(&s->m);
	return NULL;
}

/* joins t within 5s; returns 1 and fills res/jrc on success, 0 on timeout (helper left blocked, detached) */
static int timed_join(pthread_t t, void **res, int *jrc)
{
	struct join_slot *s = (struct join_slot *)calloc(1, sizeof(*s));
	struct timespec rel = { 5, 0 };

	if (!s)
		return 0;
	s->target = t;
	pthread_mutex_init(&s->m, NULL);
	pthread_cond_init(&s->c, NULL);
	pthread_create(&s->joiner, NULL, joiner_fn, s);

	pthread_mutex_lock(&s->m);
	while (!s->done) {
		int e = pthread_cond_timedwait_relative_np(&s->c, &s->m, &rel);
		if (e == ETIMEDOUT)
			break;
	}
	int joined = s->done;
	if (joined) {
		if (res) *res = s->res;
		if (jrc) *jrc = s->jrc;
	}
	pthread_mutex_unlock(&s->m);

	pthread_detach(s->joiner); /* on timeout it stays blocked in pthread_join; keep its slot alive */
	pthread_mutex_destroy(&s->m);
	pthread_cond_destroy(&s->c);
	if (joined)
		free(s);
	return joined;
}

static void spin_release(volatile int *go)
{
	while (!*go)
		sched_yield();
}

/* ---- case 1: cancel a running/spinning thread; it then reaches a read cancellation point ---- */
struct c1 { int rd, wr; volatile int go; int cleanup; };

static void c1_cleanup(void *a) { ((struct c1 *)a)->cleanup++; }

static void *c1_worker(void *a)
{
	struct c1 *c = (struct c1 *)a;
	pthread_cleanup_push(c1_cleanup, c);
	spin_release(&c->go);
	char b;
	read(c->rd, &b, 1); /* empty pipe: cancellation point; pending cancel -> EINTR/exit before a host sleep */
	pthread_cleanup_pop(0);
	return (void *)0x101; /* reached only if not canceled */
}

static void case1(void)
{
	int p[2];
	struct c1 c;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;

	if (pipe(p) != 0) { CHECK("c1-pipe", 0); return; }
	memset(&c, 0, sizeof(c));
	c.rd = p[0]; c.wr = p[1]; c.go = 0; c.cleanup = 0;

	pthread_create(&t, NULL, c1_worker, &c);
	sched_yield(); usleep(20000);
	pthread_cancel(t);
	c.go = 1; /* let the spinning worker proceed to the read after the cancel mark is pending */

	joined = timed_join(t, &res, &jrc);
	close(p[0]); close(p[1]);
	if (!joined) { CHECK("c1-join-timeout", 0); return; }
	CHECK("c1-join-rc", jrc == 0);
	CHECK("c1-canceled", res == PTHREAD_CANCELED);
	CHECK("c1-cleanup-once", c.cleanup == 1);
}

/* ---- case 2: a cancel already pending waits while cancellation is disabled; enabled again, the next blocking read ends
 * the thread. (A cancel that comes while it is disabled is only noted in the thread, as in libpthread of macOS, and
 * pthread_testcancel finds it: case 16.) ---- */
struct c2 { int rd_ready, rd_empty; volatile int go; int got; };

static void *c2_worker(void *a)
{
	struct c2 *c = (struct c2 *)a;
	char b;

	spin_release(&c->go);
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	c->got = (int)read(c->rd_ready, &b, 1); /* disabled: the read does its work */
	pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
	read(c->rd_empty, &b, 1); /* empty pipe, cancel pending and enabled: does not return */
	return (void *)0x202;
}

static void case2(void)
{
	int ready[2], empty[2];
	struct c2 c;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;
	char byte = 'x';

	if (pipe(ready) != 0 || pipe(empty) != 0) { CHECK("c2-pipe", 0); return; }
	write(ready[1], &byte, 1);
	memset(&c, 0, sizeof(c));
	c.rd_ready = ready[0]; c.rd_empty = empty[0]; c.go = 0;

	pthread_create(&t, NULL, c2_worker, &c);
	sched_yield(); usleep(20000);
	pthread_cancel(t); /* the worker spins, outside of any cancellation point */
	c.go = 1;

	joined = timed_join(t, &res, &jrc);
	close(ready[0]); close(ready[1]); close(empty[0]); close(empty[1]);
	if (!joined) { CHECK("c2-join-timeout", 0); return; }
	CHECK("c2-ready-read-1", c.got == 1);
	CHECK("c2-canceled-after-enable", res == PTHREAD_CANCELED);
}

/* ---- case 3: two cancels in a row, one exit ---- */
struct c3 { int rd; volatile int go; int cleanup; };
static void c3_cleanup(void *a) { ((struct c3 *)a)->cleanup++; }
static void *c3_worker(void *a)
{
	struct c3 *c = (struct c3 *)a;
	pthread_cleanup_push(c3_cleanup, c);
	spin_release(&c->go);
	char b;
	read(c->rd, &b, 1);
	pthread_cleanup_pop(0);
	return (void *)0x303;
}
static void case3(void)
{
	int p[2]; struct c3 c; pthread_t t; void *res = NULL; int jrc=0, joined;
	if (pipe(p) != 0) { CHECK("c3-pipe", 0); return; }
	memset(&c,0,sizeof(c)); c.rd=p[0]; c.go=0; c.cleanup=0;
	pthread_create(&t, NULL, c3_worker, &c);
	sched_yield(); usleep(20000);
	pthread_cancel(t);
	pthread_cancel(t); /* repeated mark: still a single cancellation/exit */
	c.go = 1;
	joined = timed_join(t, &res, &jrc);
	close(p[0]); close(p[1]);
	if (!joined) { CHECK("c3-join-timeout", 0); return; }
	CHECK("c3-canceled", res == PTHREAD_CANCELED);
	CHECK("c3-cleanup-once", c.cleanup == 1);
}

/* ---- case 4: cancel an already finished/joined thread -> ESRCH ---- */
static void *noop(void *a) { (void)a; return NULL; }
static void case4(void)
{
	pthread_t t;
	void *res;
	int e, rc;
	pthread_create(&t, NULL, noop, NULL);
	pthread_join(t, &res);
	e = pthread_cancel(t);
	rc = (e == ESRCH);
	CHECK("c4-cancel-finished-esrch", rc);
}

/* ---- case 5: a thread never canceled reads and writes as before ---- */
static void *c5_worker(void *a)
{
	int *p = (int *)a;
	char b;
	if (read(p[0], &b, 1) != 1) return (void *)0x501;
	if (write(p[3], &b, 1) != 1) return (void *)0x502;
	return (void *)0; /* normal result, not PTHREAD_CANCELED */
}
static void case5(void)
{
	int in[2], out[2]; pthread_t t; void *res = (void *)0x555; int jrc=0, joined;
	char byte='q';
	if (pipe(in)!=0 || pipe(out)!=0) { CHECK("c5-pipe",0); return; }
	write(in[1], &byte, 1);
	int fds[4] = { in[0], in[1], out[0], out[1] };
	pthread_create(&t, NULL, c5_worker, fds);
	joined = timed_join(t, &res, &jrc);
	close(in[0]); close(in[1]); close(out[0]); close(out[1]);
	if (!joined) { CHECK("c5-join-timeout", 0); return; }
	CHECK("c5-normal-exit", res == (void *)0);
}

/* ---- case 6: a thread already blocked in read() is woken by pthread_cancel ---- */
struct c6 { int rd; int neighbor_rd; volatile int entered; };

static void *c6_worker(void *a)
{
	struct c6 *c = (struct c6 *)a;
	char b;
	c->entered = 1;
	read(c->rd, &b, 1); /* blocks in the host until the cancel wake interrupts it */
	return (void *)0x601;
}

static void *c6_neighbor(void *a)
{
	int *p = (int *)a;
	char b;
	if (read(p[0], &b, 1) != 1)
		return (void *)0x602;
	return b == 'n' ? (void *)0 : (void *)0x603;
}

static void case6(void)
{
	int p[2], np[2];
	struct c6 c;
	pthread_t t, nb;
	void *res = NULL, *nres = NULL;
	int jrc = 0, joined, njrc = 0, njoined;
	char byte = 'n';

	if (pipe(p) != 0 || pipe(np) != 0) { CHECK("c6-pipe", 0); return; }
	memset(&c, 0, sizeof(c));
	c.rd = p[0]; c.neighbor_rd = np[0]; c.entered = 0;

	pthread_create(&nb, NULL, c6_neighbor, np);
	pthread_create(&t, NULL, c6_worker, &c);
	while (!c.entered)
		sched_yield();
	usleep(20000); /* let the worker enter the host read before the mark */
	pthread_cancel(t);

	joined = timed_join(t, &res, &jrc);
	/* the cancel wake is per-thread: a neighbor blocked in read must keep sleeping */
	write(np[1], &byte, 1);
	njoined = timed_join(nb, &nres, &njrc);
	close(p[0]); close(p[1]); close(np[0]); close(np[1]);
	if (!joined) { CHECK("c6-join-timeout", 0); return; }
	CHECK("c6-woken-from-read", res == PTHREAD_CANCELED);
	if (!njoined) { CHECK("c6-neighbor-join-timeout", 0); return; }
	CHECK("c6-neighbor-undisturbed", nres == (void *)0);
}

/* ---- case 7: threads already blocked in poll() and select() are woken ---- */
struct c7 { int mode; struct pollfd pfd; fd_set rfds; volatile int entered; };

static void *c7_worker(void *a)
{
	struct c7 *c = (struct c7 *)a;
	c->entered = 1;
	if (c->mode == 0)
		poll(&c->pfd, 1, -1);
	else
		select(c->pfd.fd + 1, &c->rfds, NULL, NULL, NULL);
	return (void *)0x701;
}

static void case7(void)
{
	int p[2], mode;
	struct c7 c;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;

	for (mode = 0; mode < 2; mode++) {
		if (pipe(p) != 0) { CHECK("c7-pipe", 0); return; }
		memset(&c, 0, sizeof(c));
		c.mode = mode;
		c.pfd.fd = p[0]; c.pfd.events = POLLIN;
		FD_ZERO(&c.rfds); FD_SET(p[0], &c.rfds);
		pthread_create(&t, NULL, c7_worker, &c);
		while (!c.entered)
			sched_yield();
		usleep(20000);
		pthread_cancel(t);
		joined = timed_join(t, &res, &jrc);
		close(p[0]); close(p[1]);
		if (!joined) { CHECK(mode == 0 ? "c7-poll-join-timeout" : "c7-select-join-timeout", 0); return; }
		CHECK(mode == 0 ? "c7-poll-woken" : "c7-select-woken", res == PTHREAD_CANCELED);
	}
}

/* ---- case 8: pthread_cond_wait cancellation re-acquires the mutex in the cleanup handler ---- */
struct c8 { pthread_mutex_t m; pthread_cond_t c; int cleanup_ran; int cleanup_locked; volatile int waiting; };

static void c8_cleanup(void *a)
{
	struct c8 *s = (struct c8 *)a;
	s->cleanup_ran = 1;
	/* POSIX: the handler of a canceled pthread_cond_wait runs with the mutex held again. An error checking mutex
	 * lets only its owner unlock it */
	if (pthread_mutex_unlock(&s->m) == 0)
		s->cleanup_locked = 1;
}

static void *c8_worker(void *a)
{
	struct c8 *s = (struct c8 *)a;
	pthread_mutex_lock(&s->m);
	pthread_cleanup_push(c8_cleanup, s);
	s->waiting = 1;
	pthread_cond_wait(&s->c, &s->m);
	pthread_cleanup_pop(0);
	pthread_mutex_unlock(&s->m);
	return (void *)0x801;
}

static void case8(void)
{
	struct c8 s;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;

	memset(&s, 0, sizeof(s));
	pthread_mutexattr_t attr;
	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
	pthread_mutex_init(&s.m, &attr);
	pthread_mutexattr_destroy(&attr);
	pthread_cond_init(&s.c, NULL);
	pthread_create(&t, NULL, c8_worker, &s);
	while (!s.waiting)
		sched_yield();
	usleep(20000);
	pthread_cancel(t);
	joined = timed_join(t, &res, &jrc);
	if (!joined) { CHECK("c8-join-timeout", 0); return; }
	CHECK("c8-condwait-woken", res == PTHREAD_CANCELED);
	int held = pthread_mutex_trylock(&s.m);
	CHECK("c8-mutex-held-by-cleanup", s.cleanup_ran == 1 && s.cleanup_locked == 1 && held == 0);
	if (held == 0)
		pthread_mutex_unlock(&s.m);
	pthread_mutex_destroy(&s.m);
	pthread_cond_destroy(&s.c);
}

/* ---- case 9: disabled cancellation does not wake a sleeping thread ---- */
struct c9 { int rd; volatile int entered; int got; };

static void *c9_worker(void *a)
{
	struct c9 *s = (struct c9 *)a;
	char b = 0;
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	s->entered = 1;
	s->got = read(s->rd, &b, 1);
	return b == 'w' ? (void *)0 : (void *)0x901;
}

static void case9(void)
{
	int p[2];
	struct c9 s;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;
	char byte = 'w';

	if (pipe(p) != 0) { CHECK("c9-pipe", 0); return; }
	memset(&s, 0, sizeof(s));
	s.rd = p[0];
	pthread_create(&t, NULL, c9_worker, &s);
	while (!s.entered)
		sched_yield();
	usleep(20000);
	pthread_cancel(t);
	usleep(20000); /* no wake may arrive while cancellation is disabled */
	write(p[1], &byte, 1);
	joined = timed_join(t, &res, &jrc);
	close(p[0]); close(p[1]);
	if (!joined) { CHECK("c9-join-timeout", 0); return; }
	CHECK("c9-disabled-not-woken", s.got == 1 && res == (void *)0);
}

/* ---- case 10: repeated create + immediate cancel + read closes the check/wait race ---- */
static void *c10_worker(void *a)
{
	char b;
	read(*(int *)a, &b, 1);
	return (void *)0xa01;
}

static void case10(void)
{
	int p[2], i, stuck = 0;
	void *res = NULL;
	int jrc = 0;

	if (pipe(p) != 0) { CHECK("c10-pipe", 0); return; }
	for (i = 0; i < 2000; i++) {
		pthread_t t;
		int joined;
		pthread_create(&t, NULL, c10_worker, &p[0]);
		pthread_cancel(t);
		joined = timed_join(t, &res, &jrc);
		if (!joined || res != PTHREAD_CANCELED) {
			stuck = 1;
			break;
		}
	}
	close(p[0]); close(p[1]);
	CHECK("c10-race-2000", !stuck);
}

/* ---- case 11: a thread in a 30s usleep is woken by pthread_cancel ---- */
struct c11 { volatile int entered; };

static void *c11_worker(void *a)
{
	struct c11 *s = (struct c11 *)a;
	s->entered = 1;
	usleep(30 * 1000000); /* must end on cancellation, well inside the 5s join bound */
	return (void *)0xb01;
}

static void case11(void)
{
	struct c11 s;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;

	memset(&s, 0, sizeof(s));
	pthread_create(&t, NULL, c11_worker, &s);
	while (!s.entered)
		sched_yield();
	usleep(20000);
	pthread_cancel(t);
	joined = timed_join(t, &res, &jrc);
	if (!joined) { CHECK("c11-join-timeout", 0); return; }
	CHECK("c11-usleep-woken", res == PTHREAD_CANCELED);
}

/* ---- case 12: a thread blocked in accept() is woken by pthread_cancel ---- */
static void *c12_worker(void *a)
{
	int *fd = (int *)a;
	int c = accept(*fd, NULL, NULL);
	return c < 0 ? (void *)0xc01 : (void *)0xc02;
}

static void case12(void)
{
	struct sockaddr_in addr;
	socklen_t len = sizeof(addr);
	int lfd = socket(AF_INET, SOCK_STREAM, 0);
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;

	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = htons(0);
	if (lfd < 0 || bind(lfd, (struct sockaddr *)&addr, len) != 0 || listen(lfd, 1) != 0) {
		CHECK("c12-listen", 0);
		if (lfd >= 0) close(lfd);
		return;
	}
	pthread_create(&t, NULL, c12_worker, &lfd);
	usleep(20000);
	pthread_cancel(t);
	joined = timed_join(t, &res, &jrc);
	close(lfd);
	if (!joined) { CHECK("c12-join-timeout", 0); return; }
	CHECK("c12-accept-woken", res == PTHREAD_CANCELED);
}

/* ---- case 13: read$NOCANCEL sleeps on through a cancel and takes the byte; read in the same place is canceled ---- */
struct c13 { int rd; int nocancel; volatile int entered; ssize_t got; char byte; };

static void *c13_worker(void *a)
{
	struct c13 *s = (struct c13 *)a;
	s->entered = 1;
	if (s->nocancel) {
		s->got = read_nocancel(s->rd, &s->byte, 1);
		return (void *)0xd01; /* the cancel stays pending: nothing here acts on it */
	}
	s->got = read(s->rd, &s->byte, 1);
	return (void *)0xd02;
}

static void case13(void)
{
	int p[2], nocancel;
	struct c13 s;
	pthread_t t;
	void *res;
	int jrc = 0, joined;
	char byte = 'k';

	for (nocancel = 1; nocancel >= 0; nocancel--) {
		if (pipe(p) != 0) { CHECK("c13-pipe", 0); return; }
		memset(&s, 0, sizeof(s));
		s.rd = p[0]; s.nocancel = nocancel;
		res = NULL;
		pthread_create(&t, NULL, c13_worker, &s);
		while (!s.entered)
			sched_yield();
		usleep(20000);
		pthread_cancel(t);
		usleep(100000); /* the byte comes well after the wake of the cancel */
		write(p[1], &byte, 1);
		joined = timed_join(t, &res, &jrc);
		close(p[0]); close(p[1]);
		if (!joined) { CHECK("c13-join-timeout", 0); return; }
		if (nocancel)
			CHECK("c13-nocancel-read-survives", res == (void *)0xd01 && s.got == 1 && s.byte == 'k');
		else
			CHECK("c13-read-canceled", res == PTHREAD_CANCELED);
	}
}

/* ---- case 14: a timed call which is no cancellation point runs its full time through a cancel ---- */
struct c14 { int rd; volatile int entered; int got; long ms; };

static void *c14_worker(void *a)
{
	struct c14 *s = (struct c14 *)a;
	struct pollfd pfd = { s->rd, POLLIN, 0 };
	struct timeval from, to;

	gettimeofday(&from, NULL);
	s->entered = 1;
	s->got = poll_nocancel(&pfd, 1, 500);
	gettimeofday(&to, NULL);
	s->ms = (to.tv_sec - from.tv_sec) * 1000 + (to.tv_usec - from.tv_usec) / 1000;
	return (void *)0xe01;
}

static void case14(void)
{
	int p[2];
	struct c14 s;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;

	if (pipe(p) != 0) { CHECK("c14-pipe", 0); return; }
	memset(&s, 0, sizeof(s));
	s.rd = p[0];
	pthread_create(&t, NULL, c14_worker, &s);
	while (!s.entered)
		sched_yield();
	usleep(100000);
	pthread_cancel(t);
	joined = timed_join(t, &res, &jrc);
	close(p[0]); close(p[1]);
	if (!joined) { CHECK("c14-join-timeout", 0); return; }
	CHECK("c14-nocancel-poll-full-time", res == (void *)0xe01 && s.got == 0 && s.ms >= 450);
}

/* ---- case 15: pthread_join is a cancellation point and leaves the target joinable ---- */
struct c15 { pthread_t target; volatile int entered; };

static void *c15_target(void *a)
{
	char b;
	read(*(int *)a, &b, 1);
	return (void *)0xf01;
}

static void *c15_joiner(void *a)
{
	struct c15 *s = (struct c15 *)a;
	s->entered = 1;
	pthread_join(s->target, NULL);
	return (void *)0xf02;
}

static void case15(void)
{
	int p[2];
	struct c15 s;
	pthread_t t;
	void *res = NULL, *tres = NULL;
	int jrc = 0, joined;
	char byte = 'j';

	if (pipe(p) != 0) { CHECK("c15-pipe", 0); return; }
	memset(&s, 0, sizeof(s));
	pthread_create(&s.target, NULL, c15_target, &p[0]);
	pthread_create(&t, NULL, c15_joiner, &s);
	while (!s.entered)
		sched_yield();
	usleep(20000);
	pthread_cancel(t);
	joined = timed_join(t, &res, &jrc);
	write(p[1], &byte, 1); /* lets the target, and a joiner the cancel did not reach, finish */
	CHECK("c15-join-canceled", joined && res == PTHREAD_CANCELED);
	if (!joined)
		return;
	joined = timed_join(s.target, &tres, &jrc);
	close(p[0]); close(p[1]);
	CHECK("c15-target-joinable-after", joined && jrc == 0 && tres == (void *)0xf01);
}

/* ---- case 16: PTHREAD_CANCEL_DISABLE defers the cancel to ENABLE + pthread_testcancel ---- */
struct c16 { int rd; volatile int entered, go; int survived, got, ran_past; };

static void *c16_worker(void *a)
{
	struct c16 *s = (struct c16 *)a;
	char b;

	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	s->entered = 1;
	spin_release(&s->go);
	pthread_testcancel();
	s->survived = 1;
	s->got = (int)read(s->rd, &b, 1); /* sleeps with a cancel pending */
	pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
	pthread_testcancel();
	s->ran_past = 1;
	return (void *)0x1001;
}

static void case16(void)
{
	int p[2];
	struct c16 s;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;
	char byte = 'd';

	if (pipe(p) != 0) { CHECK("c16-pipe", 0); return; }
	memset(&s, 0, sizeof(s));
	s.rd = p[0];
	pthread_create(&t, NULL, c16_worker, &s);
	while (!s.entered)
		sched_yield();
	pthread_cancel(t);
	s.go = 1;
	usleep(50000);
	write(p[1], &byte, 1);
	joined = timed_join(t, &res, &jrc);
	close(p[0]); close(p[1]);
	if (!joined) { CHECK("c16-join-timeout", 0); return; }
	CHECK("c16-disabled-defers", s.survived == 1 && s.got == 1);
	CHECK("c16-testcancel-after-enable", res == PTHREAD_CANCELED && s.ran_past == 0);
}

/* ---- case 17: a byte and a cancel arrive together: read returns the byte or leaves it in the pipe ---- */
struct c17 { int rd; volatile int got; };

static void *c17_worker(void *a)
{
	struct c17 *s = (struct c17 *)a;
	char b;
	if (read(s->rd, &b, 1) == 1)
		s->got = 1;
	pthread_testcancel();
	return (void *)0x1101;
}

static void case17(void)
{
	int p[2], i, lost = 0, stuck = 0;
	struct c17 s;
	void *res = NULL;
	int jrc = 0;
	char byte = 'r';

	if (pipe(p) != 0) { CHECK("c17-pipe", 0); return; }
	for (i = 0; i < 200 && !stuck && !lost; i++) {
		pthread_t t;
		struct pollfd pfd = { p[0], POLLIN, 0 };
		int left = 0;
		char b;

		s.rd = p[0]; s.got = 0;
		pthread_create(&t, NULL, c17_worker, &s);
		if (i & 1)
			usleep(200); /* half of the rounds find the reader asleep */
		write(p[1], &byte, 1);
		pthread_cancel(t);
		if (!timed_join(t, &res, &jrc)) { stuck = 1; break; }
		if (poll_nocancel(&pfd, 1, 0) == 1)
			left = read_nocancel(p[0], &b, 1) == 1;
		lost = s.got + left != 1;
	}
	close(p[0]); close(p[1]);
	CHECK("c17-no-hang", !stuck);
	CHECK("c17-byte-not-lost", !lost);
}

/* ---- case 18: a signal handler runs inside a blocked read, the cancel after it still acts ---- */
static volatile sig_atomic_t c18_hits;
static void c18_handler(int sig) { (void)sig; c18_hits++; }

/* a handler of another thread runs when that thread gets a processor; five seconds at most, then the checks fail */
static void wait_until(const volatile sig_atomic_t *mark)
{
	for (int i = 0; i < 500 && !*mark; i++)
		usleep(10000);
}

static void case18(void)
{
	int p[2];
	struct c6 c;
	pthread_t t;
	void *res = NULL;
	int jrc = 0, joined;

	if (pipe(p) != 0) { CHECK("c18-pipe", 0); return; }
	memset(&c, 0, sizeof(c));
	c.rd = p[0];
	signal(SIGUSR1, c18_handler);
	pthread_create(&t, NULL, c6_worker, &c);
	while (!c.entered)
		sched_yield();
	usleep(20000);
	pthread_kill(t, SIGUSR1);
	wait_until(&c18_hits);
	pthread_cancel(t);
	joined = timed_join(t, &res, &jrc);
	close(p[0]); close(p[1]);
	signal(SIGUSR1, SIG_DFL);
	CHECK("c18-canceled-after-handler", joined && res == PTHREAD_CANCELED && c18_hits == 1);
}

/* ---- cases 19-21: the cancel races the way into a sleep which the self-wake alone cannot end ---- */
static void *c19_sigsuspend(void *a)
{
	sigset_t none;
	(void)a;
	sigemptyset(&none);
	sigsuspend(&none);
	return (void *)0x1301;
}

struct c20 { pthread_mutex_t m; pthread_cond_t c; };

static void c20_unlock(void *a) { pthread_mutex_unlock((pthread_mutex_t *)a); }

static void *c20_condwait(void *a)
{
	struct c20 *s = (struct c20 *)a;
	pthread_mutex_lock(&s->m);
	pthread_cleanup_push(c20_unlock, &s->m);
	for (;;)
		pthread_cond_wait(&s->c, &s->m);
	pthread_cleanup_pop(0);
	return (void *)0x1401;
}

static void *c21_sleeper(void *a)
{
	(void)a;
	usleep(30 * 1000000);
	return (void *)0x1501;
}

/* create and cancel at once, `rounds` times; every thread has to end canceled */
static int cancel_at_once(void *(*fn)(void *), void *arg, int rounds)
{
	void *res = NULL;
	int jrc = 0, i;

	for (i = 0; i < rounds; i++) {
		pthread_t t;
		pthread_create(&t, NULL, fn, arg);
		if (i & 1)
			usleep(100);
		pthread_cancel(t);
		if (!timed_join(t, &res, &jrc) || res != PTHREAD_CANCELED)
			return 0;
	}
	return 1;
}

static void case19_21(void)
{
	struct c20 s;
	int ok;

	CHECK("c19-sigsuspend-race", cancel_at_once(c19_sigsuspend, NULL, 100));

	pthread_mutex_init(&s.m, NULL);
	pthread_cond_init(&s.c, NULL);
	ok = cancel_at_once(c20_condwait, &s, 100);
	CHECK("c20-condwait-race", ok);
	/* the mutex was dropped inside every wait and released by every handler */
	CHECK("c20-mutex-free-after", ok && pthread_mutex_trylock(&s.m) == 0);

	CHECK("c21-usleep-race", cancel_at_once(c21_sleeper, NULL, 100));
}

/* ---- case 22: the wake of a cancel gets through in a process which has replaced its image ---- */
static void *c22_reader(void *a)
{
	char b;

	read(*(int *)a, &b, 1);
	return (void *)0x2201; /* reached only if not canceled */
}

static int sleeping_read_is_canceled(void)
{
	static int p[2];
	pthread_t t;
	void *res = NULL;

	if (pipe(p) != 0 || pthread_create(&t, NULL, c22_reader, &p[0]) != 0)
		return 0;
	usleep(200 * 1000); /* the reader sleeps in the host */
	pthread_cancel(t);
	return timed_join(t, &res, NULL) && res == PTHREAD_CANCELED;
}

static void case22(void)
{
	char path[1024];
	uint32_t size = sizeof(path);
	int status = 0;
	pid_t child;

	if (_NSGetExecutablePath(path, &size) != 0) { CHECK("c22-own-path", 0); return; }
	child = fork();
	if (child == 0) {
		char *args[] = { path, "after-exec", NULL };

		execv(path, args);
		_exit(2);
	}
	CHECK("c22-canceled-after-exec", child > 0 && waitpid(child, &status, 0) == child &&
		WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* ---- case 23: a handler that leaves a read with siglongjmp leaves the cancellation point as well ---- */
struct c23 { int rd; volatile sig_atomic_t entered, left; ssize_t got; };

static sigjmp_buf c23_env;
static void c23_handler(int sig) { (void)sig; siglongjmp(c23_env, 1); }

static void *c23_worker(void *a)
{
	struct c23 *s = (struct c23 *)a;
	char b;

	if (sigsetjmp(c23_env, 1) == 0) {
		s->entered = 1;
		read(s->rd, &b, 1);
		return (void *)0x2301;
	}
	s->left = 1;
	s->got = read_nocancel(s->rd, &b, 1); /* the cancel arrives here and has to wait */
	pthread_testcancel();
	return (void *)0x2302;
}

static void left_by(int sig, const char *name)
{
	struct c23 s = { 0 };
	int p[2], joined, jrc = 0;
	pthread_t t;
	void *res = NULL;

	if (pipe(p) != 0) { CHECK("c23-pipe", 0); return; }
	s.rd = p[0];
	signal(sig, c23_handler);
	pthread_create(&t, NULL, c23_worker, &s);
	while (!s.entered)
		sched_yield();
	usleep(20000);
	pthread_kill(t, sig);
	wait_until(&s.left);
	usleep(20000);
	pthread_cancel(t);
	usleep(50000);
	write(p[1], "x", 1);
	joined = timed_join(t, &res, &jrc);
	close(p[0]); close(p[1]);
	signal(sig, SIG_DFL);
	CHECK(name, joined && res == PTHREAD_CANCELED && s.left && s.got == 1);
}

static void case23(void)
{
	left_by(SIGUSR1, "c23-left-by-a-handler");
	left_by(SIGCHLD, "c23-left-by-the-handler-of-a-child");
}

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "after-exec") == 0)
		_exit(sleeping_read_is_canceled() ? 0 : 1);

	case1();
	case2();
	case3();
	case4();
	case5();
	case6();
	case7();
	case8();
	case9();
	case10();
	case11();
	case12();
	case13();
	case14();
	case15();
	case16();
	case17();
	case18();
	case19_21();
	case22();
	case23();

	if (failed)
		printf("PROBE-FAIL thread-cancel: %d checks failed (checks=%d)\n", failed, checks);
	else
		printf("PROBE-OK thread-cancel: all checks (checks=%d)\n", checks);
	fflush(stdout);
	_exit(failed != 0);
}
