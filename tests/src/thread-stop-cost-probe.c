/* thread-stop-cost-probe: thread_suspend, thread_get_state, thread_set_state and thread_resume from another thread, the
 * way a sampling profiler uses them.
 * Correctness: a stopped thread stays stopped, its registers can be read and written, the suspend count nests, resume
 * of a running thread is refused, suspends that follow a resume at once still stop it, a thread stopped in mach_msg
 * receives every message in order, and a thread may end while it is being stopped.
 * Cost: what one stop costs, as a multiple of one plain call to the server (semaphore_signal) measured here, so that
 * neither the machine nor its load decides. "stall" is the gap a running thread sees in its own time stamps across a
 * stop; "cycle" is what the caller of suspend, get_state and resume spends.
 * Prints STOP lines and one PROBE-OK / PROBE-FAIL line. Env: STOP_FACTOR (limit of each multiple), STOP_CYCLES. */
#include <mach/mach.h>
#include <mach/semaphore.h>
#include <mach/thread_act.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#define CYCLES_MAX 500
#define FACTOR     40.0
/* a measuring loop stops early rather than let the probe run out of its time */
#define PHASE_US   (30 * 1000000.0)
#define MARK_FIRST  0x5afe5afe00000001ULL
#define MARK_SECOND 0x5afe5afe00000002ULL

static const char *phase = "start";

static void die(const char *why)
{
	printf("PROBE-FAIL thread-stop-cost %s: %s\n", phase, why);
	fflush(stdout);
	_exit(1);
}

static void check(kern_return_t kr, const char *what)
{
	if (kr != KERN_SUCCESS) {
		printf("STOP %s returned %d\n", what, (int)kr);
		die(what);
	}
}

static void on_alarm(int sig)
{
	static const char text[] = "PROBE-FAIL timeout thread-stop-cost hung in ";

	(void)sig;
	write(1, text, sizeof(text) - 1);
	write(1, phase, strlen(phase));
	write(1, "\n", 1);
	_exit(1);
}

static double now_us(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1e6 + tv.tv_usec;
}

static inline uint64_t ticks(void)
{
	uint32_t lo, hi;
	__asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
	return ((uint64_t)hi << 32) | lo;
}

static double ticks_per_us;

static void calibrate(void)
{
	double start = now_us();
	uint64_t first = ticks();
	usleep(100000);
	ticks_per_us = (ticks() - first) / (now_us() - start);
}

