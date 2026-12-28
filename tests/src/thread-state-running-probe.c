/* thread-state-running-probe.c - registers of other threads through thread_get_state()/thread_set_state().
 * Cases, each a thread the caller never signalled before unless noted:
 *   running   spins in a known asm loop: pc inside the loop, a marker register intact; thread_set_state() moves it
 *             to a second loop, and the next read sees it there (so the registers are not a stale copy)
 *   read      sleeps in read() on a pipe: pc in libsystem_kernel, read() still returns the byte
 *   semaphore sleeps in semaphore_wait(), a wait inside the server: pc in libsystem_kernel, the wait still completes
 *   mutex     sleeps on a mutex the caller holds (the shape of a collector holding a runtime lock): no deadlock
 *   mutual    two threads read each other at once: both loops end
 *   dead      the thread has exited: an error, not a hang and not registers
 *   objc      16 threads in objc_msgSend while methods are added (caches are replaced and collected): every
 *             message reaches its method and no thread reads as pc == 0
 * Output: TSR lines, then one line PROBE-OK/PROBE-FAIL thread-state-running: ... A watchdog ends a hung case. */
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/semaphore.h>
#include <mach/thread_act.h>

#define MARKER 0x5eedfacecafebeefULL
#define WORKERS 16
#define SELECTORS 64

__asm__(".text\n"
	".p2align 4\n"
	".globl _probe_spin_a\n"
	"_probe_spin_a:\n"
	"	movabsq $0x5eedfacecafebeef, %r8\n"
	"	movl $1, (%rsi)\n"
	"1:	pause\n"
	"	cmpl $0, (%rdi)\n"
	"	je 1b\n"
	"	ret\n"
	".globl _probe_spin_b\n"
	"_probe_spin_b:\n"
	"	movl $1, (%rdx)\n"
	"2:	pause\n"
	"	cmpl $0, (%rdi)\n"
	"	je 2b\n"
	"	ret\n"
	".globl _probe_spin_end\n"
	"_probe_spin_end:\n");
extern void probe_spin_a(volatile int *stop, volatile int *in_a, volatile int *in_b);
extern void probe_spin_b(void);
extern void probe_spin_end(void);

static const char *volatile current_case = "start";
static int failures;

static void fail(const char *what, long detail)
{
	printf("TSR-BAD case=%s %s (%ld / 0x%lx)\n", current_case, what, detail, (unsigned long)detail);
	failures++;
}

static double microseconds(uint64_t ticks)
{
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	return (double)ticks * tb.numer / tb.denom / 1000.0;
}

static void *watchdog(void *arg)
{
	/* its sleeps are cut short when this thread's state is read: go by the clock */
	uint64_t start = mach_absolute_time();
	while (microseconds(mach_absolute_time() - start) < 150e6)
		usleep(200000);
	printf("PROBE-FAIL timeout thread-state-running: hung in case %s\n", current_case);
	fflush(stdout);
	_exit(1);
	return NULL;
}

static kern_return_t get_state(thread_act_t thread, x86_thread_state64_t *state)
{
	mach_msg_type_number_t count = x86_THREAD_STATE64_COUNT;
	memset(state, 0, sizeof(*state));
	return thread_get_state(thread, x86_THREAD_STATE64, (thread_state_t)state, &count);
}

static int in_libsystem_kernel(uint64_t pc)
{
	Dl_info info;
	return pc && dladdr((void *)pc, &info) && info.dli_fname && strstr(info.dli_fname, "libsystem_kernel");
}

static void report_pc(const char *label, uint64_t pc)
{
	Dl_info info = {0};
	if (pc)
		dladdr((void *)pc, &info);
	printf("TSR %s pc=0x%llx image=%s symbol=%s\n", label, (unsigned long long)pc,
		info.dli_fname ? info.dli_fname : "?", info.dli_sname ? info.dli_sname : "?");
}

/* case running */

static volatile int spin_stop, spin_in_a, spin_in_b;

static void *spinner(void *arg)
{
	probe_spin_a(&spin_stop, &spin_in_a, &spin_in_b);
	return NULL;
}

