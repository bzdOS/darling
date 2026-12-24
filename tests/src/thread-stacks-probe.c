/* thread-stacks-probe.c - a thread that ended leaves nothing behind, and its stacks are not overrun.
 *
 * START_AI_HEADER
 * MODULE: tests/src/thread-stacks-probe.c
 * PURPOSE: the loader gives every thread a signal stack of its own, on which it executes the system calls of the guest.
 *   First, in a child: a signal inside a handler which waits on an 8 KB alternate stack. What the loader and the library
 *   set aside of their own frames must not be pushed past the end of that stack; guard pages surround it. The same in a
 *   child forked by a second thread and in a child of a child: the loader drops the signal stacks of the threads a child
 *   does not have and must keep that of the one it has. The stack is given with the system call: it takes 8 KB, while
 *   sigaltstack() of libSystem refuses less than MINSIGSTKSZ, as on macOS, which is checked too.
 *   Then 2000 threads are created and joined in batches, and the number and size of the mappings of the process
 *   (vm_region_64) are compared with what they were after the first batches. The same again while another thread sends
 *   signals to the threads which are ending and to the process.
 * INTERFACE: env THREADS (2000). Prints one verdict line, exit 0 or 3:
 *   PROBE-OK thread-stacks-probe threads=<N> mappings=<start>/<end>/<end with signals> kib=<the same> signals=<N>
 *     small_alt=<rounds on the alternate stack>/<signals inside them>
 *   PROBE-FAIL thread-stacks-probe <what is wrong> ...
 *   task_info() is not used: on a host without /proc its sizes are not those of the process.
 * END_AI_HEADER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <mach/mach.h>

#define NAME "thread-stacks-probe"
#define BATCH 100
#define SMALL_ALT 8192
#define ROUNDS 30
/* what may grow while 2000 threads come and go: caches and arenas, not something per thread */
#define SLACK_MAPPINGS 200
#define SLACK_KIB (64 * 1024)

/* what went wrong on the small stack: reported with the verdict, so that the threads are measured even then */
static char alt_problem[160];

static void fail(const char* format, long a, long b) {
	char line[384], text[160];

	snprintf(text, sizeof(text), format, a, b);
	int n = snprintf(line, sizeof(line), "PROBE-FAIL " NAME " %s%s\n", text, alt_problem);
	write(STDOUT_FILENO, line, (size_t)n);
	exit(3);
}

static void nap(int microseconds) {
	struct timeval wait = { 0, microseconds };
	select(0, NULL, NULL, NULL, &wait);
}

/* START_SMALL_ALTSTACK */
extern int system_sigaltstack(const stack_t* stack, stack_t* old) __asm("___sigaltstack");

static char* small_stack;
static volatile sig_atomic_t in_outer, outer_done, on_alt, inside_outer;

static int on_small_stack(const volatile void* p) {
	return (const volatile char*)p >= small_stack && (const volatile char*)p < small_stack + SMALL_ALT;
}

static void outer_handler(int number) {
	volatile unsigned char mark[64];
	size_t i;
	int saved = errno, n;
	(void)number;

	for (i = 0; i < sizeof(mark); ++i) {
		mark[i] = (unsigned char)i;
	}
	if (on_small_stack(mark)) {
		++on_alt;
	}
	in_outer = 1;
	/* system calls without a pause: the signal lands while the loader executes one */
	for (n = 0; n < 40; ++n) {
		nap(1000);
	}
	for (i = 0; i < sizeof(mark); ++i) {
		if (mark[i] != (unsigned char)i) {
			_exit(4);
		}
	}
	in_outer = 0;
	outer_done = 1;
	errno = saved;
}

static void inner_handler(int number) {
	int saved = errno;
	(void)number;

	if (in_outer) {
		++inside_outer;
	}
	(void)getppid();
	errno = saved;
}

static void* small_sender(void* target) {
	int round;

	for (round = 0; round < ROUNDS; ++round) {
		outer_done = 0;
		pthread_kill((pthread_t)target, SIGUSR1);
		while (!in_outer && !outer_done) {
			nap(500);
		}
		nap(5000);
		pthread_kill((pthread_t)target, SIGUSR2);
		while (!outer_done) {
			nap(500);
		}
	}
	outer_done = 2;
	return NULL;
}

