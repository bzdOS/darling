/* kqchan-probe: what a knote backed by darlingserver reports when its source or its channel goes away.
 * Cases: a destroyed port gives one EV_EOF event (XNU knote_vanish); re-adding a knote with an event pending keeps the
 * event and the kqueue usable; re-adding a process knote keeps its subscription; a channel closed under a live server
 * neither fails kevent64 nor spins, and the port can be registered again; re-adding a knote while its notification is on
 * the way, and deleting knotes whose ports have just been sent to, lose no event and leave the server working.
 * With PROBE_SERVER_KILL set (guest-probe.sh passes it on): instead of the cases, a child waits for a reply that will
 * never come, another runs its own code and asks nobody anything, and the parent waits on a knote; then the probe asks
 * for its server to be killed, and all three have to end by themselves.
 * Every wait of the cases has its own limit of a few seconds, so a call that has not returned in STUCK_SECONDS never
 * will: the probe then names the call, its round and its case. The time each case took is printed as well: a run that is
 * only slow, on a machine without a free processor, is not a hung one.
 * Prints "PROBE case ..." lines and a final "PROBE-OK ..." or "PROBE-FAIL ..." line. No Mach headers: the few
 * prototypes are declared here (all exported by libSystem). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <poll.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <sys/wait.h>

typedef unsigned int mp_t;
extern mp_t mach_task_self_;
extern int mach_port_allocate(mp_t, int, mp_t *);
extern int mach_port_insert_right(mp_t, mp_t, mp_t, int);
extern int mach_port_mod_refs(mp_t, mp_t, int, int);
extern int mach_msg(void *, int, unsigned, unsigned, mp_t, unsigned, mp_t);
struct kev64 { uint64_t ident; int16_t filter; uint16_t flags; uint32_t fflags; int64_t data; uint64_t udata; uint64_t ext[2]; };
extern int kevent64(int, const struct kev64 *, int, struct kev64 *, int, unsigned, const struct timespec *);
extern int kqueue(void);
extern int shutdown(int, int);
#define EVFILT_PROC (-5)
#define EVFILT_MACHPORT (-8)
#define EV_ADD 0x1
#define EV_DELETE 0x2
#define EV_VANISHED 0x200
#define EV_ERROR 0x4000
#define EV_EOF 0x8000
#define NOTE_EXIT 0x80000000u
#define MACH_SEND_MSG 1
#define MACH_RCV_MSG 2
#define FD_SCAN 4096
#define VANISH_ROUNDS 500
#define STUCK_SECONDS 20
#define RUN_SECONDS 100 /* less than the time limit of the run, or the run is cut before the watch can say where it is */

struct message { unsigned bits, size; mp_t remote, local, voucher; int id; };

static const char *current = "start";
/* the call the main thread is in, how many calls it has begun, and the round of the case, for the watch */
static const char *volatile call = "none";
static volatile unsigned calls;
static volatile int round_now;

static void msleep(int ms) { poll(0, 0, ms); }

static void enter(const char *name)
{
	call = name;
	calls++;
}

static long now_ms(void)
{
	struct timeval now;
	gettimeofday(&now, NULL);
	return now.tv_sec * 1000L + now.tv_usec / 1000;
}

static void *watch(void *unused)
{
	unsigned seen = calls;
	long begun = now_ms(), moved = begun;

	(void)unused;
	for (;;) {
		msleep(500);
		long now = now_ms();
		if (seen != calls) {
			seen = calls;
			moved = now;
		}
		if (now - moved < STUCK_SECONDS * 1000L && now - begun < RUN_SECONDS * 1000L)
			continue;
		printf("PROBE-FAIL timeout kqchan %s in case %s: %s, round %d, begun %ld ms ago, %ld ms into the run\n",
		    now - moved < STUCK_SECONDS * 1000L ? "too slow" : "hung", current, call, round_now, now - moved, now - begun);
		fflush(stdout);
		_exit(1);
	}
}

