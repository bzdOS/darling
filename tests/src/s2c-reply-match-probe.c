/* s2c-reply-match-probe.c - every darlingserver S2C call must get its own reply, however often the thread is interrupted.
 *
 * START_AI_HEADER
 * MODULE: tests/src/s2c-reply-match-probe.c
 * PURPOSE: catch an S2C mmap reply handed to the wrong call. Receiving out-of-line data makes the server ask the
 *   receiving thread to mmap room for it; a signal that lands between that request and the reply used to end the wait
 *   early, and the late reply was then taken for the reply to the next mmap: the data of one message landed in the
 *   memory of another, with that one's size and protection.
 * INTERFACE: env S2CR_SECONDS (20) - how long to run; S2CR_MODE - suspend (thread_suspend/thread_resume, the default)
 *   or signal (pthread_kill with a handler). Prints one line, exit 0 or 3:
 *   PROBE-OK s2c-reply-match-probe messages=<N> interrupts=<N>
 *   PROBE-FAIL s2c-reply-match-probe <what is wrong> messages=<N> interrupts=<N>
 * END_AI_HEADER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <sys/time.h>
#include <mach/mach.h>
#include <mach/thread_act.h>

#define PAGE 4096u
#define MAX_PAGES 64u
#define KEPT 16u /* received buffers kept alive, so that two of them sharing memory shows up in their contents */

typedef struct {
	mach_msg_header_t header;
	mach_msg_body_t body;
	mach_msg_ool_descriptor_t data;
	unsigned number;
} ool_message_t;

typedef struct {
	ool_message_t message;
	mach_msg_trailer_t trailer;
} ool_received_t;

static volatile unsigned long messages, interrupts;
static volatile int stop;
static thread_act_t receiver;
static pthread_t receiver_pthread;