static int by_value(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

struct spread { double median, p90, max; };

static struct spread spread_of(uint64_t *samples, int n)
{
	struct spread s;
	qsort(samples, n, sizeof(*samples), by_value);
	s.median = samples[n / 2] / ticks_per_us;
	s.p90 = samples[n * 9 / 10] / ticks_per_us;
	s.max = samples[n - 1] / ticks_per_us;
	return s;
}

/* wait for another thread to move a counter; bounded */
static void wait_change(const volatile uint64_t *counter, uint64_t seen, const char *what)
{
	double start = now_us();
	while (*counter == seen) {
		if (now_us() - start > 5e6)
			die(what);
		sched_yield();
	}
}

static void frozen(const volatile uint64_t *counter, const char *what)
{
	uint64_t seen = *counter;
	usleep(20000);
	if (*counter != seen)
		die(what);
}

/* ── a thread that keeps a mark in r15 and reports what it finds there ── */
static volatile uint64_t reg_seen, reg_count;
static volatile int reg_stop;

static void *reg_spinner(void *arg)
{
	(void)arg;
	__asm__ volatile(
		"movabsq $0x5afe5afe00000001, %%r15\n"
		"1:\n\t"
		"movq %%r15, %0\n\t"
		"incq %1\n\t"
		"cmpl $0, %2\n\t"
		"je 1b\n"
		: "=m"(reg_seen), "+m"(reg_count)
		: "m"(reg_stop)
		: "r15", "cc", "memory");
	return NULL;
}

static void correctness_running(void)
{
	pthread_t t;
	x86_thread_state64_t state;
	mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;
	thread_basic_info_data_t info;
	mach_msg_type_number_t info_count = THREAD_BASIC_INFO_COUNT;

	phase = "running";
	if (pthread_create(&t, NULL, reg_spinner, NULL) != 0)
		die("pthread_create");
	mach_port_t port = pthread_mach_thread_np(t);
	uintptr_t top = (uintptr_t)pthread_get_stackaddr_np(t);
	size_t size = pthread_get_stacksize_np(t);
	wait_change(&reg_count, 0, "the thread never ran");

	check(thread_suspend(port), "thread_suspend");
	frozen(&reg_count, "a suspended thread runs");
	check(thread_get_state(port, x86_THREAD_STATE64, (thread_state_t)&state, &count), "thread_get_state");
	if (state.__r15 != MARK_FIRST)
		die("r15 of the stopped thread is wrong");
	if (state.__rsp > top || state.__rsp <= top - size)
		die("rsp of the stopped thread is outside its stack");
	state.__r15 = MARK_SECOND;
	check(thread_set_state(port, x86_THREAD_STATE64, (thread_state_t)&state, count), "thread_set_state");

	check(thread_suspend(port), "second thread_suspend");
	check(thread_info(port, THREAD_BASIC_INFO, (thread_info_t)&info, &info_count), "thread_info");
	if (info.suspend_count != 2 || info.run_state != TH_STATE_STOPPED) {
		printf("STOP suspend_count=%d run_state=%d\n", (int)info.suspend_count, (int)info.run_state);
		die("suspended twice, reported otherwise");
	}
	check(thread_resume(port), "first thread_resume");
	frozen(&reg_count, "one resume of two let the thread run");
	uint64_t seen = reg_count;
	check(thread_resume(port), "second thread_resume");
	wait_change(&reg_count, seen, "the thread did not resume");
	wait_change((const volatile uint64_t *)&reg_seen, MARK_FIRST, "the register written while stopped was lost");
	if (reg_seen != MARK_SECOND)
		die("r15 after resume is wrong");
	if (thread_resume(port) == KERN_SUCCESS)
		die("resume of a running thread succeeded");

	/* each suspend finds the thread still leaving the handler of the one before */
	for (int i = 0; i < 300; i++) {
		check(thread_suspend(port), "thread_suspend in a row");
		check(thread_resume(port), "thread_resume in a row");
	}
	check(thread_suspend(port), "thread_suspend after the row");
	frozen(&reg_count, "a suspend right after a resume did not stop the thread");
	seen = reg_count;
	check(thread_resume(port), "thread_resume after the row");
	wait_change(&reg_count, seen, "the thread did not resume after the row");
	if (reg_seen != MARK_SECOND)
		die("r15 changed over the row");

	reg_stop = 1;
	pthread_join(t, NULL);
	printf("STOP correctness running ok\n");
}

/* ── a thread that runs and records the longest gap between its time stamps ── */
static volatile uint64_t gap_count, gap_max;
static volatile int gap_reset, gap_stop;

static void *gap_spinner(void *arg)
{
	uint64_t last = ticks(), longest = 0;

	(void)arg;
	while (!gap_stop) {
		uint64_t now = ticks();
		if (gap_reset) {
			longest = 0;
			gap_reset = 0;
		} else if (now - last > longest) {
			longest = now - last;
			gap_max = longest;
		}
		last = now;
		gap_count++;
	}
	return NULL;
}

static uint64_t cycle_ticks[CYCLES_MAX], stall_ticks[CYCLES_MAX];

static int running_cost(int cycles)
{
	pthread_t t;
	x86_thread_state64_t state;
	int n;

	phase = "running cost";
	if (pthread_create(&t, NULL, gap_spinner, NULL) != 0)
		die("pthread_create");
	mach_port_t port = pthread_mach_thread_np(t);
	wait_change(&gap_count, 0, "the thread never ran");

	double start = now_us();
	for (n = 0; n < cycles && now_us() - start < PHASE_US; n++) {
		mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;

		usleep(1000);
		gap_max = 0;
		gap_reset = 1;
		while (gap_reset)
			sched_yield();

		uint64_t a = ticks();
		kern_return_t suspended = thread_suspend(port);
		uint64_t held = gap_count;
		kern_return_t got = thread_get_state(port, x86_THREAD_STATE64, (thread_state_t)&state, &count);
		kern_return_t resumed = thread_resume(port);
		uint64_t b = ticks();
		check(suspended, "thread_suspend");
		check(got, "thread_get_state");
		check(resumed, "thread_resume");
		/* two iterations: the first one after the stop has stored the gap */
		wait_change(&gap_count, held, "the thread did not resume");
		wait_change(&gap_count, held + 1, "the thread did not resume");

		cycle_ticks[n] = b - a;
		stall_ticks[n] = gap_max;
	}
	gap_stop = 1;
	pthread_join(t, NULL);
	return n;
}

/* ── a thread that sleeps in mach_msg and counts what it receives ── */
struct note {
	mach_msg_header_t header;
	uint32_t number;
};

static mach_port_t inbox;
static volatile uint64_t received;
static volatile int sleeper_stop, out_of_order, receive_error;

static void *sleeper(void *arg)
{
	(void)arg;
	while (!sleeper_stop) {
		struct {
			struct note note;
			mach_msg_trailer_t trailer;
		} msg;
		kern_return_t kr = mach_msg(&msg.note.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), inbox, 100,
			MACH_PORT_NULL);
		if (kr == MACH_MSG_SUCCESS) {
			if (msg.note.number != (uint32_t)received)
				out_of_order = 1;
			received++;
		} else if (kr != MACH_RCV_TIMED_OUT) {
			receive_error = kr;
			break;
		}
	}
	return NULL;
}

