/* pset-members-probe: what a port set owes for each member: while a member holds a message, a receive on the set
 * returns it, whatever happened to the port, to its other sets and in whatever order. A Mach run loop depends on this:
 * its wake up port has a queue limit of 1 and sits in the port set of every mode, so a send refused because the port is
 * full has to mean that the next poll of the set returns the queued message.
 * Cases:
 *   many-sets            a port in 8 sets: each sees its message, and after one took it none of the others does
 *   queued-first         messages queued before the port joins come out of the set in order, also through a second set
 *   taken-by-one-set     the other set sees what one set left in the queue, and nothing once the queue is empty
 *   taken-from-port      the same when the message is received from the port itself
 *   leave-one-of-several leaving one set of 2 to 5 is a success whichever it is, also after any of the others were destroyed;
 *                        a second try is KERN_NOT_IN_SET, that set is silent and the others see the message
 *   one-winner           two threads wait on two sets of one port: one message wakes exactly one of them
 *   insert-while-waiting a thread waiting on a set gets the message of a port that joins then, queued or sent later
 *   extract-insert       a removed member is silent in that set only; after rejoining its queued message is seen again
 *   destroy-set          destroying any one set of a port leaves the others and later sets working
 *   large-message        MACH_RCV_LARGE with a short buffer names the member and leaves the message queued, for a
 *                        waiting and for a polling thread
 *   poll-after-send      a poll with timeout 0 right after another thread's send returned finds the message
 *   refused-then-poll    after a send refused by a full member port the poll returns the queued message
 *   coalesced-wakeups    threads send to a port with limit 1; the receiver on the set always sees the last state
 * Verdict: "PROBE-OK pset-members 13/13 cases" or "PROBE-FAIL pset-members <case>: <what>". No Mach headers: the
 * few prototypes are declared here (all exported by libSystem). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>

typedef unsigned int mp_t;
struct port_options { uint32_t flags; uint32_t qlimit; uint64_t reserved[2]; };
struct header { unsigned bits, size; mp_t remote, local, voucher; int id; };
struct large { struct header h; unsigned char body[64]; };
struct buffer { struct header h; unsigned char body[64]; char trailer[64]; };

extern mp_t mach_task_self_;
extern int mach_port_construct(mp_t, struct port_options *, uint64_t, mp_t *);
extern int mach_port_allocate(mp_t, int, mp_t *);
extern int mach_port_insert_member(mp_t, mp_t, mp_t);
extern int mach_port_extract_member(mp_t, mp_t, mp_t);
extern int mach_port_mod_refs(mp_t, mp_t, int, int);
extern int mach_port_destroy(mp_t, mp_t);
extern int mach_msg(void *, int, unsigned, unsigned, mp_t, unsigned, mp_t);

#define RIGHT_PORT_SET 3
#define NOT_IN_SET 0xc
#define MPO_QLIMIT 0x2
#define MPO_INSERT_SEND_RIGHT 0x10
#define MACH_SEND_MSG 0x1
#define MACH_RCV_MSG 0x2
#define MACH_RCV_LARGE 0x4
#define MACH_RCV_LARGE_IDENTITY 0x8
#define MACH_SEND_TIMEOUT 0x10
#define MACH_RCV_TIMEOUT 0x100
#define COPY_SEND 19
#define SEND_TIMED_OUT 0x10000004
#define RCV_TIMED_OUT 0x10004003
#define RCV_TOO_LARGE 0x10004004

#define SETS 8
#define MOST_SETS 5
#define ROUNDS 500
#define PRODUCERS 3
#define PER_PRODUCER 1000
#define WAIT_MS 5000
#define CASE_LIMIT_S 30

static const char *current = "setup";
static volatile int cases_run;

static void fail(const char *what, long long got)
{
	printf("PROBE-FAIL pset-members %s: %s (0x%llx)\n", current, what, got);
	fflush(stdout);
	_exit(1);
}

static void expect(int got, int want, const char *what)
{
	if (got != want)
		fail(what, got);
}

/* A wait without a timeout of its own that never returns ends the probe here. The limit is for one case, so that the
 * cases of a slow node do not add up to a failure. */
