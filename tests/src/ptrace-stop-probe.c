/* ptrace-stop-probe.c - a debugger stops the process it attaches to, and is told of its signals.
 *
 * START_AI_HEADER
 * MODULE: tests/src/ptrace-stop-probe.c
 * PURPOSE: what lldb does to attach: an exception port for EXC_SOFTWARE on the task of the target, then
 *   ptrace(PT_ATTACHEXC). The target, which loops, must come in with EXC_SOFT_SIGNAL SIGSTOP and stand still until
 *   the exception is answered, then run on. A signal the target ignores is reported too (XNU: P_LTRACED). A second
 *   attach is refused, and attaching to a process which is not there fails with ESRCH. PT_DETACH ends all of it: it
 *   fails with EPERM on a process which is not traced and with EBUSY for one who is not the tracer; after it the
 *   signals are no longer reported, and the same debugger or another one can attach. A debugger which exits without
 *   detaching takes its target with it: SIGKILL (XNU: proc_exit).
 * INTERFACE: no arguments. One line per case, then one verdict line, exit 0 or 3:
 *   PROBE-OK ptrace-stop: all cases
 *   PROBE-FAIL ptrace-stop: <n> of <m> cases: <case>: <what happened>; ...
 * END_AI_HEADER
 */
#include <errno.h>
#include <mach/mach.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h> /* caddr_t, before sys/ptrace.h */
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "ptrace-stop"
#define WAIT_MS 8000
/* long enough for a report which must not come */
#define QUIET_MS 500
/* mach_exc.defs: mach_exception_raise, and the id of a reply is that of its request plus 100 */
#define EXC_RAISE_ID 2405

#pragma pack(push, 4)
struct raise_request {
	mach_msg_header_t head;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t thread;
	mach_msg_port_descriptor_t task;
	NDR_record_t ndr;
	exception_type_t exception;
	mach_msg_type_number_t code_count;
	int64_t code[2];
};
struct raise_reply {
	mach_msg_header_t head;
	NDR_record_t ndr;
	kern_return_t result;
};
#pragma pack(pop)

union received {
	struct raise_request request;
	char room[1024];
};

struct shared {
	volatile unsigned long turns;
	volatile int ignoring;
	/* what went wrong in a debugger which is a process of its own */
	char why[160];
};

static char failures[1200];
static int failed;
static int total;

static void report(const char* name, const char* what) {
	total++;
	if (what == NULL) {
		printf("%s: ok\n", name);
		return;
	}
	const size_t used = strlen(failures);
	printf("%s: %s\n", name, what);
	snprintf(failures + used, sizeof(failures) - used, "%s%s: %s", used ? "; " : "", name, what);
	failed++;
}

static void nap(int ms) {
	struct timeval wait = { ms / 1000, (ms % 1000) * 1000 };
	select(0, NULL, NULL, NULL, &wait);
}

static int runs(const struct shared* shared) {
	const unsigned long before = shared->turns;

	for (int ms = 0; ms < WAIT_MS; ms += 10) {
		nap(10);
		if (shared->turns != before)
			return 1;
	}
	return 0;
}

/* receives the next exception and says whether it is EXC_SOFT_SIGNAL of signum; the caller answers it */
static const char* receive(mach_port_t port, union received* message, int signum) {
	static char what[160];

	memset(message, 0, sizeof(*message));
	const kern_return_t kr = mach_msg(&message->request.head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
		sizeof(*message), port, WAIT_MS, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS) {
		snprintf(what, sizeof(what), "no exception in %d ms (mach_msg 0x%x)", WAIT_MS, kr);
		return what;
	}
	if (message->request.head.msgh_id != EXC_RAISE_ID || message->request.exception != EXC_SOFTWARE
			|| message->request.code_count != 2 || message->request.code[0] != EXC_SOFT_SIGNAL
			|| message->request.code[1] != signum) {
		snprintf(what, sizeof(what), "message %d, exception %d, codes %lld %lld", message->request.head.msgh_id,
			message->request.exception, (long long)message->request.code[0], (long long)message->request.code[1]);
		return what;
	}
	return NULL;
}

