/* guest-handler-stack-probe.c - a guest signal handler runs on a guest stack, at whatever moment the signal comes.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-handler-stack-probe.c
 * PURPOSE: the guest's system calls are executed by the loader on a signal stack of its own, and a signal can arrive
 *   while one is being entered or left. One thread makes system calls without a pause; another sends it SIGCHLD,
 *   SIGUSR1 and SIGUSR2 (SA_ONSTACK, with a guest sigaltstack). Every handler checks that its own frame is on the
 *   thread's stack or on that sigaltstack, then waits in an interruptible call, so that the other signals land on top
 *   of it. Its own signal must not: without SA_NODEFER it is blocked until the handler returns. The signals come in
 *   bursts: after each one the target must return to its own calls.
 *   Before that one thread measures what is left of the signal stack of the library after 2, 3 and 5 handlers
 *   interrupted each other: the handlers of the application do not run there, so nesting must not eat it. The stack
 *   has to be unmapped once that thread is gone.
 *   PROBE_CASE=nested-msg instead: the main thread waits in mach_msg, a handler without SA_ONSTACK waits in another
 *   mach_msg on top of it, the reply of the first arrives and a second signal interrupts the handler. Both waits
 *   have to get their message, with the second handler on the interrupted stack and on the sigaltstack.
 *   PROBE_CASE=held-return and held-left instead: a handler on a small sigaltstack is cut by a second one, which takes
 *   a third signal 1000 times in turn, far more than the loader can set aside at once. Each third handler returns
 *   (held-return) or leaves by siglongjmp (held-left). Then the second handler has to return.
 * INTERFACE: env STORM_SECONDS (20) - how long to run; PROBE_CASE - nested-msg, held-return, held-left. Prints one
 *   verdict line, exit 0 or 3:
 *   PROBE-OK guest-handler-stack-probe calls=<N> chld=<N> usr1=<N> usr2=<N> nested=<N> libstack_left=<2>/<3>/<5>
 *   PROBE-OK guest-handler-stack-probe case=nested-msg rounds=2
 *   PROBE-OK guest-handler-stack-probe case=held-return|held-left rounds=1000
 *   PROBE-FAIL guest-handler-stack-probe <what is wrong> ...
 * END_AI_HEADER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/time.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>

#define NAME "guest-handler-stack-probe"
#define ALT_SIZE (128 * 1024)
#define STALL_SECONDS 15
#define BURST 24 /* signals sent without waiting for the target */

static char* thread_stack;
static size_t stack_size;
static char alt_stack[ALT_SIZE];
static volatile sig_atomic_t chld, usr1, usr2, nested, depth, stop, ready;
static volatile unsigned long calls;
static volatile sig_atomic_t running[NSIG]; /* the handler of this signal has not returned */

static int inside(const volatile void* p, const char* base, size_t size) {
	return (uintptr_t)p >= (uintptr_t)base && (uintptr_t)p < (uintptr_t)base + size;
}

/* the process may not survive what made it fail: the verdict is written where the failure is seen */
static void fail_now(const char* what, int detail, const volatile void* at) {
	char line[240];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL " NAME " %s (%d) at=%p calls=%lu chld=%d usr1=%d usr2=%d\n", what,
	    detail, (const void*)at, calls, (int)chld, (int)usr1, (int)usr2);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}

/* the probe ran out of its own time: the one failure a list may ask again on a starved machine */
static void out_of_time(const char* what, int detail) {
	char line[200];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL timeout " NAME " %s (%d) calls=%lu chld=%d usr1=%d usr2=%d\n", what, detail, calls,
	    (int)chld, (int)usr1, (int)usr2);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}