static void *watchdog(void *arg)
{
	for (int seen = -1, idle = 0; idle < CASE_LIMIT_S; idle++) {
		if (seen != cases_run) {
			seen = cases_run;
			idle = 0;
		}
		sleep(1);
	}
	printf("PROBE-FAIL timeout pset-members %s: the case did not finish in %d s\n", current, CASE_LIMIT_S);
	fflush(stdout);
	_exit(1);
	return arg;
}

static mp_t port_new(unsigned qlimit)
{
	struct port_options o = { MPO_QLIMIT | MPO_INSERT_SEND_RIGHT, qlimit, { 0, 0 } };
	mp_t port = 0;
	expect(mach_port_construct(mach_task_self_, &o, 0, &port), 0, "mach_port_construct");
	return port;
}

/* A refused send hands the destination right back to the sender, one more reference each time, so the name is
 * destroyed as a whole: releasing one reference and the receive right would leave a dead name behind. */
static void port_free(mp_t port)
{
	expect(mach_port_destroy(mach_task_self_, port), 0, "port destroy");
}

static mp_t set_new(void)
{
	mp_t set = 0;
	expect(mach_port_allocate(mach_task_self_, RIGHT_PORT_SET, &set), 0, "set allocate");
	return set;
}

static void set_free(mp_t set)
{
	expect(mach_port_mod_refs(mach_task_self_, set, RIGHT_PORT_SET, -1), 0, "set destroy");
}

static void join(mp_t port, mp_t set)
{
	expect(mach_port_insert_member(mach_task_self_, port, set), 0, "insert member");
}

static void leave(mp_t port, mp_t set)
{
	expect(mach_port_extract_member(mach_task_self_, port, set), 0, "extract member");
}

static int send_try(mp_t port, int id)
{
	struct header h = { COPY_SEND, sizeof h, port, 0, 0, id };
	return mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, 0, 0, 0);
}

static void send_msg(mp_t port, int id)
{
	expect(send_try(port, id), 0, "send");
}

static void send_large(mp_t port, int id)
{
	struct large m = { { COPY_SEND, sizeof m, port, 0, 0, id }, { 0 } };
	for (unsigned i = 0; i < sizeof m.body; i++)
		m.body[i] = (unsigned char)(i + id);
	expect(mach_msg(&m, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof m, 0, 0, 0, 0), 0, "send large");
}

static int receive(mp_t name, int options, unsigned size, unsigned timeout, struct buffer *b)
{
	memset(b, 0, sizeof *b);
	return mach_msg(&b->h, MACH_RCV_MSG | options, 0, size, name, timeout, 0);
}

static int poll_msg(mp_t name, struct buffer *b)
{
	return receive(name, MACH_RCV_TIMEOUT, sizeof *b, 0, b);
}

static void expect_empty(mp_t name, const char *what)
{
	struct buffer b;
	expect(poll_msg(name, &b), RCV_TIMED_OUT, what);
}

static void expect_msg(mp_t name, mp_t port, int id, const char *what)
{
	struct buffer b;
	expect(poll_msg(name, &b), 0, what);
	if (b.h.local != port)
		fail("the message came from another port", b.h.local);
	if (b.h.id != id)
		fail("another message came out", b.h.id);
}

/* A look at the set that takes nothing: the buffer holds the header only. */
static void expect_peek(mp_t set, mp_t port, const char *what)
{
	struct buffer b;
	expect(receive(set, MACH_RCV_LARGE | MACH_RCV_LARGE_IDENTITY | MACH_RCV_TIMEOUT, sizeof b.h, 0, &b),
		RCV_TOO_LARGE, what);
	if (b.h.local != port)
		fail("the set named another member", b.h.local);
}

/* A thread that waits on a set, with its own timeout so that a lost wakeup is reported. */
struct waiter { mp_t set; int options; unsigned size; unsigned timeout; int result; struct buffer b; pthread_t thread; };

