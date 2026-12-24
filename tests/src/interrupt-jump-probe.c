/* interrupt-jump-probe.c - a signal handler left by siglongjmp must not cost a waiting call its reply.
 *
 * START_AI_HEADER
 * MODULE: tests/src/interrupt-jump-probe.c
 * PURPOSE: a handler which leaves by siglongjmp tells darlingserver nothing, so what the server keeps for it must not
 *   take the place of what it keeps for another handler. A thread waits in mach_msg; a signal runs handler A on top of
 *   the wait; inside A a fault runs handler B, which leaves by siglongjmp back into A, twice; A returns. The wait must
 *   still get the message sent afterwards. ROUNDS such rounds, then JUMPS faults left by siglongjmp straight from the
 *   thread's own code, then one more round.
 * INTERFACE: no env. Prints one verdict line, exit 0 or 3:
 *   PROBE-OK interrupt-jump-probe rounds=<N> jumps=<N>
 *   PROBE-FAIL interrupt-jump-probe <what is wrong> round=<N> jumps=<N>
 *   A lost reply shows as a wait which never ends: a second thread reports it after STALL_SECONDS. How many records the
 *   server holds is not visible to the guest: with DSERVER_LOG_LEVEL=debug the server says each one it drops.
 * END_AI_HEADER
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <setjmp.h>
#include <errno.h>
#include <pthread.h>
#include <mach/mach.h>
#include <mach/mach_traps.h>

#define NAME "interrupt-jump-probe"
#define ROUNDS 20
#define JUMPS 2000
#define STALL_SECONDS 20

struct message {
	mach_msg_header_t header;
	unsigned long number;
};

static mach_port_t port, self_thread;
static pthread_t target;
static volatile unsigned long asked, handled, jumps, progress;
static volatile sig_atomic_t in_handler, wrong_in_handler, in_jumps;
static sigjmp_buf inside_handler, outside_handlers;

/* the thread under test may never come back: the verdict is written where the failure is seen */
static void fail(const char* what) {
	char line[200];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL " NAME " %s round=%lu jumps=%lu\n", what, asked, jumps);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}

/* no progress within the time the probe gives itself */
static void out_of_time(const char* what) {
	char line[200];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL timeout " NAME " %s round=%lu jumps=%lu\n", what, asked, jumps);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}

/* one server call whose answer is known */
static int thread_port_ok(void) {
	mach_port_t own = mach_thread_self();
	int ok = own == self_thread;
	if (MACH_PORT_VALID(own)) {
		mach_port_deallocate(mach_task_self(), own);
	}
	return ok;
}

/* START_JUMP_HANDLERS */
static void fault(void) {
	static volatile int* volatile nowhere = (volatile int*)0x10;
	*nowhere = 1;
}

/* handler B: never returns, so its interrupt_exit is never sent */
static void on_fault(int number) {
	(void)number;
	if (in_handler) {
		siglongjmp(inside_handler, 1);
	}
	siglongjmp(outside_handlers, 1);
}

/* handler A: on top of the wait */
static void on_usr1(int number) {
	volatile int left = 0;

	(void)number;
	in_handler = 1;
	/* the second fault finds the first one's handler gone */
	while (left < 2) {
		if (sigsetjmp(inside_handler, 1) == 0) {
			fault();
			fail("a fault in a handler did not reach its handler");
		}
		++left;
		/* a call of handler A itself, made after B left */
		if (!thread_port_ok()) {
			wrong_in_handler = 1;
		}
	}
	in_handler = 0;
	++handled;
}
/* END_JUMP_HANDLERS */

/* START_JUMP_THREADS */
/* signals the thread under test while it waits, and sends the message only after its handler is done */
static void* sender(void* unused) {
	unsigned long done = 0;

	(void)unused;
	for (;;) {
		unsigned long round = __atomic_load_n(&asked, __ATOMIC_ACQUIRE);
		struct message out;
		int error;

		if (round == done) {
			usleep(1000);
			continue;
		}
		done = round;
		usleep(20000); /* the target is in its wait by now */
		error = pthread_kill(target, SIGUSR1);
		if (error != 0) {
			fail("pthread_kill");
		}
		while (handled < round) {
			usleep(1000);
		}
		usleep(5000);
		memset(&out, 0, sizeof(out));
		out.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
		out.header.msgh_size = sizeof(out);
		out.header.msgh_remote_port = port;
		out.number = round;
		if (mach_msg(&out.header, MACH_SEND_MSG, sizeof(out), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE,
		    MACH_PORT_NULL) != KERN_SUCCESS) {
			fail("message not sent");
		}
	}
	return NULL;
}

static void* stall_guard(void* unused) {
	unsigned long last = 0;
	int still = 0;

	(void)unused;
	for (;;) {
		sleep(1);
		if (progress != last) {
			last = progress;
			still = 0;
		} else if (++still >= STALL_SECONDS) {
			out_of_time(in_jumps ? "stalled in the jumps from the top" : handled < asked ? "stalled in the handler" :
			    "stalled in mach_msg: its reply is lost");
		}
	}
	return NULL;
}
/* END_JUMP_THREADS */

/* START_JUMP_CASES */
static void round_over_a_wait(void) {
	struct { struct message message; mach_msg_trailer_t trailer; } in;
	unsigned long round = asked + 1;
	kern_return_t kr;

	memset(&in, 0, sizeof(in));
	__atomic_store_n(&asked, round, __ATOMIC_RELEASE);
	do {
		kr = mach_msg(&in.message.header, MACH_RCV_MSG, 0, sizeof(in), port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	} while (kr == MACH_RCV_INTERRUPTED);
	if (kr != KERN_SUCCESS) {
		fail("message not received");
	}
	if (in.message.number != round) {
		fail("wrong message received");
	}
	if (handled != round || wrong_in_handler || !thread_port_ok()) {
		fail("a call got a wrong answer");
	}
	++progress;
}

static void jumps_from_the_top(void) {
	sigset_t faults;

	sigemptyset(&faults);
	sigaddset(&faults, SIGSEGV);
	sigaddset(&faults, SIGBUS);
	in_jumps = 1;
	while (jumps < JUMPS) {
		if (sigsetjmp(outside_handlers, 1) == 0) {
			fault();
			fail("a fault did not reach its handler");
		}
		/* this probe is not about the mask siglongjmp restores */
		pthread_sigmask(SIG_UNBLOCK, &faults, NULL);
		++jumps;
		++progress;
		if (jumps % 100 == 0 && !thread_port_ok()) {
			fail("a call got a wrong answer");
		}
	}
	in_jumps = 0;
}
/* END_JUMP_CASES */

int main(void) {
	struct sigaction action;
	pthread_t sending, guard;
	int i;

	setvbuf(stdout, NULL, _IONBF, 0);
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
	    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
		fail("no port");
	}
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_usr1;
	action.sa_flags = SA_RESTART;
	if (sigaction(SIGUSR1, &action, NULL) != 0) {
		fail("sigaction");
	}
	action.sa_handler = on_fault;
	action.sa_flags = 0;
	if (sigaction(SIGSEGV, &action, NULL) != 0 || sigaction(SIGBUS, &action, NULL) != 0) {
		fail("sigaction");
	}
	self_thread = mach_thread_self();
	target = pthread_self();
	if (pthread_create(&sending, NULL, sender, NULL) != 0 || pthread_create(&guard, NULL, stall_guard, NULL) != 0) {
		fail("pthread_create");
	}

	for (i = 0; i < ROUNDS; ++i) {
		round_over_a_wait();
	}
	jumps_from_the_top();
	round_over_a_wait();

	printf("PROBE-OK " NAME " rounds=%lu jumps=%lu\n", asked, jumps);
	return 0;
}