static void small_alt_child(int report) {
	char* mapping = mmap(NULL, SMALL_ALT + 2 * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	struct sigaction action;
	stack_t stack;
	pthread_t sender;
	int result[2];

	alarm(60);
	if (mapping == MAP_FAILED || mprotect(mapping, 4096, PROT_NONE) != 0
	    || mprotect(mapping + 4096 + SMALL_ALT, 4096, PROT_NONE) != 0) {
		_exit(5);
	}
	small_stack = mapping + 4096;
	memset(&stack, 0, sizeof(stack));
	stack.ss_sp = small_stack;
	stack.ss_size = SMALL_ALT;
	errno = 0;
	if (sigaltstack(&stack, NULL) == 0 || errno != ENOMEM) {
		_exit(8);
	}
	if (system_sigaltstack(&stack, NULL) != 0) {
		_exit(6);
	}
	memset(&action, 0, sizeof(action));
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_ONSTACK | SA_RESTART;
	action.sa_handler = outer_handler;
	sigaction(SIGUSR1, &action, NULL);
	action.sa_handler = inner_handler;
	sigaction(SIGUSR2, &action, NULL);

	if (pthread_create(&sender, NULL, small_sender, (void*)pthread_self()) != 0) {
		_exit(7);
	}
	while (outer_done != 2) {
		nap(1000);
	}
	pthread_join(sender, NULL);
	result[0] = on_alt;
	result[1] = inside_outer;
	write(report, result, sizeof(result));
	_exit(0);
}

/* forks `generations` deep: the last child runs the case, those between pass its end on */
static void small_alt_descend(int report, int generations) {
	int status = 0;
	pid_t child;

	if (generations == 0) {
		small_alt_child(report);
	}
	child = fork();
	if (child == 0) {
		small_alt_descend(report, generations - 1);
	}
	if (child < 0 || waitpid(child, &status, 0) != child) {
		_exit(9);
	}
	if (WIFSIGNALED(status)) {
		raise(WTERMSIG(status));
	}
	_exit(WIFEXITED(status) ? WEXITSTATUS(status) : 9);
}

static void small_alt(const char* where, int generations, int result[2]) {
	int ends[2], status = 0;

	if (pipe(ends) != 0) {
		fail("pipe errno=%ld", errno, 0);
	}
	pid_t child = fork();
	if (child == 0) {
		small_alt_descend(ends[1], generations - 1);
	}
	if (child < 0 || waitpid(child, &status, 0) != child) {
		fail("fork errno=%ld", errno, 0);
	}
	close(ends[1]);
	if (WIFSIGNALED(status)) {
		snprintf(alt_problem, sizeof(alt_problem), "; 8 KB alternate stack%s: the child died of signal %d", where,
		    WTERMSIG(status));
		close(ends[0]);
		return;
	}
	if (WEXITSTATUS(status) != 0 || read(ends[0], result, 2 * sizeof(int)) != 2 * (ssize_t)sizeof(int)) {
		snprintf(alt_problem, sizeof(alt_problem), "; 8 KB alternate stack%s: the child exited with %d", where,
		    WEXITSTATUS(status));
		close(ends[0]);
		return;
	}
	close(ends[0]);
	if (result[0] == 0 || result[1] == 0) {
		snprintf(alt_problem, sizeof(alt_problem), "; 8 KB alternate stack%s not exercised: on it %d, inside %d", where,
		    result[0], result[1]);
	}
}

static void* small_alt_second_thread(void* result) {
	small_alt(" in the child of a second thread", 1, result);
	return NULL;
}
/* END_SMALL_ALTSTACK */

/* START_MANY_THREADS */
static pthread_t batch[BATCH];
/* how many of `batch` may be signalled; it grows without the lock, and goes back to 0 under it before the join */
static int batch_live;
static pthread_mutex_t batch_lock = PTHREAD_MUTEX_INITIALIZER;
/* the threads which begin and end while the signals arrive are the last ones made */
#define NEWEST 8
static volatile sig_atomic_t stop_sending, received;

static void count_signal(int number) {
	(void)number;
	++received;
}

static void* leaf(void* unused) {
	(void)unused;
	(void)getppid();
	return NULL;
}

static void* sender(void* unused) {
	unsigned round = 0;
	int i, live;
	(void)unused;

	while (!stop_sending) {
		pthread_mutex_lock(&batch_lock);
		live = __atomic_load_n(&batch_live, __ATOMIC_ACQUIRE);
		for (i = live > NEWEST ? live - NEWEST : 0; i < live; ++i) {
			pthread_kill(batch[i], SIGUSR1);
		}
		if (live > NEWEST) { /* one which ended long ago and is not joined yet */
			pthread_kill(batch[round % (unsigned)(live - NEWEST)], SIGUSR1);
		}
		pthread_mutex_unlock(&batch_lock);
		if (++round % 8 == 0) {
			kill(getpid(), SIGUSR2);
		}
		nap(500);
	}
	return NULL;
}

static int thread_count(void) {
	thread_act_array_t list;
	mach_msg_type_number_t n = 0, i;

	if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) {
		fail("task_threads", 0, 0);
	}
	for (i = 0; i < n; ++i) {
		mach_port_deallocate(mach_task_self(), list[i]);
	}
	vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(*list));
	return (int)n;
}

