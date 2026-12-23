/* kqueue-portset-probe: a port set watched by EVFILT_MACHPORT must keep being reported after a message that the
 * watcher was woken for is gone before the kqueue reads it. Two ways for it to be gone:
 *   direct-receive  a thread blocked in mach_msg on the set is handed the message;
 *   modify          a notification is pending, the message is received, then the knote is added again.
 * And the watcher must stop with the set:
 *   destroyed       the set is destroyed, the knote is added again before its last event is read; the event
 *                   has to arrive and the server has to go on serving.
 * Verdict: "PROBE-OK kqueue-portset 3/3 cases" or "PROBE-FAIL kqueue-portset N/3 cases". No headers: the few
 * Mach/kevent prototypes are declared here (all exported by libSystem). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>
#include <poll.h>

typedef unsigned int mp_t;
extern mp_t mach_task_self_;
extern int mach_port_allocate(mp_t, int, mp_t *);
extern int mach_port_insert_right(mp_t, mp_t, mp_t, int);
extern int mach_port_insert_member(mp_t, mp_t, mp_t);
extern int mach_port_mod_refs(mp_t, mp_t, int, int);
extern int mach_msg(void *, int, unsigned, unsigned, mp_t, unsigned, mp_t);
struct kev64 { uint64_t ident; int16_t filter; uint16_t flags; uint32_t fflags; int64_t data; uint64_t udata; uint64_t ext[2]; };
extern int kevent64(int, const struct kev64 *, int, struct kev64 *, int, unsigned, const struct timespec *);
extern int kqueue(void);
#define EVFILT_MACHPORT (-8)
#define EV_ADD 0x1
#define EV_EOF 0x8000
#define MACH_SEND_MSG 1
#define MACH_RCV_MSG 2
#define MACH_RCV_TIMEOUT 0x100
#define ROUNDS 3
#define SETTLE_MS 200

struct message { unsigned bits, size; mp_t remote, local, voucher; int id; };

static const char *current = "setup";

static void msleep(int ms) { poll(0, 0, ms); }

static void die(const char *what, int code)
{
	printf("PROBE-FAIL kqueue-portset %s failed (0x%x) in case %s\n", what, code, current);
	exit(1);
}

static void new_set(mp_t *set, mp_t *port)
{
	int kr;
	if ((kr = mach_port_allocate(mach_task_self_, 3 /* port set */, set)) != 0)
		die("set allocate", kr);
	if ((kr = mach_port_allocate(mach_task_self_, 1 /* receive */, port)) != 0)
		die("port allocate", kr);
	if ((kr = mach_port_insert_right(mach_task_self_, *port, *port, 20 /* make send */)) != 0)
		die("insert right", kr);
	if ((kr = mach_port_insert_member(mach_task_self_, *port, *set)) != 0)
		die("insert member", kr);
}

static void send_to(mp_t port)
{
	struct message m;
	int kr;
	memset(&m, 0, sizeof m);
	m.bits = 19 /* copy send */;
	m.size = sizeof m;
	m.remote = port;
	if ((kr = mach_msg(&m, MACH_SEND_MSG, sizeof m, 0, 0, 0, 0)) != 0)
		die("send", kr);
}

static int receive_from(mp_t name)
{
	char buffer[512];
	memset(buffer, 0, sizeof buffer);
	return mach_msg(buffer, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof buffer, name, 5000, 0);
}

struct receiver { mp_t set; int result; };

static void *receiver_thread(void *arg)
{
	struct receiver *r = arg;
	r->result = receive_from(r->set);
	return NULL;
}

static int watch(int kq, mp_t set)
{
	struct kev64 kev;
	struct timespec now = { 0, 0 };
	memset(&kev, 0, sizeof kev);
	kev.ident = set;
	kev.filter = EVFILT_MACHPORT;
	kev.flags = EV_ADD;
	return kevent64(kq, &kev, 1, NULL, 0, 0, &now);
}

/* A notification with nothing behind it makes kevent return early with no events, so wait by attempts. */
static int wait_event(int kq, struct kev64 *out, int attempts)
{
	struct timespec step = { 0, 100 * 1000000L };
	int i, n = 0;
	for (i = 0; i < attempts; i++) {
		memset(out, 0, sizeof *out);
		n = kevent64(kq, NULL, 0, out, 1, 0, &step);
		if (n != 0)
			break;
		msleep(10);
	}
	return n;
}

