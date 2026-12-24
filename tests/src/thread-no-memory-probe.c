/* thread-no-memory-probe.c - a thread there is no memory for is refused, and one that was made works.
 *
 * START_AI_HEADER
 * MODULE: tests/src/thread-no-memory-probe.c
 * PURPOSE: a thread needs memory of its own beside the stack it is given: XNU answers EAGAIN when there is none. The
 *   address space is limited to what is mapped plus a margin, the margin grows by one step at a time, and a thread is
 *   asked for under each limit. Each request fails with EAGAIN or gives a thread that makes system calls and runs a
 *   signal handler. Every single allocation of the way to a thread is refused by one of the steps.
 * INTERFACE: no arguments. Prints one verdict line, exit 0 or 3:
 *   PROBE-OK thread-no-memory-probe refused=<n> made=<n>
 *   PROBE-FAIL thread-no-memory-probe <what is wrong>
 * END_AI_HEADER
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#define NAME "thread-no-memory-probe"
#define STACK (256 * 1024)
#define STEP (16 * 1024)
#define LAST (1024 * 1024)

static struct rlimit before;
static volatile sig_atomic_t handled;
static volatile int ran;

static void fail_now(const char* what, long margin, int error) {
	setrlimit(RLIMIT_AS, &before);
	printf("PROBE-FAIL " NAME " %s, margin=%ld error=%d\n", what, margin, error);
	exit(3);
}

static void on_signal(int number) {
	(void)number;
	handled = 1;
}

static void* work(void* unused) {
	(void)unused;
	if (getppid() > 0 && pthread_kill(pthread_self(), SIGUSR1) == 0) {
		ran = 1;
	}
	return NULL;
}

static int limit_to(rlim_t size) {
	struct rlimit limit = before;

	limit.rlim_cur = size;
	return setrlimit(RLIMIT_AS, &limit);
}

/* the smallest limit under which one more page can still be mapped */
static rlim_t mapped_now(void) {
	rlim_t low = 0, high = (rlim_t)1 << 46;

	while (high - low > 4096) {
		rlim_t middle = low + (high - low) / 2;
		void* page = MAP_FAILED;

		if (limit_to(middle) == 0) {
			page = mmap(NULL, 4096, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
		}
		if (page == MAP_FAILED) {
			low = middle;
		} else {
			munmap(page, 4096);
			high = middle;
		}
		setrlimit(RLIMIT_AS, &before);
	}
	return high;
}

int main(void) {
	struct sigaction action;
	pthread_attr_t attributes;
	pthread_t thread;
	void* stack;
	long margin;
	int refused = 0, made = 0, error;

	memset(&action, 0, sizeof(action));
	action.sa_handler = on_signal;
	stack = mmap(NULL, STACK, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (getrlimit(RLIMIT_AS, &before) != 0 || sigaction(SIGUSR1, &action, NULL) != 0 || stack == MAP_FAILED
			|| pthread_attr_init(&attributes) != 0 || pthread_attr_setstack(&attributes, stack, STACK) != 0) {
		fail_now("no setup", 0, errno);
	}
	/* one thread without a limit, so that what is made once for all threads is there */
	if (pthread_create(&thread, &attributes, work, NULL) != 0 || pthread_join(thread, NULL) != 0 || !ran || !handled) {
		fail_now("no thread without a limit", 0, 0);
	}

	for (margin = 0; margin <= LAST; margin += STEP) {
		/* the thread before this one gives its memory back after the join */
		usleep(20 * 1000);
		ran = handled = 0;
		if (limit_to(mapped_now() + (rlim_t)margin) != 0) {
			fail_now("the address space cannot be limited", margin, errno);
		}
		error = pthread_create(&thread, &attributes, work, NULL);
		if (error == 0) {
			error = pthread_join(thread, NULL);
			setrlimit(RLIMIT_AS, &before);
			if (error != 0 || !ran || !handled) {
				fail_now(ran ? "a thread ran no signal handler" : "a thread did not run", margin, error);
			}
			made++;
		} else {
			setrlimit(RLIMIT_AS, &before);
			if (error != EAGAIN) {
				fail_now("a thread was refused with another error than EAGAIN", margin, error);
			}
			refused++;
		}
	}
	if (refused == 0 || made == 0) {
		fail_now(made == 0 ? "no thread was made at the largest margin" : "no thread was refused", refused, made);
	}
	printf("PROBE-OK " NAME " refused=%d made=%d\n", refused, made);
	return 0;
}
