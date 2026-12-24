/* guest-workqueue-stack-probe.c - a workqueue thread which is used again starts at the top of its stack.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-workqueue-stack-probe.c
 * PURPOSE: blocks go to a global queue one at a time, each after the thread of the one before it has gone idle, so the
 *   same thread runs many of them. XNU puts the stack pointer back to the top of the stack before each use, so the depth
 *   at which a block runs does not depend on how many ran before it. A stack that keeps the frames of earlier uses gets
 *   deeper each time, and the thread dies on its guard page after some thousands of blocks.
 * INTERFACE: no arguments. Prints one verdict line, exit 0 or 3:
 *   PROBE-OK guest-workqueue-stack-probe reused=<n> depth=<first use>..<last use>
 *   PROBE-FAIL guest-workqueue-stack-probe <what is wrong>
 * END_AI_HEADER
 */
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#define NAME "guest-workqueue-stack-probe"
#define ROUNDS 600
#define THREADS 16
/* uses which must have been counted for the answer to mean anything */
#define REUSES 200
/* the ways through libdispatch to a block differ by some frames, not by a page */
#define SPREAD 4096

struct user {
	pthread_t thread;
	long first, last, least, most;
	int uses;
};

static struct user users[THREADS];
static int known, lost;
static dispatch_semaphore_t done;

static void work(void* unused) {
	char here;
	pthread_t self = pthread_self();
	long depth = (long)((uintptr_t)pthread_get_stackaddr_np(self) - (uintptr_t)&here);
	int i;

	(void)unused;
	for (i = 0; i < known && !pthread_equal(users[i].thread, self); ++i) {
	}
	if (i == THREADS) {
		lost++;
	} else {
		struct user* user = &users[i];

		if (i == known) {
			known++;
			user->thread = self;
			user->first = user->least = user->most = depth;
		}
		user->last = depth;
		user->least = depth < user->least ? depth : user->least;
		user->most = depth > user->most ? depth : user->most;
		user->uses++;
	}
	dispatch_semaphore_signal(done);
}

int main(void) {
	dispatch_queue_t queue = dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0);
	const struct user* most = &users[0];
	int round, i;

	done = dispatch_semaphore_create(0);
	for (round = 0; round < ROUNDS; ++round) {
		dispatch_async_f(queue, NULL, work);
		if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * (int64_t)NSEC_PER_SEC)) != 0) {
			printf("PROBE-FAIL " NAME " block %d did not run\n", round);
			return 3;
		}
		/* time for the thread to go idle */
		usleep(2000);
	}
	for (i = 0; i < known; ++i) {
		if (users[i].uses > most->uses) {
			most = &users[i];
		}
		if (users[i].most - users[i].least > SPREAD) {
			printf("PROBE-FAIL " NAME " the stack is not put back: depth %ld at the first use, %ld at use %d\n",
				users[i].first, users[i].last, users[i].uses);
			return 3;
		}
	}
	if (most->uses < REUSES) {
		printf("PROBE-FAIL " NAME " no thread was used again often enough: %d of %d blocks, %d threads, %d uncounted\n",
			most->uses, ROUNDS, known, lost);
		return 3;
	}
	printf("PROBE-OK " NAME " reused=%d depth=%ld..%ld\n", most->uses - 1, most->first, most->last);
	return 0;
}