static void case_running(void)
{
	pthread_t t;
	x86_thread_state64_t state;
	current_case = "running";
	pthread_create(&t, NULL, spinner, NULL);
	thread_act_t port = pthread_mach_thread_np(t);
	while (!spin_in_a)
		usleep(1000);

	uint64_t start = mach_absolute_time();
	kern_return_t kr = get_state(port, &state);
	printf("TSR running kr=%d us=%.0f\n", kr, microseconds(mach_absolute_time() - start));
	report_pc("running", state.__rip);
	if (kr != KERN_SUCCESS)
		fail("thread_get_state", kr);
	if (state.__rip < (uint64_t)probe_spin_a || state.__rip >= (uint64_t)probe_spin_b)
		fail("pc is not in the loop", state.__rip);
	if (state.__r8 != MARKER)
		fail("marker register", state.__r8);

	state.__rip = (uint64_t)probe_spin_b;
	kr = thread_set_state(port, x86_THREAD_STATE64, (thread_state_t)&state, x86_THREAD_STATE64_COUNT);
	if (kr != KERN_SUCCESS)
		fail("thread_set_state", kr);
	for (int i = 0; i < 2000 && !spin_in_b; i++)
		usleep(1000);
	if (!spin_in_b)
		fail("the new pc was not applied", 0);

	/* signalled before and running again: a stale copy would still show the first loop */
	kr = get_state(port, &state);
	if (spin_in_b && (kr != KERN_SUCCESS || state.__rip < (uint64_t)probe_spin_b || state.__rip >= (uint64_t)probe_spin_end))
		fail("second read does not see the second loop", state.__rip);

	/* a suspended thread: two reads agree */
	x86_thread_state64_t again;
	if ((kr = thread_suspend(port)) != KERN_SUCCESS)
		fail("thread_suspend", kr);
	kr = get_state(port, &state);
	kern_return_t kr2 = get_state(port, &again);
	if (kr != KERN_SUCCESS || kr2 != KERN_SUCCESS || state.__rip != again.__rip || state.__r8 != MARKER)
		fail("suspended reads", kr ? kr : kr2);
	thread_resume(port);

	spin_stop = 1;
	pthread_join(t, NULL);
}

/* case read */

static int pipe_fds[2];
static volatile ssize_t read_result;

static void *reader(void *arg)
{
	char byte;
	read_result = read(pipe_fds[0], &byte, 1);
	return NULL;
}

static void case_read(void)
{
	pthread_t t;
	x86_thread_state64_t state;
	current_case = "read";
	pipe(pipe_fds);
	pthread_create(&t, NULL, reader, NULL);
	usleep(300000);
	kern_return_t kr = get_state(pthread_mach_thread_np(t), &state);
	report_pc("read", state.__rip);
	if (kr != KERN_SUCCESS)
		fail("thread_get_state", kr);
	if (!in_libsystem_kernel(state.__rip))
		fail("pc is not in libsystem_kernel", state.__rip);
	write(pipe_fds[1], "x", 1);
	pthread_join(t, NULL);
	if (read_result != 1)
		fail("read() result", read_result);
}

/* case semaphore */

static semaphore_t sleep_sem;
static volatile int sem_aborted;
static volatile kern_return_t sem_result;

static void *sem_sleeper(void *arg)
{
	kern_return_t kr;
	while ((kr = semaphore_wait(sleep_sem)) == KERN_ABORTED)
		sem_aborted++;
	sem_result = kr;
	return NULL;
}

static void case_semaphore(void)
{
	pthread_t t;
	x86_thread_state64_t state;
	current_case = "semaphore";
	semaphore_create(mach_task_self(), &sleep_sem, SYNC_POLICY_FIFO, 0);
	pthread_create(&t, NULL, sem_sleeper, NULL);
	usleep(300000);
	kern_return_t kr = get_state(pthread_mach_thread_np(t), &state);
	report_pc("semaphore", state.__rip);
	if (kr != KERN_SUCCESS)
		fail("thread_get_state", kr);
	if (!in_libsystem_kernel(state.__rip))
		fail("pc is not in libsystem_kernel", state.__rip);
	usleep(100000);
	semaphore_signal(sleep_sem);
	pthread_join(t, NULL);
	if (sem_result != KERN_SUCCESS)
		fail("semaphore_wait result", sem_result);
	/* XNU never interrupts a wait for a state read: the count says whether this kernel does */
	printf("TSR semaphore aborted_waits=%d\n", sem_aborted);
}

/* case mutex */