static void *wait_thread(void *arg)
{
	struct waiter *w = arg;
	w->result = receive(w->set, MACH_RCV_TIMEOUT | w->options, w->size, w->timeout, &w->b);
	return 0;
}

static void waiter_start(struct waiter *w, mp_t set, int options, unsigned size, unsigned timeout)
{
	w->set = set;
	w->options = options;
	w->size = size;
	w->timeout = timeout;
	if (pthread_create(&w->thread, 0, wait_thread, w))
		fail("pthread_create", errno);
	usleep(30000);
}

static void case_many_sets(void)
{
	mp_t port = port_new(1), set[SETS];
	for (int i = 0; i < SETS; i++) {
		set[i] = set_new();
		join(port, set[i]);
	}
	for (int round = 0; round < 50; round++) {
		send_msg(port, round);
		for (int i = 0; i < SETS; i++)
			expect_peek(set[i], port, "a set of the port");
		expect_msg(set[round % SETS], port, round, "taking through one set");
		for (int i = 0; i < SETS; i++)
			expect_empty(set[i], "a set after the message was taken");
		expect_empty(port, "the port after the message was taken");
	}
	port_free(port);
	for (int i = 0; i < SETS; i++)
		set_free(set[i]);
}

static void case_queued_first(void)
{
	for (int round = 0; round < 20; round++) {
		mp_t port = port_new(5), other = port_new(5), a = set_new(), b = set_new();
		for (int id = 0; id < 3; id++)
			send_msg(port, id);
		join(port, a);
		for (int id = 0; id < 3; id++)
			expect_msg(a, port, id, "a message queued before the insert");
		expect_empty(a, "the drained set");
		send_msg(other, 7);
		join(other, a);
		join(other, b);
		expect_peek(b, other, "a second set joined with a message queued");
		expect_peek(a, other, "the first set after the second insert");
		expect_msg(b, other, 7, "taking through the second set");
		expect_empty(a, "the first set");
		port_free(port);
		port_free(other);
		set_free(a);
		set_free(b);
	}
}

static void case_taken_by_one_set(void)
{
	mp_t port = port_new(5), a = set_new(), b = set_new();
	join(port, a);
	join(port, b);
	for (int round = 0; round < 50; round++) {
		send_msg(port, 1);
		send_msg(port, 2);
		expect_msg(a, port, 1, "set a");
		expect_peek(b, port, "set b with one message left");
		expect_peek(a, port, "set a with one message left");
		expect_msg(b, port, 2, "set b");
		expect_empty(a, "set a after the queue emptied");
		expect_empty(b, "set b after the queue emptied");
	}
	port_free(port);
	set_free(a);
	set_free(b);
}

static void case_taken_from_port(void)
{
	mp_t port = port_new(1), a = set_new(), b = set_new();
	join(port, a);
	join(port, b);
	for (int round = 0; round < 100; round++) {
		send_msg(port, round);
		expect_peek(a, port, "set a");
		expect_peek(b, port, "set b");
		expect_msg(port, port, round, "receive from a member port");
		expect_empty(a, "set a after the port was emptied");
		expect_empty(b, "set b after the port was emptied");
	}
	/* taken while the port is in no set, after both saw it */
	send_msg(port, 1000);
	expect_peek(a, port, "set a");
	expect_peek(b, port, "set b");
	leave(port, a);
	leave(port, b);
	expect_msg(port, port, 1000, "receive from the port");
	join(port, a);
	join(port, b);
	expect_empty(a, "set a after the port was emptied");
	expect_empty(b, "set b after the port was emptied");
	send_msg(port, 1001);
	expect_peek(a, port, "set a, next message");
	expect_msg(b, port, 1001, "set b, next message");
	port_free(port);
	set_free(a);
	set_free(b);
}

/* destroyed is a mask of the sets that are gone before the port leaves one. The way its sets are linked depends on how
 * many there are and on which of them went, so every combination is a case of its own. */