/* START_STACK_HANDLER */
static void on_signal(int number) {
	volatile unsigned char mark[256];
	struct timeval wait = { 0, 200 };
	int saved = errno;
	size_t i;

	if (!inside(mark, thread_stack, stack_size) && !inside(mark, alt_stack, ALT_SIZE)) {
		fail_now("handler on a stack the guest does not own, signal", number, mark);
	}
	if (running[number]) {
		fail_now("handler entered again while its signal is blocked, signal", number, mark);
	}
	running[number] = 1;
	for (i = 0; i < sizeof(mark); ++i) {
		mark[i] = (unsigned char)(number + i);
	}
	if (depth++ > 0) {
		++nested;
	}
	select(0, NULL, NULL, NULL, &wait);
	(void)getppid();
	for (i = 0; i < sizeof(mark); ++i) {
		if (mark[i] != (unsigned char)(number + i)) {
			fail_now("handler frame overwritten, signal", number, &mark[i]);
		}
	}
	--depth;
	running[number] = 0;
	if (number == SIGCHLD) {
		++chld;
	} else if (number == SIGUSR1) {
		++usr1;
	} else {
		++usr2;
	}
	errno = saved;
}
/* END_STACK_HANDLER */

/* START_STACK_TARGET */
static void* target(void* unused) {
	stack_t alt;
	volatile char here = 0;
	int sink = open("/dev/null", O_WRONLY);
	(void)unused;

	stack_size = pthread_get_stacksize_np(pthread_self());
	thread_stack = (char*)pthread_get_stackaddr_np(pthread_self()) - stack_size;
	memset(&alt, 0, sizeof(alt));
	alt.ss_sp = alt_stack;
	alt.ss_size = ALT_SIZE;
	if (sink < 0 || sigaltstack(&alt, NULL) != 0 || !inside(&here, thread_stack, stack_size)) {
		fail_now("setup of the target thread, errno", errno, &here);
	}
	ready = 1;
	while (!stop) {
		(void)getppid();
		(void)write(sink, "x", 1);
		++calls;
	}
	return NULL;
}
/* END_STACK_TARGET */

/* START_LIBRARY_STACK_DEPTH */
#define LIBRARY_PAINT 0xa5
#define LIBRARY_LEFT_MIN (16 * 1024)

struct linux_stack {
	unsigned char* sp;
	int flags;
	size_t size;
};
typedef long (*linux_syscall_fn)(long, long, long, long, long, long, int);

static volatile int level, levels, reached;
static const int ladder[] = { SIGUSR1, SIGUSR2, SIGHUP, SIGINT, SIGTERM };
static long library_left[3] = { -1, -1, -1 };
static unsigned char* depth_library;

/* the raw syscall stub of libsystem_kernel, as it is or with its syscall made a trap by the loader */
static linux_syscall_fn find_linux_syscall(void) {
	static const unsigned char head[] = { 0x8b, 0x44, 0x24, 0x08, 0x49, 0x89, 0xca, 0x0f };
	uint32_t image;

	for (image = 0; image < _dyld_image_count(); ++image) {
		const char* name = _dyld_get_image_name(image);
		unsigned long size = 0, at;
		uint8_t* text;

		if (name == NULL || strstr(name, "libsystem_kernel") == NULL) {
			continue;
		}
		text = getsectiondata((const struct mach_header_64*)_dyld_get_image_header(image), "__TEXT", "__text", &size);
		for (at = 0; text != NULL && at + sizeof(head) + 2 <= size; ++at) {
			if (memcmp(text + at, head, sizeof(head)) == 0 && (text[at + 8] == 0x05 || text[at + 8] == 0x0b)
			    && text[at + 9] == 0xc3) {
				return (linux_syscall_fn)(uintptr_t)(text + at);
			}
		}
	}
	return NULL;
}

static void on_ladder(int number) {
	int mine = ++level;
	(void)number;

	if (mine < levels) {
		pthread_kill(pthread_self(), ladder[mine]);
		while (reached < levels) {
			usleep(100);
		}
	} else {
		reached = mine;
	}
}

