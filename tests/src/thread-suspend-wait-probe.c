/* thread-suspend-wait-probe.c - a sleeping thread does not notice that it is stopped and looked at.
 * A second thread does thread_suspend(), thread_get_state(), thread_resume() 50 times on a thread asleep in a call.
 *   poll, kevent, nanosleep         waits of the host: 0, after the whole timeout and no more than 20 % over it
 *   mach-msg, mach-msg-plain        with and without MACH_RCV_INTERRUPT: MACH_RCV_TIMED_OUT, same bounds
 *   semaphore, cond                 waits in the server: timed out, same bounds; cond may wake spuriously, no error
 *   message, post                   a message sent / a semaphore signalled while the sleeper is stopped arrives
 *   *-signal                        a signal with a handler, sent to the stopped sleeper in the middle of the stops,
 *                                   still interrupts the call, and nothing before it does
 * How long the stops take is up to the load of the machine, so the call is timed from the moment it has to return: its
 * timeout, or the message, post or signal. late= is what passed after that, held= the part of it spent stopped.
 * Output: TSW lines, then one line PROBE-OK/PROBE-FAIL thread-suspend-wait: ... A watchdog ends a hung case. */
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/semaphore.h>
#include <mach/thread_act.h>

#define STOPS 50
#define STOP_PAUSE_US 6000
#define TIMED_MS 1000
#define ARRIVAL_MS 10000 /* never runs out: an event ends these calls */
#define ANSWER_MS 750 /* for the return after the event */

enum during { NOTHING, SEND_MESSAGE, SIGNAL_SEMAPHORE, RAISE_SIGNAL };

static const char *volatile current_case = "start";
static int failures;
static volatile int entering, stops_over, handled;
static int wait_ms;
static int quiet_pipe[2], quiet_kq;
static mach_port_t port;
static semaphore_t sem;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static long spurious;

static double milliseconds(uint64_t ticks)
{
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	return (double)ticks * tb.numer / tb.denom / 1e6;
}

static uint64_t ticks(double ms)
{
	return (uint64_t)(ms / milliseconds(1));
}

static void *watchdog(void *arg)
{
	uint64_t start = mach_absolute_time();
	while (milliseconds(mach_absolute_time() - start) < 90e3)
		usleep(200000);
	printf("PROBE-FAIL timeout thread-suspend-wait: hung in case %s\n", current_case);
	fflush(stdout);
	_exit(1);
	return NULL;
}

/* Each call returns what it returned; a failed libc call returns -errno. */
static long sleep_poll(void)
{
	struct pollfd p = { quiet_pipe[0], POLLIN, 0 };
	int r = poll(&p, 1, wait_ms);
	return r < 0 ? -errno : r;
}

static long sleep_kevent(void)
{
	struct kevent ev;
	struct timespec ts = { wait_ms / 1000, (wait_ms % 1000) * 1000000L };
	int r = kevent(quiet_kq, NULL, 0, &ev, 1, &ts);
	return r < 0 ? -errno : r;
}

static long sleep_nanosleep(void)
{
	struct timespec ts = { wait_ms / 1000, (wait_ms % 1000) * 1000000L }, left;
	return nanosleep(&ts, &left) != 0 ? -errno : 0;
}

static long receive(mach_msg_option_t extra)
{
	struct { mach_msg_header_t header; char room[128]; } msg;
	memset(&msg, 0, sizeof(msg));
	kern_return_t kr = mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT | extra, 0, sizeof(msg), port,
		wait_ms, MACH_PORT_NULL);
	if (kr == MACH_MSG_SUCCESS && msg.header.msgh_id != 4242)
		return -1;
	return kr;
}

static long sleep_mach_msg(void) { return receive(MACH_RCV_INTERRUPT); }
static long sleep_mach_msg_plain(void) { return receive(0); }

