/* guest-siginfo-probe.c - a guest handler and waitid are told what raised the signal, in macOS terms.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-siginfo-probe.c
 * PURPOSE: the description of a signal is translated twice (host to loader, loader to guest library) and each step keeps
 *   only the fields it knows about. Cases: SIGCHLD of a child that exited and of one that a signal killed, SIGSEGV on an
 *   unmapped page, SIGBUS past the end of a mapped file, integer division by zero, kill(2) to itself, waitid(2) of both
 *   children. Each fault handler removes the cause and returns, so the faulting instruction runs again. Then the flags
 *   of sigaction(): a handler with SA_NODEFER raises its own signal, a handler with SA_RESETHAND is gone after one
 *   delivery, for a signal which terminates by default and for SIGCHLD.
 * INTERFACE: env PROBE_CASE - run only the named case. Each case is announced on stderr and every wrong field is listed
 *   there; one verdict line, exit 0 or 3:
 *   PROBE-OK guest-siginfo-probe cases=<N>
 *   PROBE-FAIL guest-siginfo-probe case=<name> <field> is <value>, expected <value> (wrong fields: <N>)
 *   PROBE-FAIL guest-siginfo-probe case=<name> <what kept the case from finishing> (<detail>)
 * END_AI_HEADER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/ucontext.h>
#include <sys/wait.h>

#define NAME "guest-siginfo-probe"
#define PAGE 4096
#define BARRIER() __asm__ volatile("" : : : "memory")

static const char* current = "setup";
static char first_failure[200];
static int failures;

/* START_VERDICT */
static void expect(const char* what, long got, long want) {
	if (got == want) {
		return;
	}
	fprintf(stderr, "%s: %s is %ld, expected %ld\n", current, what, got, want);
	if (failures++ == 0) {
		snprintf(first_failure, sizeof(first_failure), "case=%s %s is %ld, expected %ld", current, what, got, want);
	}
}