static mp_t new_port(void)
{
	mp_t port = 0;
	enter("new port");
	if (mach_port_allocate(mach_task_self_, 1 /* receive */, &port) != 0 ||
	    mach_port_insert_right(mach_task_self_, port, port, 20 /* make send */) != 0) {
		printf("PROBE-FAIL kqchan no port in case %s\n", current);
		exit(1);
	}
	return port;
}

static int send_to(mp_t port)
{
	struct message m;
	memset(&m, 0, sizeof m);
	m.bits = 19 /* copy send */;
	m.size = sizeof m;
	m.remote = port;
	enter("send");
	return mach_msg(&m, MACH_SEND_MSG, sizeof m, 0, 0, 0, 0);
}

static int receive_from(mp_t port)
{
	char buffer[512];
	memset(buffer, 0, sizeof buffer);
	enter("receive");
	return mach_msg(buffer, MACH_RCV_MSG, 0, sizeof buffer, port, 0, 0);
}

static void drop_receive(mp_t port)
{
	enter("drop the receive right");
	mach_port_mod_refs(mach_task_self_, port, 1 /* receive */, -1);
}

static int change(int kq, uint64_t ident, int filter, unsigned fflags, uint64_t udata)
{
	struct kev64 kev;
	struct timespec now = { 0, 0 };
	memset(&kev, 0, sizeof kev);
	kev.ident = ident;
	kev.filter = filter;
	kev.flags = EV_ADD;
	kev.fflags = fflags;
	kev.udata = udata;
	enter("add a knote");
	return kevent64(kq, &kev, 1, NULL, 0, 0, &now);
}

static int forget(int kq, uint64_t ident, int filter)
{
	struct kev64 kev;
	struct timespec now = { 0, 0 };
	memset(&kev, 0, sizeof kev);
	kev.ident = ident;
	kev.filter = filter;
	kev.flags = EV_DELETE;
	enter("delete a knote");
	return kevent64(kq, &kev, 1, NULL, 0, 0, &now);
}

static int wait_event(int kq, struct kev64 *out, int ms)
{
	struct timespec timeout = { ms / 1000, (ms % 1000) * 1000000L };
	memset(out, 0, sizeof *out);
	enter("wait for an event");
	errno = 0;
	return kevent64(kq, NULL, 0, out, 1, 0, &timeout);
}

static int report(const char *name, int ok, int n, const struct kev64 *out)
{
	printf("PROBE case %s %s n=%d errno=%d flags=0x%x fflags=0x%x udata=%llu\n", name, ok ? "ok" : "FAIL", n,
	    errno, out->flags, out->fflags, (unsigned long long)out->udata);
	fflush(stdout);
	return ok;
}

static int case_vanish(void)
{
	struct kev64 out, after;
	mp_t port = new_port();
	int kq = kqueue();

	memset(&out, 0, sizeof out);
	if (change(kq, port, EVFILT_MACHPORT, 0, 1) != 0)
		return report("vanish-add", 0, -1, &out);
	drop_receive(port);
	int n = wait_event(kq, &out, 3000);
	int ok = report("vanish", n == 1 && (out.flags & EV_EOF) && !(out.flags & (EV_VANISHED | EV_ERROR)), n, &out);
	n = wait_event(kq, &after, 200);
	ok &= report("vanish-once", n == 0, n, &after);
	close(kq);
	return ok;
}

// The guest closes the channel as soon as it has read that the port is gone, while the server may be sending on it.
static int case_vanish_many(void)
{
	struct kev64 out;
	int seen = 0;

	memset(&out, 0, sizeof out);
	for (int round = 0; round < VANISH_ROUNDS; round++) {
		round_now = round;
		mp_t port = new_port();
		int kq = kqueue();
		if (change(kq, port, EVFILT_MACHPORT, 0, 1) != 0)
			return report("vanish-many-add", 0, round, &out);
		drop_receive(port);
		if (wait_event(kq, &out, 3000) == 1 && (out.flags & EV_EOF))
			seen++;
		enter("close the kqueue");
		close(kq);
	}
	return report("vanish-many", seen == VANISH_ROUNDS, seen, &out);
}

