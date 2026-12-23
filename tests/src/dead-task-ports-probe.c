/* dead-task-ports-probe.c - a process that dies while its threads wait inside the server must still give up its ports.
 * One forked process per case. It parks a thread in one way of waiting, gives the parent a send right to a port of its
 * own and takes the only send right to a port of the parent's. Then it is killed ("exit" case: it calls exit()).
 * The parent must get, within WAIT_MS:
 *   MACH_NOTIFY_DEAD_NAME    for its right to the dead process's port; a send to that name is then refused with
 *                            MACH_SEND_INVALID_DEST;
 *   MACH_NOTIFY_NO_SENDERS   for the port whose only send right the dead process held.
 * The "none" case parks nothing: it tells a broken setup from a task that is never torn down.
 * Cases: none, one per way of waiting, all of them twice over, the same with exit(), and then:
 *   exec                     a thread parked in a send, the process calls exec(): the new image finds its memory
 *                            untouched, the old thread's message is not written back into it;
 *   caller                   the killed process was calling into another task (vm_*, thread_get_state). A third process
 *                            still gets answers, the other task's memory included, and the dead one is torn down;
 *   caller-of-stopped        the same with the other task stopped (SIGSTOP): the server answers, and the dead process is
 *                            torn down once the other task goes on ("-killed": once it is killed).
 * A server that stops answering ends the probe: the cases after it are not run.
 * Verdict: "PROBE-OK dead-task-ports N/N cases" or "PROBE-FAIL dead-task-ports <case>:<what is missing> ...". */
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/notify.h>
#include <mach/semaphore.h>
#include <mach/thread_act.h>

#define WAIT_MS 4000
#define SETUP_MS 10000
#define SETTLE_US 300000
#define ANSWER_MS 10000
#define HAMMERS 4
/* how far below the caller's frame the exec case sends from: no start of an image gets that deep */
#define FAR_DOWN (2 * 1024 * 1024)
#define MARK 0xa5

#define ID_READY 100
#define ID_HOLD 101
#define ID_HELD 102
#define ID_TARGET 103

#ifdef __arm64__
#define STATE_FLAVOR ARM_THREAD_STATE64
#define STATE_COUNT ARM_THREAD_STATE64_COUNT
#else
#define STATE_FLAVOR x86_THREAD_STATE64
#define STATE_COUNT x86_THREAD_STATE64_COUNT
#endif

struct port_message {
	mach_msg_header_t header;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t port;
	mach_msg_trailer_t trailer;
};

union any_message {
	mach_msg_header_t header;
	struct port_message with_port;
	char room[512];
};

/* START_MESSAGES */
static kern_return_t send_message(mach_port_t to, int id, mach_port_t right, mach_msg_type_name_t disposition)
{
	struct port_message m;
	mach_msg_size_t size = sizeof m.header;

	memset(&m, 0, sizeof m);
	m.header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	m.header.msgh_remote_port = to;
	m.header.msgh_id = id;
	if (right != MACH_PORT_NULL) {
		m.header.msgh_bits |= MACH_MSGH_BITS_COMPLEX;
		m.body.msgh_descriptor_count = 1;
		m.port.name = right;
		m.port.disposition = disposition;
		m.port.type = MACH_MSG_PORT_DESCRIPTOR;
		size = sizeof m - sizeof m.trailer;
	}
	m.header.msgh_size = size;
	return mach_msg(&m.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, size, 0, MACH_PORT_NULL, WAIT_MS, MACH_PORT_NULL);
}

static kern_return_t receive_message(mach_port_t from, union any_message *m, mach_msg_timeout_t ms)
{
	memset(m, 0, sizeof *m);
	return mach_msg(&m->header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof *m, from, ms, MACH_PORT_NULL);
}
/* END_MESSAGES */

/* START_PARKED: the waiting side. Every function here ends in a wait that nothing in the probe ever ends. */
static void must(const char *what, long code)
{
	if (code == 0)
		return;
	printf("PROBE-DETAIL dead-task-ports setup: %s failed (0x%lx)\n", what, code);
	_exit(1);
}

