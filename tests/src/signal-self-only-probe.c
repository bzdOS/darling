/* signal-self-only-probe.c - the default action of a signal is taken by the process it was for, and by it alone.
 *
 * START_AI_HEADER
 * MODULE: tests/src/signal-self-only-probe.c
 * PURPOSE: a signal whose default action ends or stops a process must end or stop that process, not its process group,
 *   and its parent must be told which signal it was. Every case runs in a process group of its own, which the probe
 *   itself is not in: a supervisor, which counts the signals it gets, a bystander, which does the same and answers when
 *   asked, and a victim, whose dispositions were never touched.
 *   int3, int3 on a second thread, raise(SIGTRAP), SIGTERM, abort(), a write through a null pointer,
 *   abort_with_payload(): the victim ends with that signal (WIFSIGNALED, not an exit status), the two others get nothing
 *   and live on.
 *   raise(SIGTSTP), raise(SIGSTOP), kill(SIGSTOP) from the supervisor: the victim alone stops and the bystander
 *   answers meanwhile; continued, it exits 0.
 *   SIGWINCH, SIGIO, SIGTTIN: the signal takes its default action, which the victim outlives (ignored; SIGTTIN stops
 *   it, to be continued, and its parent may be told SIGSTOP or SIGTTIN), then a handler is installed and the signal is
 *   raised again: the handler is called and the victim exits 0. It exits 23 if the handler was never called.
 *   A SIGSEGV, SIGBUS or SIGABRT handler which puts SIG_DFL back and returns, the SIGSEGV one also while a SIGUSR1
 *   handler is running: the victim ends with that signal.
 *   SIGTERM blocked, raised and then let through by sigsuspend(): its default action ends the victim.
 *   A SIGCONT handler is called, on raise(SIGCONT) and after the victim was stopped and continued.
 *   A handler which returns lets the victim go on: after raise() of SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE, SIGTRAP
 *   and SIGSYS, twice each, and after one reset to SIG_DFL and installed again. After a fault the instruction runs
 *   again when the handler mended its cause (a write to a PROT_NONE page), and the victim goes on from where the
 *   handler put its instruction pointer (a null write, ud2). It exits 0; 23: a handler was not called, 24: it was
 *   told of the wrong address. abort() with a handler which returns ends the victim with SIGABRT.
 *   The stderr of a group goes to the guest file /tmp/signal-self-only.err: crash dumps of the victims belong there,
 *   not in the log of the run, where the launcher would take them for the death of the probe.
 * INTERFACE: no arguments. One line per case, then one verdict line, exit 0 or 3:
 *   PROBE-OK signal-self-only: all cases
 *   PROBE-FAIL signal-self-only: <n> of <m> cases: <case>: <what happened>; ...
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/ucontext.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "signal-self-only"
#define ERR_FILE "/tmp/signal-self-only.err"
#define VICTIM_MS 8000
#define ANSWER_MS 4000
#define CASE_MS 20000

extern void abort_with_payload(unsigned int reason_namespace, unsigned long long reason_code, void* payload,
	unsigned int payload_size, const char* reason_string, unsigned long long reason_flags);

/* what a victim exits with when the signal did not do what it should have */
enum { SURVIVED = 20, NOT_SENT = 21, NO_THREAD = 22, NOT_HANDLED = 23, BAD_FAULT = 24, BAD_FAULT_STATE = 25 };

static void say(const char* format, ...) __attribute__((format(printf, 1, 2)));

/* one write per line: children share the descriptor, and the launcher reads the log while it grows */
static void say(const char* format, ...) {
	char line[1400];
	va_list arguments;
	int n;

	va_start(arguments, format);
	n = vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (n >= (int)sizeof(line)) {
		n = (int)sizeof(line) - 1;
		line[n - 1] = '\n';
	}
	(void)!write(STDOUT_FILENO, line, (size_t)n);
}

static void nap(int ms) {
	struct timeval wait = { ms / 1000, (ms % 1000) * 1000 };
	select(0, NULL, NULL, NULL, &wait);
}

/* START_VICTIM_ACTIONS */
static void int3(void) {
	__asm__ volatile("int3");
}

static void* int3_thread(void* argument) {
	(void)argument;
	int3();
	return NULL;
}

static void v_int3(void) {
	int3();
}