static void leave_one(int sets, int leaves, unsigned destroyed)
{
	static char name[96];
	snprintf(name, sizeof name, "leave-one-of-several (set %d of %d, destroyed 0x%x)", leaves, sets, destroyed);
	current = name;
	mp_t port = port_new(1), set[MOST_SETS];
	for (int i = 0; i < sets; i++) {
		set[i] = set_new();
		join(port, set[i]);
	}
	send_msg(port, 1);
	for (int i = 0; i < sets; i++)
		expect_peek(set[i], port, "a set of the port");
	for (int i = 0; i < sets; i++)
		if (destroyed >> i & 1)
			set_free(set[i]);
	leave(port, set[leaves]);
	expect(mach_port_extract_member(mach_task_self_, port, set[leaves]), NOT_IN_SET, "extract the member again");
	for (int id = 1; id < 3; id++) {
		expect_empty(set[leaves], "the set the port has left");
		for (int i = 0; i < sets; i++)
			if (i != leaves && !(destroyed >> i & 1))
				expect_peek(set[i], port, "a set the port is still in");
		expect_msg(port, port, id, "receive from the port");
		send_msg(port, id + 1);
	}
	port_free(port);
	for (int i = 0; i < sets; i++)
		if (!(destroyed >> i & 1))
			set_free(set[i]);
}

static void case_leave_one_of_several(void)
{
	for (int sets = 2; sets <= MOST_SETS; sets++)
		for (int leaves = 0; leaves < sets; leaves++)
			for (unsigned destroyed = 0; destroyed < 1u << sets; destroyed++)
				if (!(destroyed >> leaves & 1))
					leave_one(sets, leaves, destroyed);
}

static void case_one_winner(void)
{
	for (int round = 0; round < 5; round++) {
		struct waiter x, y;
		mp_t port = port_new(1), a = set_new(), b = set_new();
		join(port, a);
		join(port, b);
		waiter_start(&x, a, 0, sizeof x.b, 500);
		waiter_start(&y, b, 0, sizeof y.b, 500);
		send_msg(port, round);
		pthread_join(x.thread, 0);
		pthread_join(y.thread, 0);
		if (!((x.result == 0 && y.result == RCV_TIMED_OUT) || (y.result == 0 && x.result == RCV_TIMED_OUT)))
			fail("not exactly one waiter got the message, results", (long long)x.result << 32 | (unsigned)y.result);
		expect_empty(a, "set a");
		expect_empty(b, "set b");
		port_free(port);
		set_free(a);
		set_free(b);
	}
}

static void case_insert_while_waiting(void)
{
	for (int round = 0; round < 10; round++) {
		struct waiter w;
		mp_t port = port_new(1), set = set_new();
		int queued = round & 1;
		if (queued)
			send_msg(port, round);
		waiter_start(&w, set, 0, sizeof w.b, WAIT_MS);
		join(port, set);
		if (!queued)
			send_msg(port, round);
		pthread_join(w.thread, 0);
		expect(w.result, 0, queued ? "a port with a queued message joined the set" : "a send after the insert");
		if (w.b.h.local != port || w.b.h.id != round)
			fail("the waiter got another message", w.b.h.id);
		expect_empty(set, "the set afterwards");
		port_free(port);
		set_free(set);
	}
}

static void case_extract_insert(void)
{
	mp_t port = port_new(1), a = set_new(), b = set_new();
	join(port, a);
	join(port, b);
	for (int round = 0; round < 50; round++) {
		send_msg(port, round);
		leave(port, a);
		expect_empty(a, "the set the port left");
		expect_peek(b, port, "the set the port stayed in");
		join(port, a);
		expect_peek(a, port, "the set joined again");
		leave(port, round & 1 ? a : b);
		leave(port, round & 1 ? b : a);
		expect_empty(a, "set a without members");
		expect_empty(b, "set b without members");
		join(port, a);
		join(port, b);
		expect_msg(round & 1 ? a : b, port, round, "after leaving and joining both");
		expect_empty(a, "set a");
		expect_empty(b, "set b");
	}
	port_free(port);
	set_free(a);
	set_free(b);
}

