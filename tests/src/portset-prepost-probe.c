/* portset-prepost-probe: a port set answers "nothing" only while no member holds a message, also while a member comes
 * and goes and senders run beside the receiver. A Mach run loop depends on this: on every turn it adds the dispatch port
 * to the set of the mode, polls the set with timeout 0 and takes the port out again.
 * Cases:
 *   queued-then-join  a full port joins a set: five polls return its five messages in order, the sixth returns nothing
 *   churn             the receiver puts a port in the set, polls and takes it out again while a second member is written
 *                     by one thread and the port by another; no poll returns nothing while a send that had returned
 *                     before it is still queued, and no message is lost
 *   two-sets          a port of two sets: what a receive on one left in the queue, a receive on the other returns
 *   blocked-senders   senders waiting on a full port are let in by receives on its set, one sender for one receive
 * Verdict: "PROBE-OK portset-prepost 4/4 cases" or "PROBE-FAIL portset-prepost <case>: <what>". No Mach headers: the
 * few prototypes are declared here (all exported by libSystem). */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>

typedef unsigned int mp_t;
struct port_options { uint32_t flags; uint32_t qlimit; uint64_t reserved[2]; };
struct header { unsigned bits, size; mp_t remote, local, voucher; int id; };
struct buffer { struct header h; char trailer[64]; };

extern mp_t mach_task_self_;
extern int mach_port_construct(mp_t, struct port_options *, uint64_t, mp_t *);
extern int mach_port_allocate(mp_t, int, mp_t *);
extern int mach_port_insert_member(mp_t, mp_t, mp_t);
extern int mach_port_extract_member(mp_t, mp_t, mp_t);
extern int mach_port_mod_refs(mp_t, mp_t, int, int);
extern int mach_port_destroy(mp_t, mp_t);
extern int mach_msg(void *, int, unsigned, unsigned, mp_t, unsigned, mp_t);

#define RIGHT_PORT_SET 3
#define MPO_QLIMIT 0x2
#define MPO_INSERT_SEND_RIGHT 0x10
#define MACH_SEND_MSG 0x1
#define MACH_RCV_MSG 0x2
#define MACH_SEND_TIMEOUT 0x10
#define MACH_RCV_TIMEOUT 0x100
#define COPY_SEND 19
#define SEND_TIMED_OUT 0x10000004
#define RCV_TIMED_OUT 0x10004003

#define LIMIT 5
#define ROUNDS 3000
#define COVERED 100
#define CHURN_S 25
#define WAITERS 3
#define WAIT_MS 5000
#define CASE_LIMIT_S 40

static const char *current = "setup";
static volatile int cases_run;

static void fail(const char *what, long long got)
{
	printf("PROBE-FAIL portset-prepost %s: %s (0x%llx)\n", current, what, got);
	fflush(stdout);
	_exit(1);
}

static void expect(int got, int want, const char *what)
{
	if (got != want)
		fail(what, got);
}