static mach_port_t new_right(mach_port_right_t right)
{
	mach_port_t name = MACH_PORT_NULL;
	must("mach_port_allocate", mach_port_allocate(mach_task_self(), right, &name));
	return name;
}

static mach_port_t new_port(void)
{
	mach_port_t port = new_right(MACH_PORT_RIGHT_RECEIVE);
	must("mach_port_insert_right", mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND));
	return port;
}

static mach_port_t new_set_with_port(void)
{
	mach_port_t set = new_right(MACH_PORT_RIGHT_PORT_SET);
	must("mach_port_insert_member", mach_port_insert_member(mach_task_self(), new_port(), set));
	return set;
}

static void receive_forever(mach_port_t from, mach_msg_option_t option, mach_msg_timeout_t ms)
{
	union any_message m;
	mach_msg(&m.header, MACH_RCV_MSG | option, 0, sizeof m, from, ms, MACH_PORT_NULL);
}

static void *park_receive(void *unused)
{
	receive_forever(new_port(), 0, MACH_MSG_TIMEOUT_NONE);
	return NULL;
}

static void *park_receive_set(void *unused)
{
	receive_forever(new_set_with_port(), 0, MACH_MSG_TIMEOUT_NONE);
	return NULL;
}

static void *park_receive_timed(void *unused)
{
	receive_forever(new_port(), MACH_RCV_TIMEOUT, 600000);
	return NULL;
}

static void *park_send_full(void *unused)
{
	mach_port_t port = new_port();
	mach_msg_header_t header;
	int i;

	/* nobody reads the port: a send blocks once its queue is full */
	for (i = 0; i < 64; i++) {
		memset(&header, 0, sizeof header);
		header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
		header.msgh_remote_port = port;
		header.msgh_size = sizeof header;
		mach_msg(&header, MACH_SEND_MSG, sizeof header, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	}
	return NULL;
}

static semaphore_t new_semaphore(void)
{
	semaphore_t semaphore;
	must("semaphore_create", semaphore_create(mach_task_self(), &semaphore, SYNC_POLICY_FIFO, 0));
	return semaphore;
}

static void *park_semaphore(void *unused)
{
	semaphore_wait(new_semaphore());
	return NULL;
}

static void *park_semaphore_timed(void *unused)
{
	mach_timespec_t long_time = { 600, 0 };
	semaphore_timedwait(new_semaphore(), long_time);
	return NULL;
}

static pthread_mutex_t held = PTHREAD_MUTEX_INITIALIZER; /* locked by the main thread for good */

static void *park_mutex(void *unused)
{
	pthread_mutex_lock(&held);
	return NULL;
}

static void *park_cond(void *unused)
{
	pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
	pthread_cond_t never = PTHREAD_COND_INITIALIZER;

	pthread_mutex_lock(&mutex);
	for (;;)
		pthread_cond_wait(&never, &mutex);
}

static void *park_stopped(void *unused) /* the main thread stops it with thread_suspend() */
{
	for (;;)
		usleep(1000);
}

static void *park_kevent(void *unused)
{
	struct kevent change, event;
	int kq = kqueue();

	must("kqueue", kq < 0 ? errno : 0);
	EV_SET(&change, new_set_with_port(), EVFILT_MACHPORT, EV_ADD, 0, 0, 0);
	kevent(kq, &change, 1, &event, 1, NULL);
	return NULL;
}

static const struct kind {
	const char *name;
	void *(*park)(void *);
	int stop;
} kinds[] = {
	{ "receive", park_receive, 0 },
	{ "receive-set", park_receive_set, 0 },
	{ "receive-timed", park_receive_timed, 0 },
	{ "send-full", park_send_full, 0 },
	{ "semaphore", park_semaphore, 0 },
	{ "semaphore-timed", park_semaphore_timed, 0 },
	{ "mutex", park_mutex, 0 },
	{ "cond", park_cond, 0 },
	{ "suspended", park_stopped, 1 },
	{ "kevent", park_kevent, 0 },
};
#define KINDS ((int)(sizeof kinds / sizeof kinds[0]))
#define ALL_KINDS ((1 << KINDS) - 1)
/* END_PARKED */

/* START_HAMMER: calls into another task, over and over: the process is killed in the middle of them */
static mach_port_t target;

static void *hammer(void *unused)
{
	thread_act_array_t threads = NULL;
	mach_msg_type_number_t count = 0;
	char data[4096];

	memset(data, 7, sizeof data);
	task_threads(target, &threads, &count);
	for (;;) {
		vm_address_t address = 0;
		vm_offset_t copy = 0;
		mach_msg_type_number_t got = 0, words = STATE_COUNT;
		natural_t state[THREAD_STATE_MAX];

		/* first: it is the call a stopped task cannot complete */
		if (vm_allocate(target, &address, sizeof data, VM_FLAGS_ANYWHERE) != KERN_SUCCESS)
			continue;
		vm_write(target, address, (vm_offset_t)data, sizeof data);
		if (vm_read(target, address, sizeof data, &copy, &got) == KERN_SUCCESS)
			vm_deallocate(mach_task_self(), copy, got);
		if (count > 0)
			thread_get_state(threads[0], STATE_FLAVOR, (thread_state_t)state, &words);
		vm_deallocate(target, address, sizeof data);
	}
	return NULL;
}
/* END_HAMMER */

/* START_CHILD: the main thread stays out of the server's waits at the end: it blocks in read() on a pipe. */
static void child(int mask, int copies, int calls, int go)
{
	mach_port_t up = MACH_PORT_NULL, service;
	union any_message m;
	pthread_t thread;
	char byte;
	int k, c;

	must("task_get_special_port", task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &up));
	service = new_port();
	pthread_mutex_lock(&held);
	for (k = 0; k < KINDS; k++) {
		for (c = 0; (mask & (1 << k)) && c < copies; c++) {
			must("pthread_create", pthread_create(&thread, NULL, kinds[k].park, NULL));
			if (kinds[k].stop) {
				usleep(SETTLE_US / 3);
				must("thread_suspend", thread_suspend(pthread_mach_thread_np(thread)));
			}
		}
	}
	usleep(SETTLE_US);
	must("send ready", send_message(up, ID_READY, service, MACH_MSG_TYPE_COPY_SEND));
	must("receive hold", receive_message(service, &m, SETUP_MS));
	must("hold id", m.header.msgh_id != ID_HOLD);
	if (calls) {
		must("receive target", receive_message(service, &m, SETUP_MS));
		must("target id", m.header.msgh_id != ID_TARGET);
		target = m.with_port.port.name;
		for (c = 0; c < HAMMERS; c++)
			must("pthread_create", pthread_create(&thread, NULL, hammer, NULL));
		usleep(SETTLE_US);
	}
	must("send held", send_message(up, ID_HELD, MACH_PORT_NULL, 0));
	while (read(go, &byte, 1) < 0 && errno == EINTR)
		;
	exit(0);
}
/* END_CHILD */