static void v_int3_thread(void) {
	pthread_t thread;

	if (pthread_create(&thread, NULL, int3_thread, NULL) != 0) {
		_exit(NO_THREAD);
	}
	pthread_join(thread, NULL);
}

static void v_raise_trap(void) {
	if (raise(SIGTRAP) != 0) {
		_exit(NOT_SENT);
	}
}

static void v_term(void) {
	if (kill(getpid(), SIGTERM) != 0) {
		_exit(NOT_SENT);
	}
}

static void v_abort(void) {
	abort();
}

static void v_segv(void) {
	static char* volatile nowhere;

	*(volatile char*)nowhere = 1;
}

static void v_payload(void) {
	abort_with_payload(0, 0, NULL, 0, NAME " probe", 0);
}

static void v_stopped_by(int number) {
	if (raise(number) != 0) {
		_exit(NOT_SENT);
	}
	nap(500);
	_exit(0);
}

static void v_tstp(void) {
	v_stopped_by(SIGTSTP);
}

static void v_stop(void) {
	v_stopped_by(SIGSTOP);
}

/* waits to be stopped from outside; the stop or the continue may cut the wait short */
static void v_kill_stop(void) {
	nap(3000);
	_exit(0);
}

static volatile sig_atomic_t handled;

static void note_handled(int number) {
	handled = number;
}

static void exit_when_handled(int number) {
	int i;

	for (i = 0; i < 100 && handled != number; ++i) {
		nap(10);
	}
	_exit(handled == number ? 0 : NOT_HANDLED);
}

/* the default action first, then a handler for the same signal, which must be called */
static void v_default_then_handled(int number) {
	if (signal(number, SIG_DFL) == SIG_ERR || raise(number) != 0) {
		_exit(NOT_SENT);
	}
	nap(200);
	if (signal(number, note_handled) == SIG_ERR || raise(number) != 0) {
		_exit(NOT_SENT);
	}
	exit_when_handled(number);
}

static void v_winch(void) {
	v_default_then_handled(SIGWINCH);
}

static void v_sigio(void) {
	v_default_then_handled(SIGIO);
}

static void v_ttin(void) {
	v_default_then_handled(SIGTTIN);
}

static void handle(int number, void (*handler)(int)) {
	if (signal(number, handler) == SIG_ERR) {
		_exit(NOT_SENT);
	}
}

/* returning from it repeats a fault, and abort() raises again */
static void reset_to_default(int number) {
	signal(number, SIG_DFL);
}

/* a signal which was only sent is not repeated by the return: the handler raises it itself */
static void reset_and_raise(int number) {
	signal(number, SIG_DFL);
	raise(number);
}

static void v_segv_reset(void) {
	handle(SIGSEGV, reset_to_default);
	v_segv();
}

static void v_bus_reset(void) {
	handle(SIGBUS, reset_and_raise);
	if (raise(SIGBUS) != 0) {
		_exit(NOT_SENT);
	}
}

static void v_abort_reset(void) {
	handle(SIGABRT, reset_to_default);
	abort();
}

static void fault_in_handler(int number) {
	(void)number;
	v_segv();
}

static void v_nested_reset(void) {
	handle(SIGSEGV, reset_to_default);
	handle(SIGUSR1, fault_in_handler);
	if (raise(SIGUSR1) != 0) {
		_exit(NOT_SENT);
	}
}

/* the signal is pending when sigsuspend() lets it through, and blocked again in the mask the call restores */
static void v_sigsuspend(void) {
	sigset_t term, none;

	sigemptyset(&term);
	sigaddset(&term, SIGTERM);
	sigemptyset(&none);
	if (sigprocmask(SIG_BLOCK, &term, NULL) != 0 || raise(SIGTERM) != 0) {
		_exit(NOT_SENT);
	}
	sigsuspend(&none);
}

static void v_cont_handled(void) {
	handle(SIGCONT, note_handled);
	if (raise(SIGCONT) != 0) {
		_exit(NOT_SENT);
	}
	exit_when_handled(SIGCONT);
}

static void v_cont_after_stop(void) {
	handle(SIGCONT, note_handled);
	if (raise(SIGSTOP) != 0) {
		_exit(NOT_SENT);
	}
	exit_when_handled(SIGCONT);
}
static volatile sig_atomic_t calls;

