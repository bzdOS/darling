/* interrupt-left-altstack-probe.c - a handler left by siglongjmp must not leave a value behind which costs a waiting
 * call its reply later.
 *
 * START_AI_HEADER
 * MODULE: tests/src/interrupt-left-altstack-probe.c
 * PURPOSE: the main thread waits in mach_msg with an alternate signal stack which lies above the frames of the wait.
 *   A signal runs handler A on top of the wait, on the normal stack. In A: a handler with SA_ONSTACK leaves by
 *   siglongjmp; another signal is handled, which shows the server that the first handler is gone - on the normal stack
 *   in one round, on the alternate stack, where it gets the address of the gone one, in the next; the alternate stack
 *   is disabled; signals are handled LOOKS times, and A returns. Meanwhile a second thread suspends and resumes the
 *   first one, so that server signals arrive at any point of those handlers. The wait must still get the message sent
 *   afterwards. The point which matters is a few instructions wide: the probe fails by chance, not every time, on a
 *   libsystem_kernel which names a left frame; PROBE-OK is no proof that there is none.
 *   In every other pair of rounds the stop of a thread_suspend is the first handler after the siglongjmp: it is then
 *   what shows the server that the first handler is gone, and its path has to lose the value as the others do.
 * INTERFACE: no env. Prints one verdict line, exit 0 or 3:
 *   PROBE-OK interrupt-left-altstack-probe rounds=<N> suspends=<N>
 *   PROBE-FAIL interrupt-left-altstack-probe <what is wrong> round=<N> suspends=<N>
 * END_AI_HEADER
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <setjmp.h>
#include <pthread.h>
#include <mach/mach.h>

#define NAME "interrupt-left-altstack-probe"
#define ROUNDS 300
#define LOOKS 8
#define STALL_SECONDS 30

struct message {
	mach_msg_header_t header;
	unsigned long number;
};

static mach_port_t port, target_thread;
static pthread_t target;
static volatile unsigned long asked, handled, suspends;
static volatile int finished;
static sigjmp_buf inside_handler;
static stack_t alternate;

static void fail(const char* what) {
	char line[200];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL " NAME " %s round=%lu suspends=%lu\n", what, asked, suspends);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}

/* no progress within the time the probe gives itself */
static void out_of_time(const char* what) {
	char line[200];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL timeout " NAME " %s round=%lu suspends=%lu\n", what, asked, suspends);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}

/* START_LEFT_HANDLERS */
/* on the alternate stack, never returns */
static void on_usr2(int number) {
	(void)number;
	siglongjmp(inside_handler, 1);
}

static void on_hup(int number) {
	(void)number;
}

/* on top of the wait, on the normal stack */
static void on_usr1(int number) {
	stack_t off;
	int i;

	(void)number;
	if (sigsetjmp(inside_handler, 1) == 0) {
		raise(SIGUSR2);
		fail("the handler on the alternate stack returned");
	}
	raise((asked & 1) != 0 ? SIGWINCH : SIGHUP);
	memset(&off, 0, sizeof(off));
	off.ss_flags = SS_DISABLE;
	off.ss_size = SIGSTKSZ;
	if (sigaltstack(&off, NULL) != 0) {
		fail("the alternate stack cannot be disabled");
	}
	for (i = 0; i < LOOKS; ++i) {
		raise(SIGHUP);
	}
	if (sigaltstack(&alternate, NULL) != 0) {
		fail("the alternate stack cannot be set again");
	}
	++handled;
}

/* as on_usr1, but no signal of the probe is handled between the jump and the disabling of the alternate stack: what
 * runs there is the stop of thread_suspend alone */
static void on_vtalrm(int number) {
	stack_t off;
	unsigned long before;
	int i;

	(void)number;
	if (sigsetjmp(inside_handler, 1) == 0) {
		raise(SIGUSR2);
		fail("the handler on the alternate stack returned");
	}
	/* two, so that one of them began after the jump */
	before = suspends;
	while (suspends - before < 2) {
		usleep(50);
	}
	memset(&off, 0, sizeof(off));
	off.ss_flags = SS_DISABLE;
	off.ss_size = SIGSTKSZ;
	if (sigaltstack(&off, NULL) != 0) {
		fail("the alternate stack cannot be disabled");
	}
	for (i = 0; i < LOOKS; ++i) {
		raise(SIGHUP);
	}
	if (sigaltstack(&alternate, NULL) != 0) {
		fail("the alternate stack cannot be set again");
	}
	++handled;
}
/* END_LEFT_HANDLERS */

/* START_LEFT_THREADS */
static void* sender(void* unused) {
	unsigned long done = 0;

	(void)unused;
	for (;;) {
		unsigned long round = __atomic_load_n(&asked, __ATOMIC_ACQUIRE);
		struct message out;

		if (round == done) {
			usleep(500);
			continue;
		}
		done = round;
		usleep(2000); /* the target is in its wait by now */
		if (pthread_kill(target, (round & 2) != 0 ? SIGVTALRM : SIGUSR1) != 0) {
			fail("pthread_kill");
		}
		while (handled < round) {
			usleep(500);
		}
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

static void* suspender(void* unused) {
	(void)unused;
	while (!finished) {
		if (thread_suspend(target_thread) != KERN_SUCCESS) {
			fail("thread_suspend");
		}
		if (thread_resume(target_thread) != KERN_SUCCESS) {
			fail("thread_resume");
		}
		++suspends;
		usleep(50);
	}
	return NULL;
}

static void* stall_guard(void* unused) {
	unsigned long last = 0;
	int still = 0;

	(void)unused;
	while (!finished) {
		sleep(1);
		if (asked + handled != last) {
			last = asked + handled;
			still = 0;
		} else if (++still >= STALL_SECONDS) {
			out_of_time(handled < asked ? "stalled in the handler" : "stalled in mach_msg: its reply is lost");
		}
	}
	return NULL;
}
/* END_LEFT_THREADS */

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
	if (in.message.number != round || handled != round) {
		fail("wrong message received");
	}
}

/* the frames of the wait and of its handlers are below the alternate stack, which is in the frame of the caller */
__attribute__((noinline)) static void rounds(void) {
	int i;

	for (i = 0; i < ROUNDS; ++i) {
		round_over_a_wait();
	}
}

int main(void) {
	char above[SIGSTKSZ];
	struct sigaction action;
	pthread_t sending, suspending, guard;

	setvbuf(stdout, NULL, _IONBF, 0);
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
	    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
		fail("no port");
	}
	memset(&alternate, 0, sizeof(alternate));
	alternate.ss_sp = above;
	alternate.ss_size = sizeof(above);
	if (sigaltstack(&alternate, NULL) != 0) {
		fail("sigaltstack");
	}
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_usr1;
	action.sa_flags = SA_RESTART;
	if (sigaction(SIGUSR1, &action, NULL) != 0) {
		fail("sigaction");
	}
	action.sa_handler = on_vtalrm;
	if (sigaction(SIGVTALRM, &action, NULL) != 0) {
		fail("sigaction");
	}
	action.sa_handler = on_hup;
	action.sa_flags = 0;
	if (sigaction(SIGHUP, &action, NULL) != 0) {
		fail("sigaction");
	}
	action.sa_handler = on_hup;
	action.sa_flags = SA_ONSTACK;
	if (sigaction(SIGWINCH, &action, NULL) != 0) {
		fail("sigaction");
	}
	action.sa_handler = on_usr2;
	if (sigaction(SIGUSR2, &action, NULL) != 0) {
		fail("sigaction");
	}
	target = pthread_self();
	target_thread = pthread_mach_thread_np(target);
	if (pthread_create(&sending, NULL, sender, NULL) != 0 || pthread_create(&suspending, NULL, suspender, NULL) != 0 ||
	    pthread_create(&guard, NULL, stall_guard, NULL) != 0) {
		fail("pthread_create");
	}

	rounds();
	finished = 1;
	pthread_join(suspending, NULL);

	printf("PROBE-OK " NAME " rounds=%lu suspends=%lu\n", asked, suspends);
	return 0;
}