static void* depth_thread(void* unused) {
	static const int nests[] = { 2, 3, 5 };
	linux_syscall_fn raw = find_linux_syscall();
	struct linux_stack library = { 0 };
	struct sigaction action;
	sigset_t all, before;
	size_t i, left;
	(void)unused;

	/* 131: sigaltstack in the Linux numbering; it reports the stack the kernel knows, the library's own */
	if (raw == NULL || raw(0, (long)&library, 0, 0, 0, 0, 131) != 0 || library.sp == NULL || library.size < 4096) {
		fail_now("the signal stack of the library was not found, raw syscall stub", raw != NULL, NULL);
	}
	depth_library = library.sp;
	/* no sigaltstack: whatever does not move to the thread stack stays on the one of the library */
	for (i = 0; i < sizeof(ladder) / sizeof(ladder[0]); ++i) {
		memset(&action, 0, sizeof(action));
		action.sa_handler = on_ladder;
		sigaction(ladder[i], &action, NULL);
	}
	sigfillset(&all);
	for (i = 0; i < 3; ++i) {
		level = reached = 0;
		levels = nests[i];
		/* nothing of this thread is on that stack while it runs here */
		pthread_sigmask(SIG_BLOCK, &all, &before);
		memset(library.sp, LIBRARY_PAINT, library.size);
		pthread_sigmask(SIG_SETMASK, &before, NULL);
		pthread_kill(pthread_self(), ladder[0]);
		while (reached < levels) {
			usleep(100);
		}
		for (left = 0; left < library.size && library.sp[left] == LIBRARY_PAINT; ++left) {
		}
		library_left[i] = (long)left;
		printf(NAME " libstack nest=%d left=%zu of %zu\n", nests[i], left, library.size);
	}
	return NULL;
}

/* START_LIBRARY_STACK_RELEASE */
/* a write() from memory which is not mapped fails with EFAULT */
static void expect_released(const unsigned char* address) {
	int ends[2], attempt;
	char byte;

	if (pipe(ends) != 0) {
		fail_now("pipe", errno, NULL);
	}
	/* the join returns before the thread is gone */
	for (attempt = 0; attempt < 500; ++attempt) {
		if (write(ends[1], address, 1) < 0 && errno == EFAULT) {
			break;
		}
		if (read(ends[0], &byte, 1) != 1) {
			fail_now("read of the pipe", errno, NULL);
		}
		usleep(10000);
	}
	close(ends[0]);
	close(ends[1]);
	if (attempt == 500) {
		fail_now("the signal stack of the library outlives its thread", 0, NULL);
	}
}
/* END_LIBRARY_STACK_RELEASE */

static void measure_library_stack(void) {
	pthread_t thread;
	size_t i;

	if (pthread_create(&thread, NULL, depth_thread, NULL) != 0) {
		fail_now("pthread_create of the depth thread", errno, NULL);
	}
	pthread_join(thread, NULL);
	expect_released(depth_library);
	for (i = 0; i < 3; ++i) {
		if (library_left[i] >= 0 && library_left[i] < LIBRARY_LEFT_MIN) {
			fail_now("the signal stack of the library is nearly used up, bytes left", (int)library_left[i], NULL);
		}
	}
}
/* END_LIBRARY_STACK_DEPTH */

/* START_CASE_NESTED_MSG */
static mach_port_t outer_port, inner_port;
static volatile int inner_waiting, second_done, outer_got, inner_got, round_done;
static pthread_t waiter;

static mach_port_t new_port(void) {
	mach_port_t port = MACH_PORT_NULL;

	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS
	    || mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
		fail_now("mach_port_allocate", 0, NULL);
	}
	return port;
}

static int receive(mach_port_t port) {
	struct {
		mach_msg_header_t header;
		char room[64];
	} message;

	memset(&message, 0, sizeof(message));
	if (mach_msg(&message.header, MACH_RCV_MSG, 0, sizeof(message), port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL)
	    != MACH_MSG_SUCCESS) {
		return -1;
	}
	return message.header.msgh_id;
}

static void post(mach_port_t port, int id) {
	mach_msg_header_t message;

	memset(&message, 0, sizeof(message));
	message.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	message.msgh_size = sizeof(message);
	message.msgh_remote_port = port;
	message.msgh_id = id;
	if (mach_msg(&message, MACH_SEND_MSG, sizeof(message), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL)
	    != MACH_MSG_SUCCESS) {
		fail_now("mach_msg send", id, NULL);
	}
}

static void on_waiting(int number) {
	(void)number;
	inner_waiting = 1;
	inner_got = receive(inner_port);
}