static void count_call(int number) {
	handled = number;
	++calls;
}

static void raise_twice(int number) {
	calls = 0;
	handle(number, count_call);
	if (raise(number) != 0 || raise(number) != 0) {
		_exit(NOT_SENT);
	}
	nap(100);
	if (calls != 2) {
		_exit(NOT_HANDLED);
	}
}

static void v_raise_handled(void) {
	static const int sent[] = { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE, SIGTRAP, SIGSYS };
	size_t i;

	for (i = 0; i < sizeof(sent) / sizeof(sent[0]); ++i) {
		raise_twice(sent[i]);
	}
	_exit(0);
}

static void count_and_reset(int number) {
	count_call(number);
	signal(number, SIG_DFL);
}

/* a signal which was only sent is consumed by the handler, and a handler installed afterwards is called */
static void v_reset_rearmed(void) {
	int i;

	for (i = 0; i < 2; ++i) {
		handle(SIGSEGV, count_and_reset);
		if (raise(SIGSEGV) != 0) {
			_exit(NOT_SENT);
		}
		nap(100);
	}
	_exit(calls == 2 ? 0 : NOT_HANDLED);
}

static char* fault_page;
static size_t fault_page_size;
static int skip_bytes;

static void handle_fault(int number, void (*handler)(int, siginfo_t*, void*)) {
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	action.sa_sigaction = handler;
	action.sa_flags = SA_SIGINFO;
	sigemptyset(&action.sa_mask);
	if (sigaction(number, &action, NULL) != 0) {
		_exit(NOT_SENT);
	}
}

static void mend_page(int number, siginfo_t* info, void* context) {
	const ucontext_t* interrupted = context;

	count_call(number);
	if ((char*)info->si_addr < fault_page || (char*)info->si_addr >= fault_page + fault_page_size) {
		_exit(BAD_FAULT);
	}
	/* a page fault, on a write, at the address the siginfo names */
	if (interrupted->uc_mcontext->__es.__trapno != 14 || !(interrupted->uc_mcontext->__es.__err & 2)
			|| interrupted->uc_mcontext->__es.__faultvaddr != (uintptr_t)info->si_addr) {
		_exit(BAD_FAULT_STATE);
	}
	if (mprotect(fault_page, fault_page_size, PROT_READ | PROT_WRITE) != 0) {
		_exit(NOT_SENT);
	}
}