static const char* drop_signal(pid_t child, const union received* message) {
	static char what[96];

	if (ptrace(PT_THUPDATE, child, (caddr_t)(uintptr_t)message->request.thread.name, 0) != 0) {
		snprintf(what, sizeof(what), "PT_THUPDATE: %s", strerror(errno));
		return what;
	}
	return NULL;
}

static const char* let_go(const union received* message) {
	static char what[96];
	struct raise_reply reply;

	memset(&reply, 0, sizeof(reply));
	reply.head.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(message->request.head.msgh_bits), 0);
	reply.head.msgh_size = sizeof(reply);
	reply.head.msgh_remote_port = message->request.head.msgh_remote_port;
	reply.head.msgh_id = message->request.head.msgh_id + 100;
	reply.ndr = NDR_record;
	reply.result = KERN_SUCCESS;
	const kern_return_t kr = mach_msg(&reply.head, MACH_SEND_MSG, sizeof(reply), 0, MACH_PORT_NULL,
		MACH_MSG_TIMEOUT_NONE, MACH_PORT_NULL);
	if (kr != KERN_SUCCESS) {
		snprintf(what, sizeof(what), "reply: 0x%x", kr);
		return what;
	}
	return NULL;
}

/* drops the signal and lets the thread go, as a debugger which continues does */
static const char* answer(pid_t child, const union received* message) {
	const char* wrong = drop_signal(child, message);

	return wrong != NULL ? wrong : let_go(message);
}

/* a port which takes the EXC_SOFTWARE of the target */
static const char* watch(pid_t child, mach_port_t* port) {
	static char what[96];
	mach_port_t task = MACH_PORT_NULL;

	kern_return_t kr = task_for_pid(mach_task_self(), child, &task);
	if (kr == KERN_SUCCESS)
		kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, port);
	if (kr == KERN_SUCCESS)
		kr = mach_port_insert_right(mach_task_self(), *port, *port, MACH_MSG_TYPE_MAKE_SEND);
	if (kr == KERN_SUCCESS)
		kr = task_set_exception_ports(task, EXC_MASK_SOFTWARE, *port,
			EXCEPTION_DEFAULT | MACH_EXCEPTION_CODES, THREAD_STATE_NONE);
	if (kr != KERN_SUCCESS) {
		snprintf(what, sizeof(what), "exception port: 0x%x", kr);
		return what;
	}
	return NULL;
}

/* PT_ATTACHEXC, the stop it brings, and the target running on after the answer */
static const char* attach(const struct shared* shared, pid_t child, mach_port_t port) {
	static char what[96];
	union received message;

	if (ptrace(PT_ATTACHEXC, child, NULL, 0) != 0) {
		snprintf(what, sizeof(what), "PT_ATTACHEXC: %s", strerror(errno));
		return what;
	}
	const char* wrong = receive(port, &message, SIGSTOP);
	if (wrong == NULL)
		wrong = answer(child, &message);
	if (wrong == NULL && !runs(shared))
		wrong = "the target does not run on";
	return wrong;
}

/* XNU detaches a stopped process only, so PT_DETACH comes while a signal is being reported */
static const char* detach(const struct shared* shared, pid_t child, mach_port_t port) {
	static char what[96];
	union received message;
	const char* wrong;

	if (kill(child, SIGUSR1) != 0)
		return "kill failed";
	wrong = receive(port, &message, SIGUSR1);
	if (wrong != NULL)
		return wrong;
	wrong = drop_signal(child, &message);
	if (wrong == NULL && ptrace(PT_DETACH, child, NULL, 0) != 0) {
		snprintf(what, sizeof(what), "PT_DETACH: %s", strerror(errno));
		wrong = what;
	}
	const char* unanswered = let_go(&message);
	if (wrong == NULL)
		wrong = unanswered;
	if (wrong == NULL && !runs(shared))
		wrong = "the target does not run on";
	return wrong;
}