/* a case that cannot go on: the verdict is written where the failure is seen */
static void fail_now(const char* what, long detail) {
	char line[240];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL " NAME " case=%s %s (%ld)\n", current, what, detail);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}
/* END_VERDICT */

/* START_CATCH */
static volatile sig_atomic_t caught;
static siginfo_t seen;
static uintptr_t seen_pc;
static void (*cure)(ucontext_t*);

static void on_signal(int signo, siginfo_t* info, void* context) {
	if (++caught > 3) {
		fail_now("the handler did not remove the cause of signal", signo);
	}
	seen = *info;
	seen_pc = (uintptr_t)((ucontext_t*)context)->uc_mcontext->__ss.__rip;
	if (cure != NULL) {
		cure((ucontext_t*)context);
	}
}

static void catch_signal(int signo, void (*fix)(ucontext_t*)) {
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	sigemptyset(&action.sa_mask);
	action.sa_sigaction = on_signal;
	action.sa_flags = SA_SIGINFO;
	caught = 0;
	cure = fix;
	memset(&seen, 0xAA, sizeof(seen));
	if (sigaction(signo, &action, NULL) != 0) {
		fail_now("sigaction", errno);
	}
}

static void wait_caught(void) {
	for (int i = 0; caught == 0; ++i) {
		if (i == 10000) {
			fail_now("no signal arrived", 0);
		}
		usleep(1000);
	}
}
/* END_CATCH */

/* START_CHILDREN */
static pid_t exiting_child(int code) {
	pid_t pid = fork();

	if (pid == 0) {
		_exit(code);
	}
	if (pid < 0) {
		fail_now("fork", errno);
	}
	return pid;
}

/* the child leaves the process group first: the emulated default action raises the signal in the whole group */
static pid_t killed_child(int signo) {
	int ready[2];
	char byte = 0;
	pid_t pid;

	signal(signo, SIG_DFL);
	if (pipe(ready) != 0) {
		fail_now("pipe", errno);
	}
	pid = fork();
	if (pid == 0) {
		if (setpgid(0, 0) != 0 || write(ready[1], &byte, 1) != 1) {
			_exit(99);
		}
		for (;;) {
			pause();
		}
	}
	if (pid < 0) {
		fail_now("fork", errno);
	}
	close(ready[1]);
	while (read(ready[0], &byte, 1) != 1) {
		if (errno != EINTR) {
			fail_now("the child did not start", errno);
		}
	}
	close(ready[0]);
	if (kill(pid, signo) != 0) {
		fail_now("kill", errno);
	}
	return pid;
}

static void reap(pid_t pid) {
	int status;

	while (waitpid(pid, &status, 0) != pid) {
		if (errno != EINTR) {
			fail_now("waitpid", errno);
		}
	}
}
/* END_CHILDREN */

/* START_CASE_CHLD */
static void expect_child(pid_t pid, int code, int status) {
	expect("si_signo", seen.si_signo, SIGCHLD);
	expect("si_code", seen.si_code, code);
	expect("si_status", seen.si_status, status);
	expect("si_pid", seen.si_pid, pid);
	expect("si_uid", (long)seen.si_uid, (long)getuid());
}

static void case_chld_exit(void) {
	catch_signal(SIGCHLD, NULL);
	pid_t pid = exiting_child(7);

	wait_caught();
	expect_child(pid, CLD_EXITED, 7);
	reap(pid);
}

static void case_chld_killed(void) {
	catch_signal(SIGCHLD, NULL);
	pid_t pid = killed_child(SIGUSR1);

	wait_caught();
	expect_child(pid, CLD_KILLED, SIGUSR1);
	reap(pid);
}
/* END_CASE_CHLD */

/* START_CASE_SEGV */
static char* hole;

static void fill_hole(ucontext_t* context) {
	(void)context;
	if (mmap(hole, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != hole) {
		fail_now("mmap in the handler", errno);
	}
}

static void case_segv(void) {
	hole = mmap(NULL, PAGE, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (hole == MAP_FAILED || munmap(hole, PAGE) != 0) {
		fail_now("mmap", errno);
	}
	catch_signal(SIGSEGV, fill_hole);
	char byte = *(volatile char*)(hole + 0x18);

	BARRIER();
	expect("the byte read", byte, 0);
	expect("si_signo", seen.si_signo, SIGSEGV);
	expect("si_code", seen.si_code, SEGV_MAPERR);
	expect("si_addr", (long)seen.si_addr, (long)(hole + 0x18));
}
/* END_CASE_SEGV */

/* START_CASE_BUS */
static int bus_file;

static void grow_file(ucontext_t* context) {
	(void)context;
	if (ftruncate(bus_file, PAGE) != 0) {
		fail_now("ftruncate in the handler", errno);
	}
}

static void case_bus(void) {
	char path[] = "/tmp/siginfo-probe.XXXXXX";

	bus_file = mkstemp(path);
	if (bus_file < 0) {
		fail_now("mkstemp", errno);
	}
	unlink(path);
	char* page = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, bus_file, 0);
	if (page == MAP_FAILED) {
		fail_now("mmap", errno);
	}
	catch_signal(SIGBUS, grow_file);
	char byte = *(volatile char*)(page + 0x28);

	BARRIER();
	expect("the byte read", byte, 0);
	expect("si_signo", seen.si_signo, SIGBUS);
	expect("si_code", seen.si_code, BUS_ADRERR);
	expect("si_addr", (long)seen.si_addr, (long)(page + 0x28));
	munmap(page, PAGE);
	close(bus_file);
}
/* END_CASE_BUS */

/* START_CASE_FPE */
static void divide_by_one(ucontext_t* context) {
	context->uc_mcontext->__ss.__rcx = 1;
}

static void case_fpe(void) {
	int quotient, rest, divisor = 0;

	catch_signal(SIGFPE, divide_by_one);
	__asm__ volatile("cltd\n\tidivl %%ecx" : "=a"(quotient), "=d"(rest), "+c"(divisor) : "a"(42) : "cc", "memory");
	expect("the quotient", quotient, 42);
	expect("si_signo", seen.si_signo, SIGFPE);
	expect("si_code", seen.si_code, FPE_INTDIV);
	expect("si_addr", (long)seen.si_addr, (long)seen_pc);
}
/* END_CASE_FPE */

/* START_CASE_KILL */
static void case_kill(void) {
	catch_signal(SIGUSR1, NULL);
	if (kill(getpid(), SIGUSR1) != 0) {
		fail_now("kill", errno);
	}
	wait_caught();
	expect("si_signo", seen.si_signo, SIGUSR1);
	/* the macOS kernel reports 0 for a signal that was sent */
	expect("si_code", seen.si_code, 0);
	expect("si_pid", seen.si_pid, getpid());
	expect("si_uid", (long)seen.si_uid, (long)getuid());
}
/* END_CASE_KILL */

/* START_CASE_WAITID */
static void expect_waited(pid_t pid, int code, int status) {
	siginfo_t info;

	memset(&info, 0xAA, sizeof(info));
	while (waitid(P_PID, (id_t)pid, &info, WEXITED) != 0) {
		if (errno != EINTR) {
			fail_now("waitid", errno);
		}
	}
	expect("si_signo", info.si_signo, SIGCHLD);
	expect("si_code", info.si_code, code);
	expect("si_status", info.si_status, status);
	expect("si_pid", info.si_pid, pid);
	expect("si_addr", (long)info.si_addr, 0);
	expect("si_value", (long)info.si_value.sival_ptr, 0);
	expect("si_band", info.si_band, 0);
}

static void case_waitid_exit(void) {
	signal(SIGCHLD, SIG_DFL);
	expect_waited(exiting_child(7), CLD_EXITED, 7);
}

static void case_waitid_killed(void) {
	signal(SIGCHLD, SIG_DFL);
	expect_waited(killed_child(SIGUSR1), CLD_KILLED, SIGUSR1);
}
/* END_CASE_WAITID */

/* START_CASE_FLAGS */
static volatile sig_atomic_t depth, deepest;

static void raise_once_more(int signo) {
	if (++depth > deepest) {
		deepest = depth;
	}
	if (++caught == 1) {
		raise(signo);
		for (int i = 0; i < 200 && caught == 1; ++i) {
			usleep(1000);
		}
	}
	--depth;
}

static void count_signal(int signo) {
	(void)signo;
	++caught;
}

static void install(int signo, void (*handler)(int), int flags) {
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	sigemptyset(&action.sa_mask);
	action.sa_handler = handler;
	action.sa_flags = flags;
	caught = 0;
	if (sigaction(signo, &action, NULL) != 0) {
		fail_now("sigaction", errno);
	}
}

static long handler_of(int signo) {
	struct sigaction now;

	if (sigaction(signo, NULL, &now) != 0) {
		fail_now("sigaction query", errno);
	}
	return (long)now.sa_handler;
}

static void case_nodefer(void) {
	install(SIGUSR2, raise_once_more, SA_NODEFER);
	raise(SIGUSR2);
	wait_caught();
	expect("deliveries", caught, 2);
	expect("handlers on the stack at once", deepest, 2);
}

static void case_resethand(void) {
	install(SIGUSR1, count_signal, SA_RESETHAND);
	raise(SIGUSR1);
	wait_caught();
	expect("the handler after its delivery", handler_of(SIGUSR1), (long)SIG_DFL);
}

/* XNU reports SIG_DFL after the reset, for a signal which is ignored by default too; the second child must not run
 * anything */
static void case_resethand_chld(void) {
	install(SIGCHLD, count_signal, SA_RESETHAND);
	pid_t pid = exiting_child(0);

	wait_caught();
	expect("the handler after its delivery", handler_of(SIGCHLD), (long)SIG_DFL);
	reap(pid);
	reap(exiting_child(0));
	usleep(100000);
	expect("deliveries", caught, 1);
}
/* END_CASE_FLAGS */

static const struct {
	const char* name;
	void (*run)(void);
} cases[] = {
	{ "chld-exit", case_chld_exit },
	{ "chld-killed", case_chld_killed },
	{ "segv", case_segv },
	{ "bus", case_bus },
	{ "fpe", case_fpe },
	{ "kill", case_kill },
	{ "waitid-exit", case_waitid_exit },
	{ "waitid-killed", case_waitid_killed },
	{ "nodefer", case_nodefer },
	{ "resethand", case_resethand },
	{ "resethand-chld", case_resethand_chld },
};

int main(void) {
	const char* only = getenv("PROBE_CASE");
	int ran = 0;

	setvbuf(stdout, NULL, _IONBF, 0);
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		if (only != NULL && only[0] != '\0' && strcmp(only, cases[i].name) != 0) {
			continue;
		}
		current = cases[i].name;
		fprintf(stderr, "case %s\n", current);
		cases[i].run();
		++ran;
	}
	if (ran == 0) {
		printf("PROBE-FAIL " NAME " no such case\n");
		return 3;
	}
	if (failures != 0) {
		printf("PROBE-FAIL " NAME " %s (wrong fields: %d)\n", first_failure, failures);
		return 3;
	}
	printf("PROBE-OK " NAME " cases=%d\n", ran);
	return 0;
}