/* START_PARENT */
static kern_return_t ask(mach_port_t name, mach_msg_id_t which, mach_port_mscount_t sync, mach_port_t to)
{
	mach_port_t previous = MACH_PORT_NULL;
	return mach_port_request_notification(mach_task_self(), name, which, sync, to, MACH_MSG_TYPE_MAKE_SEND_ONCE,
		&previous);
}

/* forks with `port` as the child's bootstrap port */
static pid_t fork_with(mach_port_t port)
{
	mach_port_t before = MACH_PORT_NULL;
	pid_t pid;

	task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &before);
	task_set_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, port);
	pid = fork();
	if (pid != 0)
		task_set_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, before);
	return pid;
}

/* NULL when both notifications came and the dead name refuses a send */
static const char *torn_down(mach_port_t theirs, mach_port_t notify)
{
	union any_message m;
	int dead = 0, no_senders = 0;

	while (!(dead && no_senders) && receive_message(notify, &m, WAIT_MS) == KERN_SUCCESS) {
		if (m.header.msgh_id == MACH_NOTIFY_DEAD_NAME)
			dead = 1;
		else if (m.header.msgh_id == MACH_NOTIFY_NO_SENDERS)
			no_senders = 1;
	}
	if (!dead && !no_senders)
		return "no-dead-name,no-no-senders";
	if (!dead)
		return "no-dead-name";
	if (!no_senders)
		return "no-no-senders";
	if (send_message(theirs, ID_HOLD, MACH_PORT_NULL, 0) != MACH_SEND_INVALID_DEST)
		return "send-to-dead-port-accepted";
	return NULL;
}