static void on_interrupting(int number) {
	(void)number;
	(void)getppid();
	second_done = 1;
}

static void* feeder(void* unused) {
	(void)unused;
	usleep(200000); /* the waiter is in its mach_msg */
	pthread_kill(waiter, SIGUSR1);
	while (!inner_waiting) {
		usleep(1000);
	}
	usleep(100000); /* and the handler in its own */
	post(outer_port, 1);
	usleep(100000);
	pthread_kill(waiter, SIGUSR2);
	while (!second_done) {
		usleep(1000);
	}
	usleep(100000);
	post(inner_port, 2);
	return NULL;
}

static void* watchdog(void* unused) {
	int round = round_done, seconds;
	(void)unused;

	for (seconds = 0; seconds < STALL_SECONDS && round_done == round; ++seconds) {
		sleep(1);
	}
	if (round_done == round) {
		out_of_time("case=nested-msg no message, state", inner_waiting * 100 + second_done * 10 + outer_got);
	}
	return NULL;
}

static int case_nested_msg(void) {
	struct sigaction action;
	pthread_t helper, guard;
	stack_t alt;
	int round;

	outer_port = new_port();
	inner_port = new_port();
	waiter = pthread_self();
	memset(&alt, 0, sizeof(alt));
	alt.ss_sp = alt_stack;
	alt.ss_size = ALT_SIZE;
	if (sigaltstack(&alt, NULL) != 0) {
		fail_now("sigaltstack, errno", errno, alt_stack);
	}
	for (round = 0; round < 2; ++round) {
		inner_waiting = second_done = outer_got = inner_got = 0;
		memset(&action, 0, sizeof(action));
		action.sa_handler = on_waiting;
		sigaction(SIGUSR1, &action, NULL);
		action.sa_handler = on_interrupting;
		action.sa_flags = round ? SA_ONSTACK : 0;
		sigaction(SIGUSR2, &action, NULL);
		if (pthread_create(&helper, NULL, feeder, NULL) != 0 || pthread_create(&guard, NULL, watchdog, NULL) != 0) {
			fail_now("pthread_create", errno, NULL);
		}
		outer_got = receive(outer_port);
		if (outer_got != 1 || inner_got != 2) {
			fail_now("case=nested-msg wrong message", outer_got * 10 + inner_got, NULL);
		}
		++round_done;
		pthread_join(helper, NULL);
		pthread_join(guard, NULL);
	}
	printf("PROBE-OK " NAME " case=nested-msg rounds=%d\n", round);
	return 0;
}
/* END_CASE_NESTED_MSG */

/* START_CASE_HELD_FRAMES */
/* What a signal cuts in the loader is set aside while its handler runs, apart from the alternate stack when that one
 * is small. SIGUSR1 puts a handler on such a stack and SIGUSR2 cuts it: what is set aside for the SIGUSR2 handler has
 * to be there when it returns, whatever that handler took in between. */
#define SMALL_STACK (20 * 1024)
#define HELD_ROUNDS 1000

static char small_stack[SMALL_STACK];
static volatile sig_atomic_t held_leave, held_taken, held_done;
static sigjmp_buf held_back;

static void on_held_inner(int number) {
	(void)number;
	++held_taken;
	if (held_leave) {
		siglongjmp(held_back, 1);
	}
}

static void on_held_middle(int number) {
	volatile char here = 0;
	volatile int round;

	(void)number;
	if (!inside(&here, small_stack, SMALL_STACK)) {
		fail_now("case=held the handler is not on the small stack", 0, &here);
	}
	for (round = 0; round < HELD_ROUNDS; ++round) {
		if (sigsetjmp(held_back, 1) == 0) {
			raise(SIGHUP);
		}
	}
	held_done = 1;
}

static void on_held_outer(int number) {
	(void)number;
	raise(SIGUSR2);
}