static pthread_mutex_t held = PTHREAD_MUTEX_INITIALIZER;
static volatile int blocker_ready, blocker_done;

static void *blocker(void *arg)
{
	blocker_ready = 1;
	pthread_mutex_lock(&held);
	pthread_mutex_unlock(&held);
	blocker_done = 1;
	return NULL;
}

static void case_mutex(void)
{
	x86_thread_state64_t state;
	current_case = "mutex";
	for (int i = 0; i < 50; i++) {
		pthread_t t;
		blocker_ready = blocker_done = 0;
		pthread_mutex_lock(&held);
		pthread_create(&t, NULL, blocker, NULL);
		while (!blocker_ready)
			usleep(100);
		usleep(i % 5 * 1000);
		kern_return_t kr = get_state(pthread_mach_thread_np(t), &state);
		pthread_mutex_unlock(&held);
		pthread_join(t, NULL);
		if (kr != KERN_SUCCESS || !state.__rip || !blocker_done) {
			fail("read of a thread blocked on a held mutex", kr);
			break;
		}
	}
}

/* case mutual */

static volatile thread_act_t mutual_port[2];
static volatile int mutual_ok[2], mutual_err[2], mutual_finished;

static void *mutual_reader(void *arg)
{
	long me = (long)arg;
	x86_thread_state64_t state;
	mutual_port[me] = pthread_mach_thread_np(pthread_self());
	while (!mutual_port[1 - me])
		usleep(100);
	for (int i = 0; i < 200; i++) {
		if (get_state(mutual_port[1 - me], &state) == KERN_SUCCESS)
			mutual_ok[me]++;
		else
			mutual_err[me]++;
		/* out of step with the other loop, so that not every read meets the other one */
		usleep(i * (me + 1) % 300);
	}
	/* stay alive until the other loop is over, so that it reads a live thread */
	__sync_fetch_and_add(&mutual_finished, 1);
	while (mutual_finished < 2)
		usleep(1000);
	return NULL;
}

static void case_mutual(void)
{
	pthread_t a, b;
	current_case = "mutual";
	uint64_t start = mach_absolute_time();
	pthread_create(&a, NULL, mutual_reader, (void *)0L);
	pthread_create(&b, NULL, mutual_reader, (void *)1L);
	pthread_join(a, NULL);
	pthread_join(b, NULL);
	printf("TSR mutual ok=%d,%d errors=%d,%d ms=%.0f\n", mutual_ok[0], mutual_ok[1], mutual_err[0], mutual_err[1],
		microseconds(mach_absolute_time() - start) / 1000);
	if (mutual_ok[0] + mutual_ok[1] == 0)
		fail("no read succeeded", mutual_err[0]);
}

/* case dead */

#define EXIT_LIMIT_US 10e6

static void *leaver(void *arg)
{
	return NULL;
}

static void case_dead(void)
{
	x86_thread_state64_t state;
	double slowest = 0;
	current_case = "dead";
	for (int i = 0; i < 50; i++) {
		pthread_t t;
		pthread_create(&t, NULL, leaver, NULL);
		thread_act_t port = pthread_mach_thread_np(t);
		if (i & 1)
			usleep(i * 100);
		/* racing the exit: registers or an error, never a hang */
		(void)get_state(port, &state);
		pthread_join(t, NULL);
		/* pthread_join() returns once the thread has marked itself exited, which is before its last system call:
		 * until that call is served the thread still has registers. That the reads turn into errors is promised,
		 * the moment is not. */
		uint64_t joined = mach_absolute_time();
		kern_return_t kr;
		while ((kr = get_state(port, &state)) == KERN_SUCCESS &&
				microseconds(mach_absolute_time() - joined) < EXIT_LIMIT_US)
			usleep(2000);
		double gone = microseconds(mach_absolute_time() - joined);
		if (kr == KERN_SUCCESS) {
			fail("a joined thread still has registers", state.__rip);
			break;
		}
		if (gone > slowest)
			slowest = gone;
		if (i == 0)
			printf("TSR dead kr=0x%x\n", kr);
	}
	printf("TSR dead slowest_us=%.0f\n", slowest);
}

/* case objc */

typedef void *class_t, *object_t, *sel_t;
typedef long (*method_t)(object_t, sel_t);