/* takes the child from its ID_READY to "it holds a right of ours and we hold one of its own" */
static const char *set_up(mach_port_t up, mach_port_t mine, mach_port_t notify, mach_port_t task, mach_port_t *theirs)
{
	union any_message m;

	if (receive_message(up, &m, SETUP_MS) != KERN_SUCCESS || m.header.msgh_id != ID_READY)
		return "child-not-ready";
	*theirs = m.with_port.port.name;
	if (ask(*theirs, MACH_NOTIFY_DEAD_NAME, 0, notify) != KERN_SUCCESS)
		return "dead-name-request";
	if (send_message(*theirs, ID_HOLD, mine, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS)
		return "send-hold";
	if (task != MACH_PORT_NULL && send_message(*theirs, ID_TARGET, task, MACH_MSG_TYPE_COPY_SEND) != KERN_SUCCESS)
		return "send-target";
	if (receive_message(up, &m, SETUP_MS) != KERN_SUCCESS || m.header.msgh_id != ID_HELD)
		return "child-not-holding";
	if (ask(mine, MACH_NOTIFY_NO_SENDERS, 1, notify) != KERN_SUCCESS)
		return "no-senders-request";
	return NULL;
}

/* NULL when the case passed, otherwise what went wrong */
static const char *run_case(int mask, int copies, int by_exit)
{
	mach_port_t up, mine, notify, theirs = MACH_PORT_NULL;
	const char *why;
	int go[2];
	pid_t pid;

	up = new_port();
	mine = new_right(MACH_PORT_RIGHT_RECEIVE);
	notify = new_right(MACH_PORT_RIGHT_RECEIVE);
	if (pipe(go) != 0)
		return "pipe";
	pid = fork_with(up);
	if (pid == 0) {
		close(go[1]);
		child(mask, copies, 0, go[0]);
	}
	close(go[0]);
	if (pid < 0) {
		close(go[1]);
		return "fork";
	}

	why = set_up(up, mine, notify, MACH_PORT_NULL, &theirs);
	if (why != NULL || !by_exit)
		kill(pid, SIGKILL);
	else if (write(go[1], "x", 1) != 1)
		why = "pipe-write";
	waitpid(pid, NULL, 0);
	close(go[1]);
	return why != NULL ? why : torn_down(theirs, notify);
}
/* END_PARENT */

/* START_EXEC */
struct marked_message {
	mach_msg_header_t header;
	unsigned char mark[64];
};

static void *park_marked(void *message)
{
	struct marked_message *m = message;

	mach_msg(&m->header, MACH_SEND_MSG, sizeof *m, 0, MACH_PORT_NULL, MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	return NULL;
}

/* the old image: parks a send whose buffer lies where the new image has stack it has not used, then calls exec */
static void old_image(const char *path)
{
	char here, at[32];
	char *arguments[] = { (char *)path, "after-exec", at, NULL };
	struct marked_message *m = (void *)(((uintptr_t)&here - FAR_DOWN) & ~(uintptr_t)0xfff);
	mach_port_t port = new_port();
	mach_msg_header_t filler;
	pthread_t thread;
	int i;

	for (i = 0; i < 64; i++) {
		memset(&filler, 0, sizeof filler);
		filler.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
		filler.msgh_remote_port = port;
		filler.msgh_size = sizeof filler;
		if (mach_msg(&filler, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof filler, 0, MACH_PORT_NULL, 0,
				MACH_PORT_NULL) != MACH_MSG_SUCCESS)
			break;
	}
	must("fill the queue", i == 64);
	memset(m, 0, sizeof *m);
	m->header.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	m->header.msgh_remote_port = port;
	m->header.msgh_size = sizeof *m;
	memset(m->mark, MARK, sizeof m->mark);
	must("pthread_create", pthread_create(&thread, NULL, park_marked, m));
	usleep(SETTLE_US);
	snprintf(at, sizeof at, "%lx", (unsigned long)(uintptr_t)m);
	execv(path, arguments);
	must("execv", errno);
}

/* the new image: 0 when the memory the old image sent from is as a new image has it */
static int new_image(const char *at)
{
	const struct marked_message *m = (const void *)(uintptr_t)strtoul(at, NULL, 16);
	size_t i;

	usleep(SETTLE_US);
	for (i = 0; i < sizeof m->mark; i++) {
		if (m->mark[i] != 0)
			return 3;
	}
	return 0;
}

static const char *run_exec(void)
{
	char path[1024];
	uint32_t size = sizeof path;
	int status = 0;
	pid_t pid;

	if (_NSGetExecutablePath(path, &size) != 0)
		return "no-path";
	pid = fork();
	if (pid == 0)
		old_image(path);
	if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
		return "child-died";
	if (WEXITSTATUS(status) == 3)
		return "old-thread-wrote-into-the-new-image";
	return WEXITSTATUS(status) == 0 ? NULL : "setup";
}
/* END_EXEC */

/* START_CALLER: the killed process was in the middle of calls into another task.
 * Waits and questions go through poll() and pipes here: they need no server, so a server that hangs is reported. */
static void other_task(void)
{
	mach_port_t up = MACH_PORT_NULL;

	must("task_get_special_port", task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &up));
	must("send task", send_message(up, ID_READY, mach_task_self(), MACH_MSG_TYPE_COPY_SEND));
	for (;;)
		pause();
}

/* 'o': calls of its own; 'f': calls into the other task */
static int answered(char what, mach_port_t other)
{
	union any_message m;
	vm_address_t address = 0;
	vm_offset_t copy = 0;
	mach_msg_type_number_t got = 0;
	char data[4096];
	mach_port_t port;
	int same;

	if (what == 'o') {
		port = new_port();
		return send_message(port, ID_HOLD, MACH_PORT_NULL, 0) == KERN_SUCCESS &&
			receive_message(port, &m, WAIT_MS) == KERN_SUCCESS;
	}
	memset(data, 9, sizeof data);
	if (vm_allocate(other, &address, sizeof data, VM_FLAGS_ANYWHERE) != KERN_SUCCESS ||
			vm_write(other, address, (vm_offset_t)data, sizeof data) != KERN_SUCCESS ||
			vm_read(other, address, sizeof data, &copy, &got) != KERN_SUCCESS)
		return 0;
	same = got == sizeof data && memcmp((void *)copy, data, sizeof data) == 0;
	vm_deallocate(mach_task_self(), copy, got);
	return vm_deallocate(other, address, sizeof data) == KERN_SUCCESS && same;
}

/* the third process: does what it is told and says how it went */
static void witness(int questions, int answers)
{
	mach_port_t other = MACH_PORT_NULL;
	char what, how;
	int i;

	must("task_get_special_port", task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &other));
	for (;;) {
		ssize_t n = read(questions, &what, 1);

		if (n < 0 && errno == EINTR)
			continue;
		if (n != 1)
			break;
		how = 'k';
		for (i = 0; i < 5; i++) {
			if (!answered(what, other))
				how = 'e';
			poll(NULL, 0, 100);
		}
		if (write(answers, &how, 1) != 1)
			break;
	}
	_exit(0);
}

