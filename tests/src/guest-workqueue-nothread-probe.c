/* guest-workqueue-nothread-probe.c - work submitted while no thread can be made for it is still run.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-workqueue-nothread-probe.c
 * PURPOSE: a block on a global queue needs a workqueue thread. The address space is limited so that the stack of a
 *   new one cannot be mapped, a block is submitted, and another thread lifts the limit 2 s later. The block has to
 *   run: the request for a thread is kept, not dropped. A first block is run before, so that libdispatch has set up
 *   what it needs, and its thread is left to exit.
 * INTERFACE: no arguments. Prints one verdict line, exit 0 or 3:
 *   PROBE-OK guest-workqueue-nothread-probe requester_waited=1
 *   PROBE-FAIL guest-workqueue-nothread-probe <what is wrong>
 * END_AI_HEADER
 */
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#define NAME "guest-workqueue-nothread-probe"
/* a workqueue thread with nothing to do waits 15 s and then exits */
#define IDLE_EXIT_SECONDS 17
/* room for the small allocations of a request, and less than the stack of a thread */
#define MARGIN (256 * 1024)

static volatile int ran, lifted, lifting;
static struct rlimit before;

static void fail_now(const char* what) {
	setrlimit(RLIMIT_AS, &before);
	printf("PROBE-FAIL " NAME " %s\n", what);
	exit(3);
}

static void work(void* number) {
	ran = (int)(long)number;
}

static void wait_for(int number, const char* what) {
	int tenth;

	for (tenth = 0; tenth < 100 && ran != number; ++tenth) {
		usleep(100 * 1000);
	}
	if (ran != number) {
		fail_now(what);
	}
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

static void* lift(void* unused) {
	(void)unused;
	lifting = 1;
	sleep(2);
	lifted = 1;
	setrlimit(RLIMIT_AS, &before);
	return NULL;
}

int main(void) {
	dispatch_queue_t queue = dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0);
	pthread_t lifter;
	rlim_t mapped;
	int waited;

	if (getrlimit(RLIMIT_AS, &before) != 0) {
		fail_now("getrlimit failed");
	}
	dispatch_async_f(queue, (void*)1, work);
	wait_for(1, "the first block did not run");
	sleep(IDLE_EXIT_SECONDS);

	if (pthread_create(&lifter, NULL, lift, NULL) != 0) {
		fail_now("no thread to lift the limit");
	}
	/* pthread_create returns before the thread has all it needs, and the limit is not for this one */
	while (!lifting) {
		usleep(1000);
	}
	mapped = mapped_now();
	if (limit_to(mapped + MARGIN) != 0) {
		fail_now("the address space cannot be limited");
	}
	dispatch_async_f(queue, (void*)2, work);
	waited = lifted;
	wait_for(2, "the block submitted under the limit never ran");
	pthread_join(lifter, NULL);
	if (!waited) {
		/* a thread was made under the limit, or was still parked: nothing was tried */
		fail_now("no failure to make a thread was provoked");
	}
	printf("PROBE-OK " NAME " requester_waited=%d\n", waited);
	return 0;
}