static void *watchdog(void *arg)
{
	for (int seen = -1, idle = 0; idle < CASE_LIMIT_S; idle++) {
		if (seen != cases_run) {
			seen = cases_run;
			idle = 0;
		}
		sleep(1);
	}
	printf("PROBE-FAIL timeout portset-prepost %s: the case did not finish in %d s\n", current, CASE_LIMIT_S);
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

static mp_t set_new(void)
{
	mp_t set = 0;
	expect(mach_port_allocate(mach_task_self_, RIGHT_PORT_SET, &set), 0, "set allocate");
	return set;
}

/* A refused send hands the send right back with one more reference, so a port goes as a whole name. */
static void port_free(mp_t port)
{
	expect(mach_port_destroy(mach_task_self_, port), 0, "port destroy");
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

static int send_within(mp_t port, int id, unsigned ms)
{
	struct header h = { COPY_SEND, sizeof h, port, 0, 0, id };
	return mach_msg(&h, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof h, 0, 0, ms, 0);
}

static void send_msg(mp_t port, int id)
{
	expect(send_within(port, id, 0), 0, "send");
}

static int poll_msg(mp_t name, struct buffer *b)
{
	memset(b, 0, sizeof *b);
	return mach_msg(&b->h, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof *b, name, 0, 0);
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

static void expect_empty(mp_t name, const char *what)
{
	struct buffer b;
	expect(poll_msg(name, &b), RCV_TIMED_OUT, what);
}

static void case_queued_then_join(void)
{
	for (int round = 0; round < 50; round++) {
		mp_t port = port_new(LIMIT), quiet = port_new(1), set = set_new();
		if (round & 1)
			join(quiet, set);
		for (int id = 0; id < LIMIT; id++)
			send_msg(port, id);
		expect(send_within(port, LIMIT, 0), SEND_TIMED_OUT, "a send to the full port");
		join(port, set);
		for (int id = 0; id < LIMIT; id++)
			expect_msg(set, port, id, "a poll of the set for a message queued before the insert");
		expect_empty(set, "the drained set");
		port_free(port);
		port_free(quiet);
		set_free(set);
	}
}

/* sent counts the sends which have returned with success: each of them is queued or already received. */
struct writer { mp_t port; unsigned pause; volatile int sent, refused, stop; pthread_t thread; };

static void *write_thread(void *arg)
{
	struct writer *w = arg;
	for (int i = 0; !w->stop; i++) {
		int kr = send_within(w->port, w->sent, 0);
		if (kr == 0)
			__sync_add_and_fetch(&w->sent, 1);
		else if (kr == SEND_TIMED_OUT)
			w->refused++;
		else
			fail("send", kr);
		/* mostly slower than the receiver, so that the set is often empty; every so often a burst fills the queue */
		if (i % 24 >= LIMIT + 2)
			usleep(w->pause);
	}
	return 0;
}

/* One poll of the set. with_first says that the first writer's port is in it. Nothing is a right answer only when no
 * writer of a member had a send ahead of the receiver when the poll began. */
static int poll_members(mp_t name, struct writer *w[2], int received[2], int with_first, const char *what)
{
	struct buffer b;
	int before[2] = { __sync_add_and_fetch(&w[0]->sent, 0), __sync_add_and_fetch(&w[1]->sent, 0) };
	int kr = poll_msg(name, &b);
	if (kr == RCV_TIMED_OUT) {
		for (int i = with_first ? 0 : 1; i < 2; i++)
			if (before[i] > received[i])
				fail(what, (long long)i << 32 | (unsigned)(before[i] - received[i]));
		return 0;
	}
	expect(kr, 0, "receive");
	for (int i = 0; i < 2; i++)
		if (b.h.local == w[i]->port) {
			if (i == 0 && !with_first)
				fail("the set returned a message of the port which had left it", b.h.id);
			if (b.h.id != received[i])
				fail("a message was lost or came out of order", (long long)b.h.id << 32 | (unsigned)received[i]);
			received[i]++;
			return i + 1;
		}
	fail("the message came from another port", b.h.local);
	return 0;
}

static void case_churn(void)
{
	mp_t set = set_new();
	struct writer port = { port_new(LIMIT), 1500, 0, 0, 0 }, other = { port_new(LIMIT), 4000, 0, 0, 0 };
	struct writer *w[2] = { &port, &other };
	int received[2] = { 0, 0 }, joined_with_message = 0, nothing = 0;
	join(other.port, set);
	for (int i = 0; i < 2; i++)
		if (pthread_create(&w[i]->thread, 0, write_thread, w[i]))
			fail("pthread_create", errno);
	time_t end = time(0) + CHURN_S;
	for (int i = 0; (i < ROUNDS || joined_with_message < COVERED || nothing < COVERED) && time(0) < end; i++) {
		/* the run loop also polls its port directly, while it is in no set */
		if (i % 7 == 6) {
			struct buffer b;
			int before = __sync_add_and_fetch(&port.sent, 0);
			int kr = poll_msg(port.port, &b);
			if (kr == 0) {
				if (b.h.id != received[0])
					fail("a message was lost or came out of order", (long long)b.h.id << 32 | (unsigned)received[0]);
				received[0]++;
			} else {
				expect(kr, RCV_TIMED_OUT, "receive from the port");
				if (before > received[0])
					fail("the port in no set said nothing while it held a message", before - received[0]);
			}
		}
		joined_with_message += __sync_add_and_fetch(&port.sent, 0) > received[0];
		join(port.port, set);
		nothing += !poll_members(set, w, received, 1, "the set said nothing while a member held a message");
		leave(port.port, set);
		/* with the port gone the set still owes the other member */
		if (i % 5 == 4)
			nothing += !poll_members(set, w, received, 0, "after the extract the remaining member was not seen");
		if (i % 64 == 63)
			usleep(3000);
	}
	for (int i = 0; i < 2; i++) {
		w[i]->stop = 1;
		pthread_join(w[i]->thread, 0);
	}
	join(port.port, set);
	while (poll_members(set, w, received, 1, "the set said nothing while a member held a message"))
		;
	for (int i = 0; i < 2; i++)
		if (received[i] != w[i]->sent)
			fail("sent and received differ", (long long)w[i]->sent << 32 | (unsigned)received[i]);
	printf("portset-prepost churn: sent=%d/%d refused=%d/%d joined-with-message=%d nothing=%d\n", port.sent, other.sent,
		port.refused, other.refused, joined_with_message, nothing);
	if (joined_with_message < COVERED || nothing < COVERED || !port.sent || !other.sent)
		fail("the case did not exercise the race", (long long)joined_with_message << 32 | (unsigned)nothing);
	port_free(port.port);
	port_free(other.port);
	set_free(set);
}

static void case_two_sets(void)
{
	for (int round = 0; round < 50; round++) {
		mp_t port = port_new(LIMIT), set[2] = { set_new(), set_new() };
		if (round & 1) {
			join(port, set[0]);
			join(port, set[1]);
		}
		for (int id = 0; id < 4; id++)
			send_msg(port, id);
		if (!(round & 1)) {
			join(port, set[0]);
			join(port, set[1]);
		}
		for (int id = 0; id < 4; id++)
			expect_msg(set[(id ^ (round >> 1)) & 1], port, id, "what the other set left in the queue");
		expect_empty(set[0], "the first set");
		expect_empty(set[1], "the second set");
		send_msg(port, 4);
		leave(port, set[round >> 1 & 1]);
		expect_msg(set[!(round >> 1 & 1)], port, 4, "the set the port stayed in");
		port_free(port);
		set_free(set[0]);
		set_free(set[1]);
	}
}

struct blocked { mp_t port; int id, result; volatile int done; pthread_t thread; };

static void *blocked_send(void *arg)
{
	struct blocked *s = arg;
	s->result = send_within(s->port, s->id, WAIT_MS);
	__sync_add_and_fetch(&s->done, 1);
	return 0;
}

static int finished(struct blocked *s)
{
	int n = 0;
	for (int i = 0; i < WAITERS; i++)
		n += __sync_add_and_fetch(&s[i].done, 0);
	return n;
}

static void case_blocked_senders(void)
{
	for (int round = 0; round < 10; round++) {
		mp_t port = port_new(1), set = set_new();
		struct blocked s[WAITERS];
		int seen[WAITERS] = { 0 };
		join(port, set);
		send_msg(port, 0);
		for (int i = 0; i < WAITERS; i++) {
			s[i] = (struct blocked){ port, i + 1, 0, 0, 0 };
			if (pthread_create(&s[i].thread, 0, blocked_send, &s[i]))
				fail("pthread_create", errno);
		}
		usleep(30000);
		expect(finished(s), 0, "a send to a full port returned before any receive");
		expect_msg(set, port, 0, "the message which filled the port");
		for (int taken = 1; taken <= WAITERS; taken++) {
			struct buffer b;
			for (int ms = 0; finished(s) < taken; ms++) {
				if (ms == WAIT_MS)
					fail("a receive on the set let no sender in", taken);
				usleep(1000);
			}
			usleep(10000);
			expect(finished(s), taken, "one receive let in more than one sender");
			expect(poll_msg(set, &b), 0, "a poll of the set after a blocked send returned");
			if (b.h.local != port || b.h.id < 1 || b.h.id > WAITERS || seen[b.h.id - 1]++)
				fail("another message came out", b.h.id);
		}
		for (int i = 0; i < WAITERS; i++) {
			pthread_join(s[i].thread, 0);
			expect(s[i].result, 0, "blocked send");
		}
		expect_empty(set, "the set afterwards");
		port_free(port);
		set_free(set);
	}
}

int main(void)
{
	static const struct { const char *name; void (*run)(void); } cases[] = {
		{ "queued-then-join", case_queued_then_join },
		{ "churn", case_churn },
		{ "two-sets", case_two_sets },
		{ "blocked-senders", case_blocked_senders },
	};
	int count = sizeof cases / sizeof cases[0];
	pthread_t dog;
	setvbuf(stdout, 0, _IOLBF, 0);
	if (pthread_create(&dog, 0, watchdog, 0))
		fail("pthread_create", errno);
	for (int i = 0; i < count; i++) {
		current = cases[i].name;
		cases_run++;
		printf("portset-prepost %s\n", current);
		cases[i].run();
	}
	printf("PROBE-OK portset-prepost %d/%d cases\n", count, count);
	return 0;
}