static void case_destroy_set(void)
{
	for (int round = 0; round < 30; round++) {
		mp_t port = port_new(1), set[3];
		for (int i = 0; i < 3; i++) {
			set[i] = set_new();
			join(port, set[i]);
		}
		send_msg(port, 1);
		int gone = round % 3, one = (gone + 1) % 3, two = (gone + 2) % 3;
		set_free(set[gone]);
		expect_peek(set[one], port, "a remaining set");
		expect_peek(set[two], port, "the other remaining set");
		set[gone] = set_new();
		join(port, set[gone]);
		expect_peek(set[gone], port, "a set joined after one was destroyed");
		set_free(set[one]);
		expect_msg(set[two], port, 1, "after two sets were destroyed");
		expect_empty(set[gone], "the newest set");
		send_msg(port, 2);
		expect_peek(set[two], port, "next message, old set");
		expect_msg(set[gone], port, 2, "next message, new set");
		/* every set destroyed with a message queued, then a fresh one */
		send_msg(port, 3);
		set_free(set[gone]);
		set_free(set[two]);
		set[0] = set_new();
		join(port, set[0]);
		expect_msg(set[0], port, 3, "a fresh set after all were destroyed");
		set_free(set[0]);
		port_free(port);
	}
}

static void check_large(mp_t set, mp_t port, int id)
{
	struct buffer b;
	expect(receive(set, MACH_RCV_LARGE | MACH_RCV_TIMEOUT, sizeof b.h, 0, &b), RCV_TOO_LARGE, "short buffer, no identity");
	if (b.h.size != sizeof(struct large))
		fail("wrong size reported without identity", b.h.size);
	for (int i = 0; i < 3; i++) {
		expect_peek(set, port, "short buffer, repeated");
	}
	expect(poll_msg(set, &b), 0, "full buffer");
	if (b.h.local != port || b.h.id != id || b.h.size != sizeof(struct large))
		fail("wrong message with the full buffer", b.h.id);
	for (unsigned i = 0; i < sizeof b.body; i++)
		if (b.body[i] != (unsigned char)(i + id))
			fail("wrong body byte", i);
}

static void case_large_message(void)
{
	mp_t port = port_new(1), a = set_new(), b = set_new();
	join(port, a);
	join(port, b);
	for (int round = 0; round < 10; round++) {
		struct waiter w;
		send_large(port, round);
		check_large(round & 1 ? a : b, port, round);
		/* a thread that waits with a short buffer gets the size, and every set still has the message */
		waiter_start(&w, a, MACH_RCV_LARGE | MACH_RCV_LARGE_IDENTITY, sizeof w.b.h, WAIT_MS);
		send_large(port, round + 100);
		pthread_join(w.thread, 0);
		expect(w.result, RCV_TOO_LARGE, "waiting with a short buffer");
		if (w.b.h.local != port || w.b.h.size != sizeof(struct large))
			fail("the waiter was told of another message", w.b.h.size);
		expect_peek(b, port, "the other set after a short waiter");
		check_large(a, port, round + 100);
		expect_empty(b, "set b");
	}
	port_free(port);
	set_free(a);
	set_free(b);
}

struct handoff { mp_t port; pthread_mutex_t lock; pthread_cond_t cond; int asked, sent; };

static void *send_on_request(void *arg)
{
	struct handoff *h = arg;
	pthread_mutex_lock(&h->lock);
	for (int i = 0; i < ROUNDS; i++) {
		while (h->asked <= i)
			pthread_cond_wait(&h->cond, &h->lock);
		pthread_mutex_unlock(&h->lock);
		send_msg(h->port, i);
		pthread_mutex_lock(&h->lock);
		h->sent = i + 1;
		pthread_cond_signal(&h->cond);
	}
	pthread_mutex_unlock(&h->lock);
	return 0;
}

