/* dyld-info-death-probe.c - who asks where dyld of another task keeps its image list always gets an answer.
 *
 * START_AI_HEADER
 * MODULE: tests/src/dyld-info-death-probe.c
 * PURPOSE: task_info(TASK_DYLD_INFO) waits while a task that has just started has not told its address. The wait has
 *   to end in every way the task can go on:
 *     forked-child-answers    a child made by fork() alone never tells an address of its own: it has that of its
 *                             parent, whose images it runs;
 *     started-task-answers    the caller waits before the address is told and gets it once it is;
 *     ended-task-answers      the task is killed before it told anything: the caller gets an error.
 *   A started task is held between its arrival at the server and the address: it is stopped and goes on for a moment at
 *   a time, until a question to the stopped task finds that it has arrived and has not told yet. A task that went from
 *   its arrival to the address within one step is of no use for this: another one is started in its place.
 * INTERFACE: no arguments (the probe starts itself with the argument "wait").
 *     DYLD-INFO-DEATH <case> ok|FAIL (<detail>)
 *     PROBE-OK dyld-info-death: 3 cases    |    PROBE-FAIL dyld-info-death: F of 3 cases failed; exit 0 / 1
 * END_AI_HEADER
 */
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>

extern int _NSGetExecutablePath(char *, uint32_t *);

/* a call about a stopped task that did not return for this long waits for the address */
#define SETTLED_MS 400
/* the address or the end of a task was made known: the answer is due */
#define ANSWER_MS 2000
/* one of the started tasks is found between its arrival at the server and the address */
#define START_MS 20000
/* the time a stopped task goes on for: a small part of what the loader needs from its arrival to the address */
#define STEP_MS 2

static char path[1024];
static int failed, total;

static void res(const char *name, const char *why, const char *detail)
{
	printf("DYLD-INFO-DEATH %s %s (%s%s%s)\n", name, why ? "FAIL" : "ok", why ? why : "", why && *detail ? ", " : "",
			detail);
	fflush(stdout);
	total++;
	if (why)
		failed++;
}

static long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* START_ASK */
/* the question on a thread of its own: it may never come back, and then the thread is left behind with its memory */
struct question {
	mach_port_t task;
	kern_return_t kr;
	task_dyld_info_data_t info;
	int answered[2];
};

static void *ask(void *arg)
{
	struct question *q = arg;
	mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;

	q->kr = task_info(q->task, TASK_DYLD_INFO, (task_info_t)&q->info, &count);
	(void)!write(q->answered[1], "a", 1);
	return NULL;
}

static struct question *asked(mach_port_t task)
{
	struct question *q = calloc(1, sizeof *q);
	pthread_t thread;

	if (!q || pipe(q->answered) != 0)
		return NULL;
	q->task = task;
	return pthread_create(&thread, NULL, ask, q) == 0 && pthread_detach(thread) == 0 ? q : NULL;
}

static int answered_within(struct question *q, int ms)
{
	struct pollfd p = { q->answered[0], POLLIN, 0 };
	long end = now_ms() + ms;
	int r;

	do {
		long left = end - now_ms();
		r = poll(&p, 1, left > 0 ? (int)left : 0);
	} while (r < 0 && errno == EINTR);
	return r == 1;
}

/* only for a question that was answered: its thread is done with the memory */
static void forget(struct question *q)
{
	close(q->answered[0]);
	close(q->answered[1]);
	free(q);
}
/* END_ASK */

static void ended(pid_t pid)
{
	kill(pid, SIGKILL);
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;
}

static void forked_child(void)
{
	task_dyld_info_data_t own;
	mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;
	mach_port_t task = MACH_PORT_NULL;
	const char *why = NULL;
	char detail[160] = "";
	struct question *q = NULL;
	pid_t pid;

	if (task_info(mach_task_self(), TASK_DYLD_INFO, (task_info_t)&own, &count) != KERN_SUCCESS)
		return res("forked-child-answers", "no address of this task", detail);
	pid = fork();
	if (pid == 0)
		for (;;)
			pause();
	if (pid < 0)
		return res("forked-child-answers", "fork", detail);
	if (task_for_pid(mach_task_self(), pid, &task) != KERN_SUCCESS)
		why = "no port of the child";
	else if (!(q = asked(task)))
		why = "no thread";
	else if (!answered_within(q, ANSWER_MS))
		why = "the call does not return";
	else if (q->kr != KERN_SUCCESS)
		why = "the call failed";
	else if (q->info.all_image_info_addr != own.all_image_info_addr)
		why = "not the address of the parent";
	if (q && answered_within(q, 0))
		snprintf(detail, sizeof detail, "kr 0x%x address 0x%llx, this task has 0x%llx", q->kr,
				(unsigned long long)q->info.all_image_info_addr, (unsigned long long)own.all_image_info_addr);
	ended(pid);
	res("forked-child-answers", why, detail);
}