/* 1 - done, 0 - the calls failed, -1 - no answer within ANSWER_MS */
static int question(int questions, int answers, char what)
{
	struct pollfd answer = { answers, POLLIN, 0 };
	char how = 0;
	int ready;

	if (write(questions, &what, 1) != 1)
		return 0;
	while ((ready = poll(&answer, 1, ANSWER_MS)) < 0 && errno == EINTR)
		;
	if (ready != 1 || read(answers, &how, 1) != 1)
		return -1;
	return how == 'k';
}

/* the server answers the third process at all */
static const char *server_answers(int questions, int answers)
{
	int how = question(questions, answers, 'o');

	return how == 1 ? NULL : how == 0 ? "own-calls-failed" : "server-stuck";
}

/* and the other task is still reachable through it */
static const char *other_answers(int questions, int answers)
{
	int how = question(questions, answers, 'f');

	return how == 1 ? NULL : how == 0 ? "calls-into-the-other-task-failed" : "other-task-unreachable";
}

/* stop_signal: 0 - the other task runs; SIGCONT or SIGKILL - it is stopped, and that is how the stop ends */
static const char *run_caller(int stop_signal)
{
	mach_port_t up, mine, notify, task, theirs = MACH_PORT_NULL;
	union any_message m;
	const char *why;
	int go[2], questions[2], answers[2];
	pid_t other, third, caller;

	up = new_port();
	mine = new_right(MACH_PORT_RIGHT_RECEIVE);
	notify = new_right(MACH_PORT_RIGHT_RECEIVE);
	if (pipe(go) != 0 || pipe(questions) != 0 || pipe(answers) != 0)
		return "pipe";
	other = fork_with(up);
	if (other == 0)
		other_task();
	if (other < 0 || receive_message(up, &m, SETUP_MS) != KERN_SUCCESS || m.header.msgh_id != ID_READY)
		return "other-not-ready";
	task = m.with_port.port.name;
	third = fork_with(task);
	if (third == 0) {
		close(questions[1]);
		witness(questions[0], answers[1]);
	}
	caller = fork_with(up);
	if (caller == 0) {
		close(go[1]);
		child(0, 0, 1, go[0]);
	}
	close(go[0]);
	close(questions[0]);
	close(answers[1]);
	if (third < 0 || caller < 0) {
		why = "fork";
	} else {
		if (stop_signal != 0)
			kill(other, SIGSTOP);
		why = set_up(up, mine, notify, task, &theirs);
		kill(caller, SIGKILL);
		/* the server hears of the death on its own time */
		poll(NULL, 0, 500);
		if (why == NULL)
			why = server_answers(questions[1], answers[0]);
		if (why == NULL && stop_signal == 0)
			why = other_answers(questions[1], answers[0]);
		if (why == NULL && stop_signal != 0)
			kill(other, stop_signal);
		if (why == NULL)
			why = torn_down(theirs, notify);
		if (why == NULL && stop_signal == SIGCONT)
			why = other_answers(questions[1], answers[0]);
	}
	kill(other, SIGKILL);
	if (third > 0)
		kill(third, SIGKILL); /* it may be stuck in a call */
	close(go[1]);
	close(questions[1]);
	close(answers[0]);
	if (why != NULL && strcmp(why, "server-stuck") == 0)
		return why; /* waitpid() may not return */
	waitpid(caller, NULL, 0);
	waitpid(third, NULL, 0);
	waitpid(other, NULL, 0);
	return why;
}
/* END_CALLER */