static int case_held_frames(int leave) {
	static const int signals[] = { SIGUSR1, SIGUSR2, SIGHUP };
	void (*const handlers[])(int) = { on_held_outer, on_held_middle, on_held_inner };
	struct sigaction action;
	stack_t alt;
	int i;

	memset(&alt, 0, sizeof(alt));
	alt.ss_sp = small_stack;
	alt.ss_size = SMALL_STACK;
	if (sigaltstack(&alt, NULL) != 0) {
		fail_now("sigaltstack, errno", errno, small_stack);
	}
	held_leave = leave;
	for (i = 0; i < 3; ++i) {
		memset(&action, 0, sizeof(action));
		action.sa_handler = handlers[i];
		action.sa_flags = SA_ONSTACK;
		if (sigaction(signals[i], &action, NULL) != 0) {
			fail_now("sigaction, errno", errno, NULL);
		}
	}
	raise(SIGUSR1);
	if (!held_done || held_taken != HELD_ROUNDS) {
		fail_now("case=held not every signal was taken", (int)held_taken, NULL);
	}
	printf("PROBE-OK " NAME " case=%s rounds=%d\n", leave ? "held-left" : "held-return", (int)held_taken);
	return 0;
}
/* END_CASE_HELD_FRAMES */

static double now(void) {
	struct timeval t;
	gettimeofday(&t, NULL);
	return t.tv_sec + t.tv_usec / 1e6;
}

int main(void) {
	static const int signals[] = { SIGCHLD, SIGUSR1, SIGUSR2 };
	const char* env = getenv("STORM_SECONDS");
	struct sigaction action;
	pthread_t thread;
	unsigned long round = 0, seen;
	double end, last;
	size_t i;
	int err;

	setvbuf(stdout, NULL, _IONBF, 0);
	if (getenv("PROBE_CASE") != NULL && strcmp(getenv("PROBE_CASE"), "nested-msg") == 0) {
		return case_nested_msg();
	}
	if (getenv("PROBE_CASE") != NULL && strcmp(getenv("PROBE_CASE"), "held-return") == 0) {
		return case_held_frames(0);
	}
	if (getenv("PROBE_CASE") != NULL && strcmp(getenv("PROBE_CASE"), "held-left") == 0) {
		return case_held_frames(1);
	}
	measure_library_stack();
	for (i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
		memset(&action, 0, sizeof(action));
		action.sa_handler = on_signal;
		action.sa_flags = signals[i] == SIGUSR2 ? SA_RESTART | SA_ONSTACK : SA_RESTART;
		if (sigaction(signals[i], &action, NULL) != 0) {
			printf("PROBE-FAIL " NAME " sigaction errno=%d\n", errno);
			return 3;
		}
	}
	if ((err = pthread_create(&thread, NULL, target, NULL)) != 0) {
		printf("PROBE-FAIL " NAME " pthread_create err=%d\n", err);
		return 3;
	}
	while (!ready) {
		usleep(100);
	}

	end = now() + (env ? atoi(env) : 20);
	while (now() < end) {
		err = pthread_kill(thread, signals[round % 3]);
		if (err != 0) {
			fail_now("pthread_kill err", err, NULL);
		}
		usleep((useconds_t)((round * 7919) % 300));
		++round;
		if (round % BURST != 0) {
			continue;
		}
		/* START_BURST_DRAIN: a signal that is always pending again runs its handler for ever, over the unfinished
		 * ones and the main loop. Between bursts the target has to get back to its own calls */
		for (seen = calls, last = now(); calls == seen; usleep(1000)) {
			if (now() - last > STALL_SECONDS) {
				out_of_time("the target stalled, rounds", (int)round);
			}
		}
		/* END_BURST_DRAIN */
	}
	stop = 1;
	pthread_join(thread, NULL);

	if (chld == 0 || usr1 == 0 || usr2 == 0 || calls == 0 || nested == 0) {
		fail_now("nothing was exercised, rounds", (int)round, NULL);
	}
	printf("PROBE-OK " NAME " calls=%lu chld=%d usr1=%d usr2=%d nested=%d libstack_left=%ld/%ld/%ld\n", calls,
	    (int)chld, (int)usr1, (int)usr2, (int)nested, library_left[0], library_left[1], library_left[2]);
	return 0;
}