static long sleep_semaphore(void)
{
	mach_timespec_t ts = { wait_ms / 1000, (wait_ms % 1000) * 1000000 };
	return semaphore_timedwait(sem, ts);
}

static long sleep_cond(void)
{
	struct timeval now;
	gettimeofday(&now, NULL);
	long long until = now.tv_sec * 1000000000LL + now.tv_usec * 1000LL + wait_ms * 1000000LL;
	struct timespec deadline = { until / 1000000000LL, until % 1000000000LL };
	int r;

	pthread_mutex_lock(&mutex);
	while ((r = pthread_cond_timedwait(&cond, &mutex, &deadline)) == 0)
		spurious++;
	pthread_mutex_unlock(&mutex);
	return r;
}

struct sleeper {
	long (*call)(void);
	long result;
	uint64_t started;
	uint64_t ended;
};

static void *sleeper_main(void *arg)
{
	struct sleeper *s = arg;

	s->started = mach_absolute_time();
	entering = 1;
	s->result = s->call();
	s->ended = mach_absolute_time();
	/* stay: a thread on its way out is not what the stops are about */
	while (!stops_over)
		usleep(5000);
	return NULL;
}

static void send_message(void)
{
	mach_msg_header_t msg;
	memset(&msg, 0, sizeof(msg));
	msg.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	msg.msgh_size = sizeof(msg);
	msg.msgh_remote_port = port;
	msg.msgh_id = 4242;
	kern_return_t kr = mach_msg(&msg, MACH_SEND_MSG, sizeof(msg), 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS) {
		printf("TSW-BAD case=%s send failed 0x%x\n", current_case, kr);
		failures++;
	}
}

static void on_signal(int sig) { handled++; }

/* The part of from..to that the stops covered, in milliseconds. */
static double held_ms(const uint64_t *began, const uint64_t *over, int stops, uint64_t from, uint64_t to)
{
	double held = 0;

	for (int i = 0; i < stops; i++) {
		uint64_t a = began[i] > from ? began[i] : from, b = over[i] < to ? over[i] : to;
		if (b > a)
			held += milliseconds(b - a);
	}
	return held;
}

/*
 * expected: the call's result. timeout_ms: what the call is given. With NOTHING during the stops it must sleep that long
 * and return at most 20 % of it later; an event must end it within ANSWER_MS.
 */
static void run(const char *name, long (*call)(void), int timeout_ms, enum during during, long expected)
{
	struct sleeper s = { call, -12345 };
	pthread_t thread;
	int stops = 0, unread = 0;
	uint64_t began[STOPS], over[STOPS], event_at = 0;

	current_case = name;
	wait_ms = timeout_ms;
	entering = stops_over = handled = 0;
	pthread_create(&thread, NULL, sleeper_main, &s);
	while (!entering)
		usleep(1000);
	usleep(50000);
	thread_act_t target = pthread_mach_thread_np(thread);
	for (int i = 1; i <= STOPS; i++) {
		x86_thread_state64_t state;
		mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;

		began[stops] = mach_absolute_time();
		if (thread_suspend(target) != KERN_SUCCESS)
			break;
		if (thread_get_state(target, x86_THREAD_STATE64, (thread_state_t)&state, &count) != KERN_SUCCESS ||
		    state.__rip == 0)
			unread++;
		if (during != NOTHING && i == (during == RAISE_SIGNAL ? STOPS / 2 : STOPS)) {
			event_at = mach_absolute_time();
			if (during == SEND_MESSAGE)
				send_message();
			else if (during == SIGNAL_SEMAPHORE)
				semaphore_signal(sem);
			else
				pthread_kill(thread, SIGUSR1);
		}
		thread_resume(target);
		over[stops++] = mach_absolute_time();
		usleep(STOP_PAUSE_US);
	}
	stops_over = 1;
	pthread_join(thread, NULL);

	const uint64_t due = during == NOTHING ? s.started + ticks(timeout_ms) : event_at;
	const double elapsed = milliseconds(s.ended - s.started);
	const double late = s.ended > due ? milliseconds(s.ended - due) : 0;
	const double held = s.ended > due ? held_ms(began, over, stops, due, s.ended) : 0;
	const char *bad = NULL;
	if (during == NOTHING ? elapsed < timeout_ms - 1 : event_at == 0 || s.ended < event_at)
		bad = "early";
	else if (s.result != expected)
		bad = "result";
	else if (stops != STOPS || unread != 0)
		bad = "stops";
	else if (late - held > (during == NOTHING ? timeout_ms * 0.2 : ANSWER_MS))
		bad = "late";
	else if (handled != (during == RAISE_SIGNAL))
		bad = "signal";
	if (bad)
		failures++;
	printf("TSW%s case=%s result=%ld/0x%lx expected=%ld ms=%.0f of %d late=%.1f held=%.1f stops=%d "
		"unread=%d handled=%d%s%s\n", bad ? "-BAD" : "", name, s.result, (unsigned long)s.result, expected, elapsed, timeout_ms, late, held, stops,
		unread, handled, bad ? " wrong=" : "", bad ? bad : "");
	fflush(stdout);
}