/* START_HELD_TASK */
/* a question to the started task that is waiting for the address; the task is left stopped. Until it has arrived, its pid
 * still names what the fork left, and that answers at once with the address of this task: the task goes on for a step,
 * and is asked again. An address of its own means that the wait is over: the task is missed */
static struct question *waiting_question(pid_t pid, uint64_t own, long end, int *missed, const char **why, char *detail,
		size_t size)
{
	int steps;

	*missed = 0;
	*why = "no question found the task waiting";
	for (steps = 0; now_ms() < end; steps++) {
		mach_port_t task = MACH_PORT_NULL;

		kill(pid, SIGSTOP);
		if (task_for_pid(mach_task_self(), pid, &task) == KERN_SUCCESS) {
			struct question *q = asked(task);

			if (!q) {
				*why = "no thread";
				return NULL;
			}
			if (!answered_within(q, SETTLED_MS)) {
				*why = NULL;
				return q;
			}
			snprintf(detail, size, "last answer kr 0x%x address 0x%llx after %d steps", q->kr,
					(unsigned long long)q->info.all_image_info_addr, steps);
			*missed = q->kr == KERN_SUCCESS && q->info.all_image_info_addr != 0 && q->info.all_image_info_addr != own;
			forget(q);
			mach_port_deallocate(mach_task_self(), task);
			if (*missed)
				return NULL;
		}
		kill(pid, SIGCONT);
		poll(NULL, 0, STEP_MS);
	}
	return NULL;
}

static void held_task(const char *name, int kill_it)
{
	const char *why = NULL;
	char detail[160] = "";
	task_dyld_info_data_t own;
	mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;
	struct question *q;
	long from, took, end = now_ms() + START_MS;
	int missed, tasks = 0;
	pid_t pid;

	if (task_info(mach_task_self(), TASK_DYLD_INFO, (task_info_t)&own, &count) != KERN_SUCCESS)
		return res(name, "no address of this task", detail);
	for (;;) {
		pid = fork();
		if (pid == 0) {
			execl(path, path, "wait", (char *)NULL);
			_exit(127);
		}
		if (pid < 0)
			return res(name, "fork", detail);
		tasks++;
		q = waiting_question(pid, own.all_image_info_addr, end, &missed, &why, detail, sizeof detail);
		if (!missed || now_ms() >= end)
			break;
		ended(pid);
	}
	if (q) {
		from = now_ms();
		kill(pid, kill_it ? SIGKILL : SIGCONT);
		if (!answered_within(q, ANSWER_MS))
			why = "the call does not return";
		else if (kill_it && q->kr == KERN_SUCCESS)
			why = "an address of a task that told none";
		else if (!kill_it && (q->kr != KERN_SUCCESS || q->info.all_image_info_addr == 0))
			why = "no address";
		took = now_ms() - from;
		if (answered_within(q, 0))
			snprintf(detail, sizeof detail, "kr 0x%x address 0x%llx after %ld ms, started task %d", q->kr,
					(unsigned long long)q->info.all_image_info_addr, took, tasks);
	}
	ended(pid);
	res(name, why, detail);
}
/* END_HELD_TASK */

int main(int argc, char **argv)
{
	uint32_t size = sizeof path;

	if (argc > 1 && strcmp(argv[1], "wait") == 0)
		for (;;)
			pause();
	if (_NSGetExecutablePath(path, &size) != 0) {
		printf("PROBE-FAIL dyld-info-death: no path of this program\n");
		return 1;
	}
	forked_child();
	held_task("started-task-answers", 0);
	held_task("ended-task-answers", 1);
	if (failed)
		printf("PROBE-FAIL dyld-info-death: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK dyld-info-death: %d cases\n", total);
	fflush(stdout);
	_exit(failed != 0);
}