static uint32_t sent;

static kern_return_t send_note(void)
{
	struct note note;

	memset(&note, 0, sizeof(note));
	note.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	note.header.msgh_size = sizeof(note);
	note.header.msgh_remote_port = inbox;
	note.number = sent++;
	return mach_msg(&note.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(note), 0, MACH_PORT_NULL, 5000,
		MACH_PORT_NULL);
}

static int sleeping_cost(int cycles)
{
	pthread_t t;
	x86_thread_state64_t state;
	int n = 0;

	phase = "sleeping";
	check(mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &inbox), "mach_port_allocate");
	check(mach_port_insert_right(mach_task_self(), inbox, inbox, MACH_MSG_TYPE_MAKE_SEND), "mach_port_insert_right");
	if (pthread_create(&t, NULL, sleeper, NULL) != 0)
		die("pthread_create");
	mach_port_t port = pthread_mach_thread_np(t);
	usleep(50000);

	double start = now_us();
	for (int i = 0; n < cycles && now_us() - start < PHASE_US; i++) {
		mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;
		kern_return_t posted = KERN_SUCCESS;

		usleep(1000);
		/* a message on its way to the thread when the stop arrives */
		if (i % 10 == 5)
			posted = send_note();
		uint64_t a = ticks();
		kern_return_t suspended = thread_suspend(port);
		kern_return_t got = thread_get_state(port, x86_THREAD_STATE64, (thread_state_t)&state, &count);
		/* and one for a thread that is stopped */
		if (i % 10 == 0 && posted == KERN_SUCCESS)
			posted = send_note();
		kern_return_t resumed = thread_resume(port);
		uint64_t b = ticks();
		check(suspended, "thread_suspend");
		check(got, "thread_get_state");
		check(resumed, "thread_resume");
		check(posted, "mach_msg send");
		if (i % 10 != 0 && i % 10 != 5)
			cycle_ticks[n++] = b - a;
	}

	double wait = now_us();
	while (received != sent && !receive_error && now_us() - wait < 5e6)
		usleep(1000);
	sleeper_stop = 1;
	pthread_join(t, NULL);
	if (receive_error) {
		printf("STOP mach_msg receive returned 0x%x\n", receive_error);
		die("receive failed");
	}
	if (received != sent || out_of_order) {
		printf("STOP sent=%u received=%llu out_of_order=%d\n", sent, (unsigned long long)received, out_of_order);
		die("messages lost or reordered");
	}
	printf("STOP correctness sleeping ok messages=%u\n", sent);
	return n;
}