static char failed[1024];
static int cases, passed;

static void report(const char *name, const char *why)
{
	cases++;
	printf("PROBE case %s %s %s\n", name, why ? "FAIL" : "ok", why ? why : "");
	fflush(stdout);
	if (why == NULL) {
		passed++;
		return;
	}
	snprintf(failed + strlen(failed), sizeof failed - strlen(failed), " %s:%s", name, why);
}

static int verdict(void)
{
	if (failed[0])
		printf("PROBE-FAIL dead-task-ports%s\n", failed);
	else
		printf("PROBE-OK dead-task-ports %d/%d cases\n", passed, cases);
	return failed[0] != 0;
}

int main(int argc, char **argv)
{
	static const struct {
		const char *name;
		int stop_signal;
	} callers[] = { { "caller", 0 }, { "caller-of-stopped", SIGCONT }, { "caller-of-stopped-killed", SIGKILL } };
	const char *why;
	int k;

	if (argc == 3 && strcmp(argv[1], "after-exec") == 0)
		return new_image(argv[2]);
	setvbuf(stdout, NULL, _IOLBF, 0);
	alarm(120);
	report("none", run_case(0, 0, 0));
	for (k = 0; k < KINDS; k++)
		report(kinds[k].name, run_case(1 << k, 1, 0));
	report("all", run_case(ALL_KINDS, 2, 0));
	report("exit", run_case(ALL_KINDS, 2, 1));
	report("exec", run_exec());
	for (k = 0; k < (int)(sizeof callers / sizeof callers[0]); k++) {
		why = run_caller(callers[k].stop_signal);
		report(callers[k].name, why);
		if (why != NULL && strcmp(why, "server-stuck") == 0)
			_exit(verdict());
	}
	return verdict();
}