/* creates and joins `threads` threads; returns when the kernel has none of them left */
static void run_threads(int threads, int others) {
	int done, i, waits;

	for (done = 0; done < threads; done += BATCH) {
		for (i = 0; i < BATCH; ++i) {
			int error = pthread_create(&batch[i], NULL, leaf, NULL);
			if (error != 0) {
				fail("pthread_create error=%ld after %ld threads", error, done + i);
			}
			/* without the lock: the sender holds it for a dozen requests to the server */
			__atomic_store_n(&batch_live, i + 1, __ATOMIC_RELEASE);
		}
		for (waits = 0; thread_count() > others; ++waits) {
			if (waits > 20000) {
				fail("%ld threads are still there after the batch at %ld", thread_count() - others, done);
			}
			nap(1000);
		}
		pthread_mutex_lock(&batch_lock);
		__atomic_store_n(&batch_live, 0, __ATOMIC_RELEASE);
		pthread_mutex_unlock(&batch_lock);
		for (i = 0; i < BATCH; ++i) {
			pthread_join(batch[i], NULL);
		}
	}
	nap(100000);
}

static void census(long* mappings, long* kib) {
	vm_address_t address = 0;
	vm_size_t size = 0;
	long count = 0, total = 0;

	for (;;) {
		vm_region_basic_info_data_64_t info;
		mach_msg_type_number_t n = VM_REGION_BASIC_INFO_COUNT_64;
		mach_port_t object = MACH_PORT_NULL;

		if (vm_region_64(mach_task_self(), &address, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &n, &object)
		    != KERN_SUCCESS) {
			break;
		}
		++count;
		total += (long)(size / 1024);
		address += size;
		if (size == 0 || count > 100000) {
			fail("vm_region_64 does not advance: %ld regions, size %ld", count, (long)size);
		}
	}
	if (count < 10) {
		fail("vm_region_64 found only %ld regions", count, 0);
	}
	*mappings = count;
	*kib = total;
}
/* END_MANY_THREADS */

int main(void) {
	const char* wanted = getenv("THREADS");
	int threads = wanted != NULL ? atoi(wanted) : 2000;
	long mappings[3], kib[3];
	struct sigaction action;
	pthread_t signals;
	int alt[2] = { 0, 0 }, second[2] = { 0, 0 }, grandchild[2] = { 0, 0 }, others;

	setvbuf(stdout, NULL, _IONBF, 0);
	small_alt("", 1, alt);
	if (alt_problem[0] == '\0') {
		const int before = thread_count();
		pthread_t forker;

		if (pthread_create(&forker, NULL, small_alt_second_thread, second) != 0) {
			fail("pthread_create of the forking thread", 0, 0);
		}
		pthread_join(forker, NULL);
		while (thread_count() > before) {
			nap(1000);
		}
	}
	if (alt_problem[0] == '\0') {
		small_alt(" in a child of a child", 2, grandchild);
	}
	printf("probe: 8 KB alternate stack, on it %d/%d/%d, signals inside %d/%d/%d%s\n", alt[0], second[0], grandchild[0],
	    alt[1], second[1], grandchild[1], alt_problem);

	others = thread_count();
	run_threads(2 * BATCH, others);
	census(&mappings[0], &kib[0]);
	printf("probe: start mappings=%ld kib=%ld\n", mappings[0], kib[0]);
	run_threads(threads, others);
	census(&mappings[1], &kib[1]);
	printf("probe: after %d threads mappings=%ld kib=%ld\n", threads, mappings[1], kib[1]);

	memset(&action, 0, sizeof(action));
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESTART;
	action.sa_handler = count_signal;
	sigaction(SIGUSR1, &action, NULL);
	sigaction(SIGUSR2, &action, NULL);
	if (pthread_create(&signals, NULL, sender, NULL) != 0) {
		fail("pthread_create of the sender", 0, 0);
	}
	run_threads(threads, others + 1);
	stop_sending = 1;
	pthread_join(signals, NULL);
	census(&mappings[2], &kib[2]);
	printf("probe: after %d threads under signals mappings=%ld kib=%ld signals=%d\n", threads, mappings[2], kib[2],
	    (int)received);

	if (received == 0) {
		fail("no signal was handled", 0, 0);
	}
	if (mappings[1] - mappings[0] > SLACK_MAPPINGS || mappings[2] - mappings[0] > SLACK_MAPPINGS) {
		fail("mappings grew from %ld to %ld", mappings[0], mappings[2]);
	}
	if (kib[1] - kib[0] > SLACK_KIB || kib[2] - kib[0] > SLACK_KIB) {
		fail("size grew from %ld KiB to %ld KiB", kib[0], kib[2]);
	}
	if (alt_problem[0] != '\0') {
		fail("threads left nothing behind", 0, 0);
	}
	printf("PROBE-OK " NAME " threads=%d mappings=%ld/%ld/%ld kib=%ld/%ld/%ld signals=%d small_alt=%d/%d\n", threads,
	    mappings[0], mappings[1], mappings[2], kib[0], kib[1], kib[2], (int)received, alt[0], alt[1]);
	return 0;
}