static void *msg_send;
static object_t objects[WORKERS];
static sel_t selectors[SELECTORS];
static volatile int objc_stop;
static volatile long messages, wrong;

static long answer(object_t self, sel_t cmd)
{
	return (long)cmd;
}

static void *messenger(void *arg)
{
	long me = (long)arg;
	while (!objc_stop) {
		for (int i = 0; i < SELECTORS; i++)
			if (((method_t)msg_send)(objects[me], selectors[i]) != (long)selectors[i])
				__sync_fetch_and_add(&wrong, 1);
		__sync_fetch_and_add(&messages, SELECTORS);
	}
	return NULL;
}

static void case_objc(void)
{
	current_case = "objc";
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW);
	if (!objc) {
		fail("dlopen libobjc", 0);
		return;
	}
	class_t (*get_class)(const char *) = dlsym(objc, "objc_getClass");
	class_t (*allocate_pair)(class_t, const char *, size_t) = dlsym(objc, "objc_allocateClassPair");
	void (*register_pair)(class_t) = dlsym(objc, "objc_registerClassPair");
	signed char (*add_method)(class_t, sel_t, void *, const char *) = dlsym(objc, "class_addMethod");
	sel_t (*sel_register)(const char *) = dlsym(objc, "sel_registerName");
	object_t (*create_instance)(class_t, size_t) = dlsym(objc, "class_createInstance");
	msg_send = dlsym(objc, "objc_msgSend");

	char name[64];
	for (int i = 0; i < SELECTORS; i++) {
		snprintf(name, sizeof(name), "probeAnswer%d", i);
		selectors[i] = sel_register(name);
	}
	class_t classes[WORKERS];
	for (int c = 0; c < WORKERS; c++) {
		snprintf(name, sizeof(name), "ProbeClass%d", c);
		classes[c] = allocate_pair(get_class("NSObject"), name, 0);
		for (int i = 0; i < SELECTORS; i++)
			add_method(classes[c], selectors[i], (void *)answer, "q@:");
		register_pair(classes[c]);
		objects[c] = create_instance(classes[c], 0);
	}

	pthread_t threads[WORKERS];
	for (long i = 0; i < WORKERS; i++)
		pthread_create(&threads[i], NULL, messenger, (void *)i);
	usleep(200000);

	int added = 0, reads = 0, read_errors = 0, zero_pc = 0;
	uint64_t start = mach_absolute_time(), read_ticks = 0;
	while (added < 4000 && microseconds(mach_absolute_time() - start) < 20e6) {
		/* a new method empties the class cache; the old buckets are freed once no thread is inside a lookup */
		snprintf(name, sizeof(name), "probeChurn%d", added);
		add_method(classes[added % WORKERS], sel_register(name), (void *)answer, "q@:");
		added++;
		if (added % 16 == 0) {
			x86_thread_state64_t state;
			uint64_t before = mach_absolute_time();
			kern_return_t kr = get_state(pthread_mach_thread_np(threads[added / 16 % WORKERS]), &state);
			read_ticks += mach_absolute_time() - before;
			reads++;
			if (kr != KERN_SUCCESS)
				read_errors++;
			else if (!state.__rip)
				zero_pc++;
		}
		usleep(1000);
	}
	objc_stop = 1;
	for (int i = 0; i < WORKERS; i++)
		pthread_join(threads[i], NULL);
	printf("TSR objc methods_added=%d messages=%ld wrong=%ld reads=%d read_errors=%d zero_pc=%d read_us=%.0f\n",
		added, messages, wrong, reads, read_errors, zero_pc, reads ? microseconds(read_ticks) / reads : 0);
	if (wrong)
		fail("messages reached the wrong method", wrong);
	if (zero_pc)
		fail("threads read as pc == 0", zero_pc);
	if (reads && read_errors == reads)
		fail("no read succeeded", read_errors);
}

int main(void)
{
	pthread_t dog;
	setvbuf(stdout, NULL, _IONBF, 0);
	pthread_create(&dog, NULL, watchdog, NULL);

	case_running();
	case_read();
	case_semaphore();
	case_mutex();
	case_mutual();
	case_dead();
	case_objc();

	if (failures)
		printf("PROBE-FAIL thread-state-running: failures=%d\n", failures);
	else
		printf("PROBE-OK thread-state-running: all cases\n");
	return failures != 0;
}