static const char* quiet(mach_port_t port) {
	static char what[96];
	union received message;

	memset(&message, 0, sizeof(message));
	const kern_return_t kr = mach_msg(&message.request.head, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0,
		sizeof(message), port, QUIET_MS, MACH_PORT_NULL);
	if (kr == MACH_RCV_TIMED_OUT)
		return NULL;
	snprintf(what, sizeof(what), "a report all the same (mach_msg 0x%x, message %d)", kr,
		message.request.head.msgh_id);
	return what;
}

/* a target which ignores SIGUSR1 and counts its turns, running when this returns; -1: none */
static pid_t start_target(struct shared* shared) {
	shared->ignoring = 0;
	const pid_t child = fork();
	if (child == 0) {
		signal(SIGUSR1, SIG_IGN);
		shared->ignoring = 1;
		for (;;) {
			shared->turns++;
			nap(1);
		}
	}
	if (child < 0 || !runs(shared))
		return -1;
	for (int ms = 0; ms < WAIT_MS && !shared->ignoring; ms += 10)
		nap(10);
	return child;
}

/* the status of a child which ends within ms, or 0 and the child is left alone */
static int ended(pid_t child, int ms, int* status) {
	for (int waited = 0; waited < ms; waited += 10) {
		if (waitpid(child, status, WNOHANG) == child)
			return 1;
		nap(10);
	}
	return 0;
}

static void end_child(pid_t child) {
	int status = 0;

	kill(child, SIGKILL);
	while (waitpid(child, &status, 0) < 0 && errno == EINTR)
		;
}

/* a debugger in a process of its own: it attaches, then detaches or just exits */
static const char* other_debugger(struct shared* shared, pid_t child, int detaches) {
	static char what[224];
	int status = 0;

	shared->why[0] = '\0';
	const pid_t debugger = fork();
	if (debugger == 0) {
		mach_port_t port = MACH_PORT_NULL;
		const char* wrong = watch(child, &port);

		if (wrong == NULL)
			wrong = attach(shared, child, port);
		if (wrong == NULL && detaches)
			wrong = detach(shared, child, port);
		if (wrong != NULL)
			snprintf(shared->why, sizeof(shared->why), "%s", wrong);
		_exit(wrong == NULL ? 0 : 1);
	}
	if (debugger < 0)
		return "fork failed";
	if (!ended(debugger, 4 * WAIT_MS, &status)) {
		end_child(debugger);
		return "the debugger does not finish";
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		snprintf(what, sizeof(what), "debugger status 0x%x: %s", status, shared->why);
		return what;
	}
	return NULL;
}

/* START_ATTACH_MISSING */
static void attach_missing(void) {
	int status = 0;
	char what[96];
	const pid_t gone = fork();

	if (gone == 0)
		_exit(0);
	while (waitpid(gone, &status, 0) < 0 && errno == EINTR)
		;
	errno = 0;
	const int result = ptrace(PT_ATTACHEXC, gone, NULL, 0);
	const int error = errno;
	if (result == -1 && error == ESRCH) {
		report("attach-missing", NULL);
		return;
	}
	snprintf(what, sizeof(what), "returned %d, errno %d", result, error);
	report("attach-missing", what);
}
/* END_ATTACH_MISSING */

/* START_DETACH */
/* the debugger is attached to the child and the child runs */
static void detach_and_attach_again(struct shared* shared, pid_t child, mach_port_t port) {
	char what[96];
	const char* wrong;
	int status = 0;

	wrong = detach(shared, child, port);
	report("detach", wrong);
	if (wrong != NULL)
		return;

	wrong = kill(child, SIGUSR1) != 0 ? "kill failed" : quiet(port);
	if (wrong == NULL && !runs(shared))
		wrong = "the target does not run on";
	report("detached-signal-not-reported", wrong);

	errno = 0;
	int result = ptrace(PT_DETACH, child, NULL, 0);
	int error = errno;
	wrong = NULL;
	if (result != -1 || error != EPERM) {
		snprintf(what, sizeof(what), "returned %d, errno %d", result, error);
		wrong = what;
	}
	report("detach-untraced", wrong);

	wrong = attach(shared, child, port);
	report("attach-again", wrong);
	if (wrong != NULL)
		return;

	const pid_t other = fork();
	if (other == 0) {
		errno = 0;
		_exit(ptrace(PT_DETACH, child, NULL, 0) == -1 ? errno : 0);
	}
	wrong = NULL;
	if (other < 0 || !ended(other, WAIT_MS, &status)) {
		wrong = "the other process does not finish";
		if (other > 0)
			end_child(other);
	} else if (!WIFEXITED(status) || WEXITSTATUS(status) != EBUSY) {
		snprintf(what, sizeof(what), "PT_DETACH of a process which is not the tracer: status 0x%x", status);
		wrong = what;
	}
	report("detach-by-another", wrong);

	/* the tracer is still the tracer: it is told of the signal at which it detaches */
	wrong = detach(shared, child, port);
	report("detach-again", wrong);
	if (wrong != NULL)
		return;

	report("another-debugger", other_debugger(shared, child, 1));
}
/* END_DETACH */