int main(void)
{
	pthread_t dog;
	struct sigaction sa;
	struct kevent change;

	pthread_create(&dog, NULL, watchdog, NULL);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal; /* no SA_RESTART */
	sigaction(SIGUSR1, &sa, NULL);
	if (pipe(quiet_pipe) != 0 || (quiet_kq = kqueue()) < 0 ||
	    mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
	    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS ||
	    semaphore_create(mach_task_self(), &sem, SYNC_POLICY_FIFO, 0) != KERN_SUCCESS) {
		printf("PROBE-FAIL thread-suspend-wait: setup, errno %d\n", errno);
		return 1;
	}
	EV_SET(&change, quiet_pipe[0], EVFILT_READ, EV_ADD, 0, 0, NULL);
	kevent(quiet_kq, &change, 1, NULL, 0, NULL);

	run("poll", sleep_poll, TIMED_MS, NOTHING, 0);
	run("kevent", sleep_kevent, TIMED_MS, NOTHING, 0);
	run("nanosleep", sleep_nanosleep, TIMED_MS, NOTHING, 0);
	run("mach-msg", sleep_mach_msg, TIMED_MS, NOTHING, MACH_RCV_TIMED_OUT);
	run("mach-msg-plain", sleep_mach_msg_plain, TIMED_MS, NOTHING, MACH_RCV_TIMED_OUT);
	run("semaphore", sleep_semaphore, TIMED_MS, NOTHING, KERN_OPERATION_TIMED_OUT);
	run("cond", sleep_cond, TIMED_MS, NOTHING, ETIMEDOUT);
	run("message", sleep_mach_msg, ARRIVAL_MS, SEND_MESSAGE, MACH_MSG_SUCCESS);
	run("post", sleep_semaphore, ARRIVAL_MS, SIGNAL_SEMAPHORE, KERN_SUCCESS);
	run("poll-signal", sleep_poll, ARRIVAL_MS, RAISE_SIGNAL, -EINTR);
	run("nanosleep-signal", sleep_nanosleep, ARRIVAL_MS, RAISE_SIGNAL, -EINTR);
	run("mach-msg-signal", sleep_mach_msg, ARRIVAL_MS, RAISE_SIGNAL, MACH_RCV_INTERRUPTED);
	run("semaphore-signal", sleep_semaphore, ARRIVAL_MS, RAISE_SIGNAL, KERN_ABORTED);

	printf("TSW spurious cond wakeups=%ld\n", spurious);
	if (failures)
		printf("PROBE-FAIL thread-suspend-wait: %d of 13 cases\n", failures);
	else
		printf("PROBE-OK thread-suspend-wait: 13 cases, %d stops each\n", STOPS);
	return failures != 0;
}