/* the same instruction faults twice, and each time the handler makes it pass */
static void v_fault_mend(void) {
	volatile char* cell;
	int i;

	fault_page_size = (size_t)getpagesize();
	fault_page = mmap(NULL, fault_page_size, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (fault_page == MAP_FAILED) {
		_exit(NOT_SENT);
	}
	handle_fault(SIGSEGV, mend_page);
	handle_fault(SIGBUS, mend_page);
	cell = fault_page + 16;
	for (i = 1; i <= 2; ++i) {
		*cell = (char)i;
		if (*cell != i || mprotect(fault_page, fault_page_size, PROT_NONE) != 0) {
			_exit(NOT_HANDLED);
		}
	}
	_exit(calls == 2 ? 0 : NOT_HANDLED);
}

static void skip_instruction(int number, siginfo_t* info, void* context) {
	(void)info;
	count_call(number);
	if (calls > 8) {
		_exit(BAD_FAULT); /* the new instruction pointer was not taken */
	}
	((ucontext_t*)context)->uc_mcontext->__ss.__rip += skip_bytes;
}

static void v_fault_skip(void) {
	handle_fault(SIGSEGV, skip_instruction);
	handle_fault(SIGBUS, skip_instruction);
	skip_bytes = 3; /* movb $1, (%rax) */
	__asm__ volatile("movb $1, (%%rax)" : : "a"((char*)NULL) : "memory");
	_exit(calls == 1 ? 0 : NOT_HANDLED);
}

static void v_ill_skip(void) {
	handle_fault(SIGILL, skip_instruction);
	skip_bytes = 2; /* ud2 */
	__asm__ volatile("ud2");
	__asm__ volatile("ud2");
	_exit(calls == 2 ? 0 : NOT_HANDLED);
}

static void v_abort_handled(void) {
	handle(SIGABRT, count_call);
	abort();
}
/* END_VICTIM_ACTIONS */

/* what the supervisor expects of a victim */
enum outcome { ENDS, STOPS, IS_STOPPED, EXITS };

static const struct dcase {
	const char* name;
	void (*act)(void);
	enum outcome outcome; /* STOPS: by itself, IS_STOPPED: by the supervisor; both are continued and exit 0 */
	int signal;           /* ENDS: the signal it ends with; STOPS: what the parent may be told besides SIGSTOP */
} cases[] = {
	{ "int3", v_int3, ENDS, SIGTRAP },
	{ "int3-thread", v_int3_thread, ENDS, SIGTRAP },
	{ "raise-trap", v_raise_trap, ENDS, SIGTRAP },
	{ "sigterm", v_term, ENDS, SIGTERM },
	{ "abort", v_abort, ENDS, SIGABRT },
	{ "segv", v_segv, ENDS, SIGSEGV },
	{ "abort-with-payload", v_payload, ENDS, SIGABRT },
	{ "tstp", v_tstp, STOPS, 0 },
	{ "stop", v_stop, STOPS, 0 },
	{ "kill-stop", v_kill_stop, IS_STOPPED, 0 },
	{ "winch", v_winch, EXITS, 0 },
	{ "sigio", v_sigio, EXITS, 0 },
	{ "ttin", v_ttin, STOPS, SIGTTIN },
	{ "segv-reset", v_segv_reset, ENDS, SIGSEGV },
	{ "bus-reset", v_bus_reset, ENDS, SIGBUS },
	{ "abort-reset", v_abort_reset, ENDS, SIGABRT },
	{ "nested-reset", v_nested_reset, ENDS, SIGSEGV },
	{ "sigsuspend", v_sigsuspend, ENDS, SIGTERM },
	{ "cont-handler", v_cont_handled, EXITS, 0 },
	{ "cont-after-stop", v_cont_after_stop, STOPS, 0 },
	{ "raise-handled", v_raise_handled, EXITS, 0 },
	{ "reset-rearmed", v_reset_rearmed, EXITS, 0 },
	{ "fault-mend", v_fault_mend, EXITS, 0 },
	{ "fault-skip", v_fault_skip, EXITS, 0 },
	{ "ill-skip", v_ill_skip, EXITS, 0 },
	{ "abort-handled", v_abort_handled, ENDS, SIGABRT },
};

/* START_GROUP_HELPERS */
static volatile sig_atomic_t got_count, got_last;

static void count_signal(int number) {
	got_last = number;
	++got_count;
}

static int count_signals(void) {
	static const int watched[] = { SIGTRAP, SIGTERM, SIGABRT, SIGSEGV, SIGBUS };
	struct sigaction action;
	size_t i;

	memset(&action, 0, sizeof(action));
	action.sa_handler = count_signal;
	sigemptyset(&action.sa_mask);
	for (i = 0; i < sizeof(watched) / sizeof(watched[0]); ++i) {
		if (sigaction(watched[i], &action, NULL) != 0) {
			return -1;
		}
	}
	return 0;
}

/* a child that ended or stopped within ms: 0 and its status, else -1 */
static int wait_state(pid_t child, int* status, int ms) {
	int passed;

	for (passed = 0; passed <= ms; passed += 20) {
		pid_t got = waitpid(child, status, WNOHANG | WUNTRACED);
		if (got == child) {
			return 0;
		}
		if (got < 0 && errno != EINTR) {
			return -1;
		}
		nap(20);
	}
	return -1;
}

static const char* describe(int status) {
	static char text[48];

	if (WIFSTOPPED(status)) {
		snprintf(text, sizeof(text), "stopped by signal %d", WSTOPSIG(status));
	} else if (WIFSIGNALED(status)) {
		snprintf(text, sizeof(text), "ended by signal %d", WTERMSIG(status));
	} else {
		snprintf(text, sizeof(text), "exited %d", WEXITSTATUS(status));
	}
	return text;
}

static int read_within(int fd, void* buffer, size_t size, int ms) {
	for (;;) {
		struct timeval wait = { ms / 1000, (ms % 1000) * 1000 };
		fd_set set;
		ssize_t n;
		int ready;

		FD_ZERO(&set);
		FD_SET(fd, &set);
		ready = select(fd + 1, &set, NULL, NULL, &wait);
		if (ready < 0 && errno == EINTR) {
			continue;
		}
		if (ready <= 0) {
			return -1;
		}
		n = read(fd, buffer, size);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		return n > 0 ? (int)n : -1;
	}
}

static void bystander(int ask, int answer) {
	for (;;) {
		char what;
		int count;
		ssize_t n = read(ask, &what, 1);

		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n != 1 || what == 'q') {
			_exit(0);
		}
		count = got_count;
		if (write(answer, &count, sizeof(count)) != sizeof(count)) {
			_exit(1);
		}
	}
}