static int report(const char *name, int ok, const char *detail, int n, const struct kev64 *out)
{
	printf("PROBE case %s %s %s n=%d errno=%d ident=0x%llx flags=0x%x data=0x%llx\n", name, ok ? "ok" : "FAIL",
	    detail, n, errno, (unsigned long long)out->ident, out->flags, (unsigned long long)out->data);
	fflush(stdout);
	return ok;
}

static int case_direct_receive(void)
{
	mp_t set, port;
	struct kev64 out;
	int kq, round, n = 0;

	current = "direct-receive";
	new_set(&set, &port);
	memset(&out, 0, sizeof out);
	if ((kq = kqueue()) < 0 || watch(kq, set) != 0)
		die("watch", errno);
	for (round = 0; round < ROUNDS; round++) {
		struct receiver r = { set, -1 };
		pthread_t thread;
		msleep(SETTLE_MS);
		if (pthread_create(&thread, NULL, receiver_thread, &r) != 0)
			die("pthread_create", errno);
		msleep(SETTLE_MS);
		send_to(port);
		pthread_join(thread, NULL);
		if (r.result != 0)
			die("direct receive", r.result);
		wait_event(kq, &out, 3);
		/* nobody is receiving now, so this one has to reach the kqueue */
		msleep(SETTLE_MS);
		send_to(port);
		n = wait_event(kq, &out, 20);
		if (n != 1 || out.ident != set)
			return report(current, 0, "set no longer reported", n, &out);
		if ((n = receive_from(set)) != 0)
			die("drain", n);
		wait_event(kq, &out, 3);
		n = 1;
	}
	close(kq);
	return report(current, 1, "set reported every round", n, &out);
}

static int case_modify(void)
{
	mp_t set, port;
	struct kev64 out;
	int kq, n, kr;

	current = "modify";
	new_set(&set, &port);
	memset(&out, 0, sizeof out);
	if ((kq = kqueue()) < 0 || watch(kq, set) != 0)
		die("watch", errno);
	msleep(SETTLE_MS);
	send_to(port);
	msleep(SETTLE_MS);
	if ((kr = receive_from(set)) != 0)
		die("receive", kr);
	errno = 0;
	if (watch(kq, set) != 0)
		return report(current, 0, "second EV_ADD failed", -1, &out);
	msleep(SETTLE_MS);
	send_to(port);
	n = wait_event(kq, &out, 20);
	if (n != 1 || out.ident != set)
		return report(current, 0, "set no longer reported", n, &out);
	if ((kr = receive_from(set)) != 0)
		die("drain", kr);
	close(kq);
	return report(current, 1, "set reported", n, &out);
}

static int case_destroyed(void)
{
	mp_t set, port;
	struct kev64 out;
	int kq, n, kr;

	current = "destroyed";
	new_set(&set, &port);
	memset(&out, 0, sizeof out);
	if ((kq = kqueue()) < 0 || watch(kq, set) != 0)
		die("watch", errno);
	msleep(SETTLE_MS);
	if ((kr = mach_port_mod_refs(mach_task_self_, set, 3 /* port set */, -1)) != 0)
		die("set destroy", kr);
	msleep(SETTLE_MS);
	errno = 0;
	if (watch(kq, set) != 0)
		return report(current, 0, "second EV_ADD failed", -1, &out);
	msleep(SETTLE_MS);
	n = wait_event(kq, &out, 20);
	if (n != 1 || out.ident != set || !(out.flags & EV_EOF))
		return report(current, 0, "no end-of-set event", n, &out);
	close(kq);
	msleep(SETTLE_MS);
	new_set(&set, &port);
	send_to(port);
	if ((kr = receive_from(set)) != 0)
		die("receive after destroy", kr);
	return report(current, 1, "end of set reported, server goes on", n, &out);
}

int main(void)
{
	int passed = 0;
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(60);
	passed += case_direct_receive();
	passed += case_modify();
	passed += case_destroyed();
	printf("PROBE-%s kqueue-portset %d/3 cases\n", passed == 3 ? "OK" : "FAIL", passed);
	return passed == 3 ? 0 : 1;
}