/* ── threads that end while they are being stopped ── */
static semaphore_t plain;

static void *brief(void *arg)
{
	(void)arg;
	for (int i = 0; i < 20; i++)
		semaphore_signal(plain);
	return NULL;
}

static void exit_race(void)
{
	int stopped = 0;

	phase = "exit race";
	for (int i = 0; i < 200; i++) {
		pthread_t t;
		x86_thread_state64_t state;
		mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;

		if (pthread_create(&t, NULL, brief, NULL) != 0)
			die("pthread_create");
		mach_port_t port = pthread_mach_thread_np(t);
		if (i & 1)
			usleep(i % 7 * 100);
		if (thread_suspend(port) == KERN_SUCCESS) {
			thread_get_state(port, x86_THREAD_STATE64, (thread_state_t)&state, &count);
			thread_resume(port);
			stopped++;
		}
		if (pthread_join(t, NULL) != 0)
			die("pthread_join");
	}
	printf("STOP correctness exit race ok rounds=200 stopped=%d\n", stopped);
}

int main(void)
{
	int cycles = getenv("STOP_CYCLES") ? atoi(getenv("STOP_CYCLES")) : CYCLES_MAX;
	double factor = getenv("STOP_FACTOR") ? atof(getenv("STOP_FACTOR")) : FACTOR;
	static uint64_t rpc_ticks[CYCLES_MAX];

	if (cycles < 50 || cycles > CYCLES_MAX)
		cycles = CYCLES_MAX;
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGALRM, on_alarm);
	alarm(100);
	calibrate();
	check(semaphore_create(mach_task_self(), &plain, SYNC_POLICY_FIFO, 0), "semaphore_create");

	phase = "plain call";
	for (int i = 0; i < cycles; i++) {
		uint64_t a = ticks();
		semaphore_signal(plain);
		rpc_ticks[i] = ticks() - a;
	}
	struct spread rpc = spread_of(rpc_ticks, cycles);
	printf("STOP plain call us median=%.1f p90=%.1f max=%.1f\n", rpc.median, rpc.p90, rpc.max);

	correctness_running();

	int n = running_cost(cycles);
	if (n < 50)
		die("fewer than 50 cycles fit the time");
	struct spread running = spread_of(cycle_ticks, n);
	struct spread stall = spread_of(stall_ticks, n);
	printf("STOP running n=%d cycle us median=%.1f p90=%.1f max=%.1f stall us median=%.1f p90=%.1f max=%.1f\n", n,
		running.median, running.p90, running.max, stall.median, stall.p90, stall.max);

	n = sleeping_cost(cycles);
	if (n < 50)
		die("fewer than 50 cycles fit the time");
	struct spread sleeping = spread_of(cycle_ticks, n);
	printf("STOP sleeping n=%d cycle us median=%.1f p90=%.1f max=%.1f\n", n, sleeping.median, sleeping.p90, sleeping.max);

	exit_race();

	double running_x = running.median / rpc.median, stall_x = stall.median / rpc.median;
	double sleeping_x = sleeping.median / rpc.median;
	printf("STOP times the plain call: running=%.1f stall=%.1f sleeping=%.1f limit=%.1f\n", running_x, stall_x,
		sleeping_x, factor);
	phase = "cost";
	if (running_x > factor || stall_x > factor || sleeping_x > factor) {
		printf("PROBE-FAIL thread-stop-cost running=%.1f stall=%.1f sleeping=%.1f times one call, limit %.1f\n",
			running_x, stall_x, sleeping_x, factor);
		return 1;
	}
	printf("PROBE-OK thread-stop-cost plain_us=%.1f running=%.1f stall=%.1f sleeping=%.1f\n", rpc.median, running_x,
		stall_x, sleeping_x);
	return 0;
}