static double now(void) {
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

static void finish(const char* why, unsigned long a, unsigned long b) {
	char line[256];
	int n;
	if (why) {
		char what[128];
		snprintf(what, sizeof(what), why, a, b);
		n = snprintf(line, sizeof(line), "PROBE-FAIL s2c-reply-match-probe %s messages=%lu interrupts=%lu\n", what, messages, interrupts);
	} else {
		n = snprintf(line, sizeof(line), "PROBE-OK s2c-reply-match-probe messages=%lu interrupts=%lu\n", messages, interrupts);
	}
	write(1, line, n);
	_exit(why ? 3 : 0);
}

static unsigned pages_of(unsigned number) {
	return 1 + (number * 7) % MAX_PAGES;
}

static unsigned word_of(unsigned number, unsigned page) {
	return (number << 8) ^ page ^ 0xa5000000u;
}

/* first and last word of every page carry the message number: a buffer filled by another message cannot pass */
static void fill(char* data, unsigned number) {
	for (unsigned page = 0; page < pages_of(number); ++page) {
		*(unsigned*)(data + page * PAGE) = word_of(number, page);
		*(unsigned*)(data + (page + 1) * PAGE - sizeof(unsigned)) = word_of(number, page);
	}
}

static void check(const char* data, unsigned number, const char* why) {
	for (unsigned page = 0; page < pages_of(number); ++page) {
		if (*(const unsigned*)(data + page * PAGE) != word_of(number, page) ||
		    *(const unsigned*)(data + (page + 1) * PAGE - sizeof(unsigned)) != word_of(number, page)) {
			finish(why, number, page);
		}
	}
}

static void on_signal(int number) {
	(void)number;
}

/* One interruption per received message, at a moment that wanders over the whole send/receive cycle. Never two without a
 * message between them: a stop costs the guest more than a receive, and a receiver starved by stops would look exactly
 * like one whose reply was lost. */
static void* interrupter(void* by_signal) {
	unsigned long seen = 0;
	while (!stop) {
		if (messages == seen && interrupts) {
			usleep(50);
			continue;
		}
		seen = messages;
		usleep((interrupts * 7919) % 1500);
		if (by_signal) {
			pthread_kill(receiver_pthread, SIGUSR1);
		} else if (thread_suspend(receiver) != KERN_SUCCESS || thread_resume(receiver) != KERN_SUCCESS) {
			finish("thread_suspend/thread_resume refused", 0, 0);
		}
		++interrupts;
	}
	return NULL;
}

/* a thread that stopped receiving is a failure of its own: the server lost the reply or the wakeup */
static void* watchdog(void* unused) {
	unsigned long seen = 0;
	(void)unused;
	while (!stop) {
		sleep(15);
		if (!stop && messages == seen) {
			char line[200];
			int n = snprintf(line, sizeof(line), "PROBE-FAIL timeout s2c-reply-match-probe no message for 15 s messages=%lu interrupts=%lu\n",
			    messages, interrupts);
			write(1, line, n);
			_exit(3);
		}
		seen = messages;
	}
	return NULL;
}

int main(void) {
	const char* seconds = getenv("S2CR_SECONDS");
	const char* mode = getenv("S2CR_MODE");
	int by_signal = mode && strcmp(mode, "signal") == 0;
	double end = now() + (seconds ? atoi(seconds) : 20);
	static char source[MAX_PAGES * PAGE] __attribute__((aligned(4096)));
	struct { char* data; unsigned number; } kept[KEPT];
	mach_port_t port = MACH_PORT_NULL;
	pthread_t thread;
	struct sigaction action;

	memset(kept, 0, sizeof(kept));
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_signal;
	action.sa_flags = SA_RESTART;
	sigaction(SIGUSR1, &action, NULL);

	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
	    mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
		finish("no port", 0, 0);
	}
	receiver = mach_thread_self();
	receiver_pthread = pthread_self();
	pthread_create(&thread, NULL, watchdog, NULL);
	pthread_create(&thread, NULL, interrupter, by_signal ? (void*)1 : NULL);

	for (unsigned number = 1; now() < end; ++number) {
		ool_message_t out;
		ool_received_t in;
		kern_return_t kr;
		unsigned slot = number % KEPT;

		if (kept[slot].data) {
			check(kept[slot].data, kept[slot].number, "message %lu overwritten at page %lu after it was received");
			vm_deallocate(mach_task_self(), (vm_address_t)kept[slot].data, pages_of(kept[slot].number) * PAGE);
			kept[slot].data = NULL;
		}

		fill(source, number);
		memset(&out, 0, sizeof(out));
		out.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
		out.header.msgh_size = sizeof(out);
		out.header.msgh_remote_port = port;
		out.body.msgh_descriptor_count = 1;
		out.data.address = source;
		out.data.size = pages_of(number) * PAGE;
		out.data.copy = MACH_MSG_PHYSICAL_COPY;
		out.data.type = MACH_MSG_OOL_DESCRIPTOR;
		out.number = number;
		do {
			kr = mach_msg(&out.header, MACH_SEND_MSG, sizeof(out), 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		} while (kr == MACH_SEND_INTERRUPTED);
		if (kr != KERN_SUCCESS) {
			finish("message %lu not sent, kr=0x%lx", number, kr);
		}

		memset(&in, 0, sizeof(in));
		do {
			kr = mach_msg(&in.message.header, MACH_RCV_MSG, 0, sizeof(in), port, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
		} while (kr == MACH_RCV_INTERRUPTED);
		if (kr != KERN_SUCCESS) {
			finish("message %lu not received, kr=0x%lx", number, kr);
		}
		if (in.message.number != number || in.message.data.size != pages_of(number) * PAGE) {
			finish("message %lu came with size %lu", number, in.message.data.size);
		}
		kept[slot].data = in.message.data.address;
		kept[slot].number = number;
		check(kept[slot].data, number, "message %lu wrong at page %lu when received");
		++messages;
	}
	stop = 1;
	finish(NULL, 0, 0);
	return 0;
}