/* the bystander's signal count, or -1 if it does not answer */
static int ask_bystander(int ask, int answer) {
	int count = -1;

	if (write(ask, "?", 1) != 1 || read_within(answer, &count, sizeof(count), ANSWER_MS) != sizeof(count)) {
		return -1;
	}
	return count;
}

static void add(char* problem, size_t size, const char* format, ...) __attribute__((format(printf, 3, 4)));

static void add(char* problem, size_t size, const char* format, ...) {
	size_t used = strlen(problem);
	va_list arguments;

	if (used != 0 && used + 2 < size) {
		strcpy(problem + used, ", ");
		used += 2;
	}
	va_start(arguments, format);
	vsnprintf(problem + used, size - used, format, arguments);
	va_end(arguments);
}
/* END_GROUP_HELPERS */

/* START_SUPERVISOR */
/* Contract: leads the process group of one case and writes "ok", or what went wrong, to report. */
static void supervise(const struct dcase* c, int report) {
	char problem[200] = "";
	int go[2], ask[2], answer[2], status = 0, count, errors;
	pid_t victim = -1, other = -1;

	if (setpgid(0, 0) != 0) {
		add(problem, sizeof(problem), "setpgid failed errno %d", errno);
		goto report_back;
	}
	errors = open(ERR_FILE, O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (errors < 0) {
		errors = open("/dev/null", O_WRONLY);
	}
	if (errors < 0 || dup2(errors, STDERR_FILENO) < 0 || pipe(go) != 0 || pipe(ask) != 0 || pipe(answer) != 0) {
		add(problem, sizeof(problem), "setup failed errno %d", errno);
		goto report_back;
	}
	close(errors);

	/* the victim is forked before any handler is installed, and acts only once the two others listen */
	victim = fork();
	if (victim == 0) {
		char byte;

		close(report);
		close(go[1]);
		close(ask[1]);
		close(answer[0]);
		if (read(go[0], &byte, 1) != 1) {
			_exit(1);
		}
		c->act();
		nap(2000);
		_exit(SURVIVED);
	}
	if (victim < 0 || count_signals() != 0) {
		add(problem, sizeof(problem), "setup failed errno %d", errno);
		goto report_back;
	}
	/* a write to a bystander which the defect has ended must not end the supervisor too */
	signal(SIGPIPE, SIG_IGN);
	other = fork();
	if (other == 0) {
		close(report);
		close(go[1]);
		close(ask[1]);
		close(answer[0]);
		bystander(ask[0], answer[1]);
	}
	close(go[0]);
	close(ask[0]);
	close(answer[1]);
	if (other < 0 || write(go[1], "g", 1) != 1) {
		add(problem, sizeof(problem), "setup failed errno %d", errno);
		goto report_back;
	}

	if (c->outcome == IS_STOPPED) {
		nap(200);
		if (kill(victim, SIGSTOP) != 0) {
			add(problem, sizeof(problem), "kill(SIGSTOP) failed errno %d", errno);
		}
	}

	if (wait_state(victim, &status, VICTIM_MS) != 0) {
		add(problem, sizeof(problem), "the victim neither ended nor stopped");
	} else if (c->outcome == ENDS) {
		if (!WIFSIGNALED(status) || WTERMSIG(status) != c->signal) {
			add(problem, sizeof(problem), "the victim %s, wanted signal %d", describe(status), c->signal);
		}
	} else if (c->outcome == EXITS) {
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			add(problem, sizeof(problem), "the victim %s, wanted exit 0", describe(status));
		}
	} else if (!WIFSTOPPED(status)
			|| (WSTOPSIG(status) != SIGSTOP && (c->signal == 0 || WSTOPSIG(status) != c->signal))) {
		add(problem, sizeof(problem), "the victim %s, wanted it stopped", describe(status));
	} else {
		if (ask_bystander(ask[1], answer[0]) < 0) {
			add(problem, sizeof(problem), "the bystander does not answer while the victim is stopped");
		}
		kill(victim, SIGCONT);
		if (wait_state(victim, &status, VICTIM_MS) != 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			add(problem, sizeof(problem), "continued, the victim %s", describe(status));
		}
	}

	nap(200);
	count = ask_bystander(ask[1], answer[0]);
	if (count < 0) {
		add(problem, sizeof(problem), "the bystander does not answer");
	} else if (count != 0) {
		add(problem, sizeof(problem), "the bystander got %d signal(s)", count);
	}
	if (got_count != 0) {
		add(problem, sizeof(problem), "the supervisor got %d signal(s), the last %d", (int)got_count, (int)got_last);
	}
	(void)!write(ask[1], "q", 1);
	if (wait_state(other, &status, ANSWER_MS) != 0) {
		add(problem, sizeof(problem), "the bystander did not finish");
	} else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		add(problem, sizeof(problem), "the bystander %s", describe(status));
	}