static int case_add_pending(void)
{
	struct kev64 out;
	mp_t port = new_port();
	int kq = kqueue();

	memset(&out, 0, sizeof out);
	if (change(kq, port, EVFILT_MACHPORT, 0, 1) != 0 || send_to(port) != 0)
		return report("pending-setup", 0, -1, &out);
	msleep(300); // the notification is now queued on the channel
	errno = 0;
	int n = change(kq, port, EVFILT_MACHPORT, 0, 2);
	int ok = report("pending-add-again", n == 0, n, &out);
	n = wait_event(kq, &out, 3000);
	ok &= report("pending-event", n == 1 && out.udata == 2 && !(out.flags & EV_ERROR), n, &out);
	receive_from(port);
	n = wait_event(kq, &out, 200);
	ok &= report("pending-drained", n == 0, n, &out);
	// the server must still announce what arrives later
	send_to(port);
	n = wait_event(kq, &out, 3000);
	ok &= report("pending-next", n == 1 && out.udata == 2 && !(out.flags & EV_ERROR), n, &out);
	close(kq);
	return ok;
}

static int case_add_process(void)
{
	struct kev64 out;
	int go[2], status = 0;
	int kq = kqueue();

	memset(&out, 0, sizeof out);
	if (pipe(go) != 0)
		return report("process-pipe", 0, -1, &out);
	pid_t child = fork();
	if (child == 0) {
		char byte;
		close(go[1]);
		read(go[0], &byte, 1);
		_exit(0);
	}
	close(go[0]);
	int first = change(kq, child, EVFILT_PROC, NOTE_EXIT, 1);
	int second = change(kq, child, EVFILT_PROC, NOTE_EXIT, 2);
	write(go[1], "x", 1);
	close(go[1]);
	int n = wait_event(kq, &out, 5000);
	int ok = report("process-add-again", first == 0 && second == 0 && n == 1 && (out.fflags & NOTE_EXIT) && out.udata == 2,
	    n, &out);
	enter("wait for the child");
	waitpid(child, &status, 0);
	close(kq);
	return ok;
}