/* START_DEBUGGER_EXITS */
static void debugger_exits(struct shared* shared) {
	char what[96];
	const char* wrong;
	int status = 0;

	const pid_t child = start_target(shared);
	if (child < 0) {
		report("debugger-exit-kills", "no child to attach to");
		return;
	}
	wrong = other_debugger(shared, child, 0);
	const int gone = wrong == NULL && ended(child, WAIT_MS, &status);
	if (wrong == NULL && !gone) {
		wrong = "the target outlives its debugger";
	} else if (gone && (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL)) {
		snprintf(what, sizeof(what), "the target ends with status 0x%x", status);
		wrong = what;
	}
	if (!gone)
		end_child(child);
	report("debugger-exit-kills", wrong);
}
/* END_DEBUGGER_EXITS */

/* START_ATTACH_STOPS */
static void attach_stops(struct shared* shared) {
	union received message;
	mach_port_t port = MACH_PORT_NULL;
	char what[96];
	const char* wrong = NULL;

	const pid_t child = start_target(shared);
	if (child < 0) {
		report("attach-stops", "no child to attach to");
		return;
	}

	wrong = watch(child, &port);
	if (wrong != NULL) {
		/* nothing to attach to */
	} else if (ptrace(PT_ATTACHEXC, child, NULL, 0) != 0) {
		snprintf(what, sizeof(what), "PT_ATTACHEXC: %s", strerror(errno));
		wrong = what;
	} else {
		wrong = receive(port, &message, SIGSTOP);
		/* a process has one tracer: the second attach is refused and sends no stop */
		report("attach-twice", ptrace(PT_ATTACHEXC, child, NULL, 0) == -1 ? NULL : "the second attach succeeds");
	}
	if (wrong == NULL) {
		const unsigned long stopped_at = shared->turns;

		nap(300);
		if (shared->turns != stopped_at)
			wrong = "the target runs while its stop is not answered";
		const char* unanswered = answer(child, &message);
		if (wrong == NULL)
			wrong = unanswered;
		if (wrong == NULL && !runs(shared))
			wrong = "the target does not run on";
	}
	report("attach-stops", wrong);

	if (wrong == NULL) {
		if (kill(child, SIGUSR1) != 0)
			wrong = "kill failed";
		else
			wrong = receive(port, &message, SIGUSR1);
		if (wrong == NULL)
			wrong = answer(child, &message);
		if (wrong == NULL && !runs(shared))
			wrong = "the target does not run on";
		report("ignored-signal-reported", wrong);
	} else {
		report("ignored-signal-reported", "not attached");
	}
	if (wrong == NULL)
		detach_and_attach_again(shared, child, port);
	else
		report("detach", "not attached");

	end_child(child);
}
/* END_ATTACH_STOPS */

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	struct shared* shared = mmap(NULL, sizeof(*shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
	if (shared == MAP_FAILED) {
		printf("PROBE-FAIL " NAME ": mmap: %s\n", strerror(errno));
		return 3;
	}
	alarm(120);

	attach_missing();
	attach_stops(shared);
	debugger_exits(shared);

	if (failed == 0) {
		printf("PROBE-OK " NAME ": all cases\n");
		return 0;
	}
	printf("PROBE-FAIL " NAME ": %d of %d cases: %s\n", failed, total, failures);
	return 3;
}