report_back:
	if (problem[0] == '\0') {
		strcpy(problem, "ok");
	}
	(void)!write(report, problem, strlen(problem) + 1);
	_exit(0);
}
/* END_SUPERVISOR */

/* START_RUN_CASE */
/* NULL if the case passed, else what happened. The caller is in no group a victim can signal. */
static const char* run_case(const struct dcase* c) {
	static char text[256];
	int report[2], status = 0, n, ended;
	pid_t leader;

	if (pipe(report) != 0) {
		return "no pipe";
	}
	leader = fork();
	if (leader == 0) {
		close(report[0]);
		supervise(c, report[1]);
	}
	close(report[1]);
	if (leader < 0) {
		close(report[0]);
		return "fork failed";
	}
	(void)setpgid(leader, leader); /* here too: the group exists before anything can be sent to it */

	ended = wait_state(leader, &status, CASE_MS) == 0;
	if (!ended) {
		snprintf(text, sizeof(text), "the supervisor did not finish");
	} else if (WIFSTOPPED(status)) {
		snprintf(text, sizeof(text), "the whole group was stopped");
		ended = 0;
	} else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		snprintf(text, sizeof(text), "the signal reached the group: the supervisor %s", describe(status));
	} else {
		n = read_within(report[0], text, sizeof(text) - 1, ANSWER_MS);
		text[n < 0 ? 0 : n] = '\0';
		if (n < 0) {
			snprintf(text, sizeof(text), "no report from the supervisor");
		}
	}
	/* what is left of the group, and only of it */
	if (leader > 1 && leader != getpgrp()) {
		kill(-leader, SIGKILL);
	}
	if (!ended) {
		waitpid(leader, &status, 0);
	}
	close(report[0]);
	return strcmp(text, "ok") == 0 ? NULL : text;
}
/* END_RUN_CASE */

/* which kill(2) calls the loader saw: the sender of a signal to a whole group is named there */
static void show_kill_audit(void) {
	char line[300];
	int shown = 0;
	FILE* errors = fopen(ERR_FILE, "r");

	if (errors == NULL) {
		return;
	}
	while (shown < 8 && fgets(line, sizeof(line), errors) != NULL) {
		if (strstr(line, "KILL-AUDIT") != NULL) {
			say(NAME ":   %s", line);
			++shown;
		}
	}
	fclose(errors);
}

int main(void) {
	const size_t total = sizeof(cases) / sizeof(cases[0]);
	char failed[1200] = "";
	size_t i, bad = 0;

	unlink(ERR_FILE);
	for (i = 0; i < total; ++i) {
		const char* problem = run_case(&cases[i]);

		say(NAME ": %s: %s\n", cases[i].name, problem == NULL ? "ok" : problem);
		if (problem != NULL) {
			size_t used = strlen(failed);

			++bad;
			snprintf(failed + used, sizeof(failed) - used, "%s%s: %s", used != 0 ? "; " : "", cases[i].name, problem);
		}
	}
	if (bad == 0) {
		unlink(ERR_FILE);
		say("PROBE-OK " NAME ": all cases\n");
		return 0;
	}
	show_kill_audit();
	say("PROBE-FAIL " NAME ": %zu of %zu cases: %s\n", bad, total, failed);
	return 3;
}