static long cpu_ms(void)
{
	struct rusage usage;
	getrusage(RUSAGE_SELF, &usage);
	return (usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) * 1000L +
	    (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1000;
}

static int case_channel_closed(void)
{
	static char open_before[FD_SCAN];
	struct kev64 out;
	mp_t port = new_port();
	int kq = kqueue();
	int closed = 0;

	memset(&out, 0, sizeof out);
	for (int fd = 0; fd < FD_SCAN; fd++)
		open_before[fd] = fcntl(fd, F_GETFD) >= 0;
	if (change(kq, port, EVFILT_MACHPORT, 0, 1) != 0)
		return report("channel-add", 0, -1, &out);
	// the descriptor that appeared is the channel
	for (int fd = 0; fd < FD_SCAN; fd++)
		if (!open_before[fd] && fcntl(fd, F_GETFD) >= 0 && shutdown(fd, 2) == 0)
			closed++;
	long before = cpu_ms();
	int n = wait_event(kq, &out, 1000);
	long spent = cpu_ms() - before;
	printf("PROBE case channel-closed channels=%d cpu_ms=%ld\n", closed, spent);
	int ok = report("channel-closed", closed == 1 && n == 0 && spent < 500, n, &out);
	errno = 0;
	int again = change(kq, port, EVFILT_MACHPORT, 0, 2);
	send_to(port);
	n = wait_event(kq, &out, 3000);
	ok &= report("channel-reopened", again == 0 && n == 1 && !(out.flags & EV_ERROR), n, &out);
	close(kq);
	return ok;
}

// races, not forced ones: many rounds of a request against a notification, and of a notification against the
// teardown of its channel
static int case_churn(void)
{
	struct kev64 out;
	mp_t port = new_port();
	int kq = kqueue();
	int round, n = 0;

	memset(&out, 0, sizeof out);
	if (change(kq, port, EVFILT_MACHPORT, 0, 1) != 0)
		return report("churn-add", 0, -1, &out);
	for (round = 0; round < 500; round++) {
		round_now = round;
		if (send_to(port) != 0 || change(kq, port, EVFILT_MACHPORT, 0, 1) != 0)
			break;
		n = wait_event(kq, &out, 3000);
		if (n != 1 || (out.flags & (EV_ERROR | EV_EOF)))
			break;
		receive_from(port);
	}
	printf("PROBE case churn-rearm rounds=%d\n", round);
	int ok = report("churn-rearm", round == 500, n, &out);
	close(kq);
	drop_receive(port);

	// deleting the knote closes its channel, while the server may be about to notify over it
	kq = kqueue();
	for (round = 0; round < 200; round++) {
		round_now = round;
		port = new_port();
		if (change(kq, port, EVFILT_MACHPORT, 0, 1) != 0 || send_to(port) != 0 || forget(kq, port, EVFILT_MACHPORT) != 0)
			break;
		drop_receive(port);
	}
	printf("PROBE case churn-delete rounds=%d\n", round);
	// the server must still be there and announce
	port = new_port();
	int added = change(kq, port, EVFILT_MACHPORT, 0, 2);
	send_to(port);
	n = wait_event(kq, &out, 3000);
	ok &= report("churn-delete", round == 200 && added == 0 && n == 1 && out.udata == 2 && !(out.flags & EV_ERROR), n, &out);
	close(kq);
	return ok;
}

static int departure(void)
{
	struct kev64 out;

	current = "departure";
	pid_t child = fork();
	if (child == 0) {
		receive_from(new_port()); // never answered: the thread sits in an RPC to the server
		printf("PROBE departure child returned from the receive\n");
		fflush(stdout);
		pause();
		_exit(1);
	}
	if (child > 0 && (child = fork()) == 0) {
		for (volatile unsigned long long turns = 0;; turns++)
			;
	}
	if (child < 0) {
		printf("PROBE-FAIL kqchan departure: no child\n");
		return 1;
	}
	msleep(500);
	int kq = kqueue();
	if (change(kq, new_port(), EVFILT_MACHPORT, 0, 1) != 0) {
		printf("PROBE-FAIL kqchan departure: no knote\n");
		return 1;
	}
	printf("PROBE kill-server\n");
	fflush(stdout);
	for (int reports = 0;;) {
		memset(&out, 0, sizeof out);
		errno = 0;
		int n = kevent64(kq, NULL, 0, &out, 1, 0, NULL);
		if (reports++ < 5) {
			report("departure-kevent", 0, n, &out);
		} else {
			msleep(100);
		}
	}
}

static int run_case(const char *name, int (*body)(void))
{
	long begun = now_ms();
	current = name;
	round_now = 0;
	int ok = body();
	printf("PROBE case-time %s %ld ms\n", name, now_ms() - begun);
	fflush(stdout);
	return ok;
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (getenv("PROBE_SERVER_KILL") != NULL)
		return departure();

	pthread_t guard;
	if (pthread_create(&guard, NULL, watch, NULL) != 0) {
		printf("PROBE-FAIL kqchan no thread for the watch\n");
		return 1;
	}

	int passed = 0;
	passed += run_case("vanish", case_vanish);
	passed += run_case("vanish-many", case_vanish_many);
	passed += run_case("pending", case_add_pending);
	passed += run_case("process", case_add_process);
	passed += run_case("channel", case_channel_closed);
	passed += run_case("churn", case_churn);

	printf("%s kqchan %d/6 cases\n", passed == 6 ? "PROBE-OK" : "PROBE-FAIL", passed);
	fflush(stdout);
	return passed == 6 ? 0 : 1;
}