static void case_poll_after_send(void)
{
	struct handoff h = { port_new(1), PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0 };
	mp_t set[4];
	pthread_t t;
	for (int i = 0; i < 4; i++) {
		set[i] = set_new();
		join(h.port, set[i]);
	}
	if (pthread_create(&t, 0, send_on_request, &h))
		fail("pthread_create", errno);
	for (int i = 0; i < ROUNDS; i++) {
		pthread_mutex_lock(&h.lock);
		h.asked = i + 1;
		pthread_cond_signal(&h.cond);
		while (h.sent <= i)
			pthread_cond_wait(&h.cond, &h.lock);
		pthread_mutex_unlock(&h.lock);
		expect_msg(set[i % 4], h.port, i, "poll right after the send");
	}
	pthread_join(t, 0);
	port_free(h.port);
	for (int i = 0; i < 4; i++)
		set_free(set[i]);
}

static void case_refused_then_poll(void)
{
	mp_t port = port_new(1), set[4];
	for (int i = 0; i < 4; i++) {
		set[i] = set_new();
		join(port, set[i]);
	}
	for (int i = 0; i < ROUNDS; i++) {
		send_msg(port, i);
		expect(send_try(port, -1), SEND_TIMED_OUT, "a send to the full port");
		expect_msg(set[i % 4], port, i, "poll after a refused send");
		expect_empty(set[(i + 1) % 4], "another set afterwards");
	}
	port_free(port);
	for (int i = 0; i < 4; i++)
		set_free(set[i]);
}

struct flood { mp_t port; volatile int state, refused; };

static void *produce(void *arg)
{
	struct flood *f = arg;
	for (int i = 0; i < PER_PRODUCER; i++) {
		__sync_add_and_fetch(&f->state, 1);
		int kr = send_try(f->port, 0);
		if (kr == SEND_TIMED_OUT)
			__sync_add_and_fetch(&f->refused, 1);
		else if (kr)
			fail("send", kr);
	}
	return 0;
}

static void case_coalesced_wakeups(void)
{
	struct flood f = { port_new(1), 0, 0 };
	mp_t set[3];
	pthread_t t[PRODUCERS];
	int seen = 0, received = 0;
	for (int i = 0; i < 3; i++) {
		set[i] = set_new();
		join(f.port, set[i]);
	}
	for (int i = 0; i < PRODUCERS; i++)
		if (pthread_create(&t[i], 0, produce, &f))
			fail("pthread_create", errno);
	/* a refusal promises that a message is still to be received after the state was changed */
	while (seen < PRODUCERS * PER_PRODUCER) {
		struct buffer b;
		int kr = receive(set[0], MACH_RCV_TIMEOUT, sizeof b, WAIT_MS, &b);
		if (kr)
			fail("no wakeup although the state changed, seen", (long long)seen << 32 | (unsigned)kr);
		received++;
		seen = __sync_add_and_fetch(&f.state, 0);
	}
	for (int i = 0; i < PRODUCERS; i++)
		pthread_join(t[i], 0);
	printf("pset-members %s: changes=%d refused=%d received=%d\n", current, seen, f.refused, received);
	port_free(f.port);
	for (int i = 0; i < 3; i++)
		set_free(set[i]);
}

int main(void)
{
	static const struct { const char *name; void (*run)(void); } cases[] = {
		{ "many-sets", case_many_sets },
		{ "queued-first", case_queued_first },
		{ "taken-by-one-set", case_taken_by_one_set },
		{ "taken-from-port", case_taken_from_port },
		{ "leave-one-of-several", case_leave_one_of_several },
		{ "one-winner", case_one_winner },
		{ "insert-while-waiting", case_insert_while_waiting },
		{ "extract-insert", case_extract_insert },
		{ "destroy-set", case_destroy_set },
		{ "large-message", case_large_message },
		{ "poll-after-send", case_poll_after_send },
		{ "refused-then-poll", case_refused_then_poll },
		{ "coalesced-wakeups", case_coalesced_wakeups },
	};
	int count = sizeof cases / sizeof cases[0];
	pthread_t dog;
	setvbuf(stdout, 0, _IOLBF, 0);
	if (pthread_create(&dog, 0, watchdog, 0))
		fail("pthread_create", errno);
	for (int i = 0; i < count; i++) {
		current = cases[i].name;
		cases_run++;
		printf("pset-members %s\n", current);
		cases[i].run();
	}
	printf("PROBE-OK pset-members %d/%d cases\n", count, count);
	return 0;
}
