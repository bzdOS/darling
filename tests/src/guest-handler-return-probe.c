/* guest-handler-return-probe.c - a guest handler may leave by siglongjmp, and what it writes into its context holds.
 *
 * START_AI_HEADER
 * MODULE: tests/src/guest-handler-return-probe.c
 * PURPOSE: the loader takes every guest signal on a stack of its own and must be off it before the guest handler runs:
 *   a handler that leaves by siglongjmp never comes back, and what it changes in its context takes effect when the
 *   interrupted code is resumed. A second thread sends the signals, so they interrupt running guest code and system
 *   calls in progress. Cases: nested handlers on two stacks, vector registers across a handler, a blocked read resumed
 *   after one, fork inside a handler, many siglongjmp exits (from running code, from a blocked read, from a handler on
 *   the sigaltstack), a signal blocked by editing uc_sigmask. A signal a process sends itself and ignores changes
 *   nothing, for every number a fault or a trap has; with the default action SIGSEGV ends the process; a process which
 *   ignores SIGSEGV never gets past a fault (XNU runs the instruction again, another system may end the process).
 * INTERFACE: env PROBE_ITER (500) - exits per siglongjmp case; PROBE_CASE - run only the named case. Three cases run
 *   only when named: jmp-mask (siglongjmp restoring the signal mask) and plain-stack (a handler without SA_ONSTACK
 *   stays off the sigaltstack; in the other cases it is only counted and said on stderr when one did not), which check
 *   something other than the return from a handler, and sent-at-start (SIGABRT sent to a new image which ignores it,
 *   while it starts), which depends on timing. The stderr of the processes of the sent cases goes to the guest file
 *   /tmp/guest-handler-return.err. Each case is announced on stderr; one verdict line, exit 0 or 3:
 *   PROBE-OK guest-handler-return-probe iter=<N> cases=<N>
 *   PROBE-FAIL guest-handler-return-probe case=<name> <what is wrong> (<detail>) i=<iteration>
 * END_AI_HEADER
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <setjmp.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/ucontext.h>
#include <sys/wait.h>

#define NAME "guest-handler-return-probe"
#define ALT_SIZE (128 * 1024)
#define STALL_SECONDS 30
#define ROUNDS 100 /* of each case that does not count exits */
#define ERRORS_FILE "/tmp/guest-handler-return.err"

extern char** environ;

static const char* volatile current = "setup";
static volatile int iteration;
static volatile unsigned long progress;
static volatile unsigned long handled, strays;
static volatile sig_atomic_t armed;
static sigjmp_buf env;
static char alt_stack[ALT_SIZE];
static int iterations = 500;
static int fork_pipe[2];
static int pipe_fd[2];

/* the process may not survive what made it fail: the verdict is written where the failure is seen */
static void fail_now(const char* what, long detail) {
	char line[240];
	int n = snprintf(line, sizeof(line), "PROBE-FAIL " NAME " case=%s %s (%ld) i=%d\n", current, what, detail, iteration);
	write(STDOUT_FILENO, line, (size_t)n);
	_exit(3);
}

static void pause_cpu(void) {
	__asm__ volatile("pause");
}

static uint64_t ticks(void) {
	uint32_t low, high;
	__asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
	return (uint64_t)high << 32 | low;
}

/* a wait without a system call: the thread stays in guest code */
static void burn(uint64_t count) {
	uint64_t start = ticks();
	while (ticks() - start < count) {
		pause_cpu();
	}
}

static void next_iteration(int i) {
	iteration = i;
	++progress;
}

/* START_SENDER */
static pthread_t target;
static volatile int send_signal, send_feed = -1;
static volatile uint64_t send_after;
static volatile int* volatile send_gate;
static volatile unsigned long asked, send_until;

static void* sender(void* unused) {
	unsigned long done = 0, request;

	for (;;) {
		while ((request = __atomic_load_n(&asked, __ATOMIC_ACQUIRE)) == done) {
			pause_cpu();
		}
		while (send_gate != NULL && !*send_gate) {
			pause_cpu();
		}
		burn(send_after);
		int feed = send_feed;
		unsigned long until = send_until;
		int error = pthread_kill(target, send_signal);
		if (error != 0) {
			fail_now("pthread_kill", error);
		}
		if (feed >= 0) {
			unsigned char byte = (unsigned char)request;
			while (handled < until) {
				pause_cpu();
			}
			if (write(feed, &byte, 1) != 1) {
				fail_now("write to the pipe", errno);
			}
		}
		done = request;
	}
	return unused;
}

/* one signal to the calling thread, not sooner than `after` ticks from now */
static unsigned long ask(int signo, uint64_t after, int feed, volatile int* gate) {
	target = pthread_self();
	send_signal = signo;
	send_after = after;
	send_feed = feed;
	send_until = handled + 1;
	send_gate = gate;
	return __atomic_add_fetch(&asked, 1, __ATOMIC_RELEASE);
}
/* END_SENDER */

static void* stall_guard(void* unused) {
	unsigned long last = 0;
	int still = 0;

	for (;;) {
		sleep(1);
		if (progress != last) {
			last = progress;
			still = 0;
		} else if (++still >= STALL_SECONDS) {
			char line[200];
			int n = snprintf(line, sizeof(line), "PROBE-FAIL timeout " NAME " case=%s no progress for %d s, i=%d\n", current, still, iteration);
			write(STDOUT_FILENO, line, (size_t)n);
			_exit(3);
		}
	}
	return unused;
}

static void on(int signo, void (*handler)(int), int flags) {
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	sigemptyset(&action.sa_mask);
	action.sa_handler = handler;
	action.sa_flags = flags;
	if (sigaction(signo, &action, NULL) != 0) {
		fail_now("sigaction", signo);
	}
}

static void wait_handled(unsigned long before) {
	while (handled == before) {
		pause_cpu();
	}
}

static int on_alt_stack(const volatile void* p) {
	return (uintptr_t)p >= (uintptr_t)alt_stack && (uintptr_t)p < (uintptr_t)alt_stack + ALT_SIZE;
}

static void fill(volatile unsigned char* mark, size_t size, int seed) {
	for (size_t i = 0; i < size; ++i) {
		mark[i] = (unsigned char)(seed + i);
	}
}

static void check(const volatile unsigned char* mark, size_t size, int seed) {
	for (size_t i = 0; i < size; ++i) {
		if (mark[i] != (unsigned char)(seed + i)) {
			fail_now("a handler's frame was overwritten, signal", seed);
		}
	}
}

/* START_CASE_NESTED */
/* USR1 asks for the thread stack, USR2 and HUP for the sigaltstack; each raises the next and waits for it */
static volatile unsigned long inner, innermost, misplaced;

static void on_first(int signo) {
	volatile unsigned char mark[512];
	unsigned long before = inner;

	if (on_alt_stack(mark)) {
		++misplaced;
	}
	fill(mark, sizeof(mark), signo);
	pthread_kill(pthread_self(), SIGUSR2);
	while (inner == before) {
		pause_cpu();
	}
	check(mark, sizeof(mark), signo);
	++handled;
}

static void on_second(int signo) {
	volatile unsigned char mark[512];
	unsigned long before = innermost;

	if (!on_alt_stack(mark)) {
		fail_now("SA_ONSTACK handler ran outside the sigaltstack", signo);
	}
	fill(mark, sizeof(mark), signo);
	pthread_kill(pthread_self(), SIGHUP);
	while (innermost == before) {
		pause_cpu();
	}
	check(mark, sizeof(mark), signo);
	++inner;
}

static void on_third(int signo) {
	volatile unsigned char mark[512];

	if (!on_alt_stack(mark)) {
		fail_now("SA_ONSTACK handler ran outside the sigaltstack", signo);
	}
	fill(mark, sizeof(mark), signo);
	check(mark, sizeof(mark), signo);
	++innermost;
}

static void case_nested(void) {
	inner = innermost = misplaced = 0;
	on(SIGUSR1, on_first, 0);
	on(SIGUSR2, on_second, SA_ONSTACK);
	on(SIGHUP, on_third, SA_ONSTACK);
	for (int i = 0; i < ROUNDS; ++i) {
		volatile unsigned char mark[512];
		unsigned long before = handled;

		next_iteration(i);
		fill(mark, sizeof(mark), i);
		ask(SIGUSR1, 0, -1, NULL);
		wait_handled(before);
		check(mark, sizeof(mark), i);
	}
	if (inner != ROUNDS || innermost != ROUNDS) {
		fail_now("nested handlers lost", (long)(inner + innermost));
	}
	if (misplaced != 0) {
		fprintf(stderr, NAME ": handlers without SA_ONSTACK on the sigaltstack: %lu of %d\n", misplaced, ROUNDS);
	}
}

static void case_plain_stack(void) {
	case_nested();
	if (misplaced != 0) {
		fail_now("handlers without SA_ONSTACK ran on the sigaltstack", (long)misplaced);
	}
}
/* END_CASE_NESTED */

/* START_CASE_VECTORS */
static int have_avx;

#define EACH_VECTOR(op) op(0) op(1) op(2) op(3) op(4) op(5) op(6) op(7) \
	op(8) op(9) op(10) op(11) op(12) op(13) op(14) op(15)
#define VECTOR_CLOBBERS "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", \
	"xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"
#define ZERO_AVX(n) "vxorps %%ymm" #n ", %%ymm" #n ", %%ymm" #n "\n\t"
#define ZERO_SSE(n) "pxor %%xmm" #n ", %%xmm" #n "\n\t"
#define LOAD_AVX(n) "vmovdqu " #n "*32(%[in]), %%ymm" #n "\n\t"
#define LOAD_SSE(n) "movdqu " #n "*32(%[in]), %%xmm" #n "\n\t"
#define STORE_AVX(n) "vmovdqu %%ymm" #n ", " #n "*32(%[out])\n\t"
#define STORE_SSE(n) "movdqu %%xmm" #n ", " #n "*32(%[out])\n\t"
/* the sender is let go only once the registers are loaded */
#define SPIN "movl $1, %[loaded]\n\t1: pause\n\tcmpq %[before], %[count]\n\tje 1b\n\t"

static void on_clobber(int signo) {
	(void)signo;
	if (have_avx) {
		__asm__ volatile(EACH_VECTOR(ZERO_AVX) : : : VECTOR_CLOBBERS);
	} else {
		__asm__ volatile(EACH_VECTOR(ZERO_SSE) : : : VECTOR_CLOBBERS);
	}
	++handled;
}

static void case_vectors(void) {
	static uint64_t in[64], out[64];
	static volatile int loaded;
	uint32_t a, b, c, d;

	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
	have_avx = (c & (1u << 28)) != 0 && (c & (1u << 27)) != 0;
	on(SIGUSR1, on_clobber, 0);
	for (int i = 0; i < ROUNDS; ++i) {
		unsigned long before = handled;

		next_iteration(i);
		for (int k = 0; k < 64; ++k) {
			in[k] = 0x0101010101010101ULL * (uint64_t)(k + 1 + i % 100);
			out[k] = 0;
		}
		loaded = 0;
		ask(SIGUSR1, 0, -1, &loaded);
		if (have_avx) {
			__asm__ volatile(EACH_VECTOR(LOAD_AVX) SPIN EACH_VECTOR(STORE_AVX) "vzeroupper"
			    : [loaded] "=m"(loaded)
			    : [in] "r"(in), [out] "r"(out), [before] "r"(before), [count] "m"(handled)
			    : "memory", "cc", VECTOR_CLOBBERS);
		} else {
			__asm__ volatile(EACH_VECTOR(LOAD_SSE) SPIN EACH_VECTOR(STORE_SSE)
			    : [loaded] "=m"(loaded)
			    : [in] "r"(in), [out] "r"(out), [before] "r"(before), [count] "m"(handled)
			    : "memory", "cc", VECTOR_CLOBBERS);
		}
		for (int k = 0; k < 64; ++k) {
			if ((have_avx || k % 4 < 2) && out[k] != in[k]) {
				fail_now("vector register changed by a handler, qword", k);
			}
		}
	}
}
/* END_CASE_VECTORS */

static void on_count(int signo) {
	(void)signo;
	++handled;
}

/* START_CASE_RETURN_WAIT */
static void case_return_wait(void) {
	on(SIGUSR1, on_count, SA_RESTART);
	for (int i = 0; i < iterations; ++i) {
		unsigned char byte = 0;

		next_iteration(i);
		unsigned long request = ask(SIGUSR1, 500000, pipe_fd[1], NULL);
		ssize_t n = read(pipe_fd[0], &byte, 1);
		if (n != 1 || byte != (unsigned char)request) {
			fail_now("interrupted read did not resume, errno", n < 0 ? errno : -1);
		}
	}
}
/* END_CASE_RETURN_WAIT */

/* START_CASE_FORK */
static volatile pid_t forked;

static void on_fork(int signo) {
	(void)signo;
	forked = fork();
	++handled;
	if (forked == 0) {
		// child: redirect fd 2 to the pipe so the parent sees what the handler writes on exit
		dup2(fork_pipe[1], 2);
		close(fork_pipe[0]);
		close(fork_pipe[1]);
	}
}

static void case_fork(void) {
	on(SIGUSR1, on_fork, 0);
	for (int i = 0; i < 20; ++i) {
		volatile unsigned char mark[512];
		unsigned long before = handled;
		int status = 0;

		next_iteration(i);
		fill(mark, sizeof(mark), i);
		forked = -2;
		if (pipe(fork_pipe) < 0)
			fail_now("fork pipe", errno);
		ask(SIGUSR1, 0, -1, NULL);
		wait_handled(before);
		check(mark, sizeof(mark), i);
		if (forked == 0) {
			_exit(0);
		}
		// parent: the child wrote to fd 2 (the pipe) on interrupt_exit; any such line fails the probe
		close(fork_pipe[1]);
		{
			char buf[256];
			ssize_t n;
			while ((n = read(fork_pipe[0], buf, sizeof(buf) - 1)) > 0) {
				buf[n] = '\0';
				if (strstr(buf, "interrupt_exit") != NULL)
					fail_now("child sent interrupt_exit after fork", 0);
			}
		}
		close(fork_pipe[0]);
		if (forked < 0) {
			fail_now("fork in a handler", errno);
		}
		while (waitpid(forked, &status, 0) != forked) {
			if (errno != EINTR) {
				fail_now("waitpid", errno);
			}
		}
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			fail_now("child did not return from the handler, status", status);
		}
	}
}
/* END_CASE_FORK */

/* START_CASE_JUMP */
/* SA_NODEFER with an empty mask: nothing has to be restored, only the exit itself is tested */
static void on_jump(int signo) {
	volatile unsigned char mark[64];

	mark[0] = (unsigned char)signo;
	if (armed == 2 && !on_alt_stack(mark)) {
		fail_now("SA_ONSTACK handler ran outside the sigaltstack", signo);
	}
	++handled;
	if (armed) {
		armed = 0;
		siglongjmp(env, 1);
	}
	++strays;
}

static void jumps(int flags, int in_read, int save_mask) {
	on(SIGUSR1, on_jump, flags);
	for (int i = 0; i < iterations; ++i) {
		unsigned long before = handled;

		next_iteration(i);
		if (sigsetjmp(env, save_mask) == 0) {
			unsigned char byte;

			armed = (flags & SA_ONSTACK) ? 2 : 1;
			ask(SIGUSR1, in_read ? 500000 : 0, -1, NULL);
			if (in_read) {
				ssize_t n;

				/* nothing writes to the pipe: only the handler's jump ends this */
				do {
					n = read(pipe_fd[0], &byte, 1);
				} while (n < 0 && errno == EINTR && armed);
				fail_now("read returned before the handler jumped, errno", n < 0 ? errno : 0);
			}
			for (;;) {
				pause_cpu();
			}
		}
		if (handled != before + 1 || strays != 0) {
			fail_now("handler count after siglongjmp", (long)(handled - before));
		}
		if (save_mask) {
			sigset_t now;

			sigemptyset(&now);
			pthread_sigmask(SIG_BLOCK, NULL, &now);
			if (sigismember(&now, SIGUSR1)) {
				fail_now("siglongjmp did not restore the signal mask", 0);
			}
		}
	}
}

static void case_jump_run(void) {
	jumps(SA_NODEFER, 0, 0);
}

static void case_jump_wait(void) {
	jumps(SA_NODEFER, 1, 0);
}

static void case_jump_alt(void) {
	jumps(SA_NODEFER | SA_ONSTACK, 0, 0);
}

static void case_jump_mask(void) {
	jumps(0, 0, 1);
}
/* END_CASE_JUMP */

/* START_CASE_SENT */
/* what a child of this case exits with: it went on where it had to end, or it could not send */
enum { WENT_ON = 20, NOT_SENT = 21 };

/* the numbers of faults and traps */
static const int faults[] = { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGSYS, SIGTRAP, SIGFPE };

static void child_sent_ignored(void) {
	for (size_t i = 0; i < sizeof(faults) / sizeof(faults[0]); ++i) {
		if (signal(faults[i], SIG_IGN) == SIG_ERR || kill(getpid(), faults[i]) != 0 ||
		    pthread_kill(pthread_self(), faults[i]) != 0) {
			_exit(NOT_SENT);
		}
	}
	usleep(100000);
	_exit(0);
}

static void child_sent_default(void) {
	if (signal(SIGSEGV, SIG_DFL) == SIG_ERR || kill(getpid(), SIGSEGV) != 0) {
		_exit(NOT_SENT);
	}
	sleep(2);
	_exit(WENT_ON);
}

static void child_fault_ignored(void) {
	signal(SIGSEGV, SIG_IGN);
	signal(SIGBUS, SIG_IGN);
	__asm__ volatile("movb $1, (%%rax)" : : "a"((char*)NULL) : "memory");
	_exit(WENT_ON);
}

/* the wait status of a child, or -1 when it was still there after `seconds` and has been killed */
static int run_child(void (*body)(void), int seconds) {
	int status = 0;
	pid_t child = fork();

	if (child < 0) {
		fail_now("fork", errno);
	}
	if (child == 0) {
		/* reports of signals which are meant to arrive stay out of the log of the run */
		int fd = open(ERRORS_FILE, O_WRONLY | O_CREAT | O_APPEND, 0644);

		if (fd >= 0) {
			dup2(fd, STDERR_FILENO);
			close(fd);
		}
		body();
		_exit(NOT_SENT);
	}
	for (int i = 0; i < seconds * 100; ++i) {
		pid_t got = waitpid(child, &status, WNOHANG);

		if (got == child) {
			return status;
		}
		if (got < 0 && errno != EINTR) {
			fail_now("waitpid", errno);
		}
		usleep(10000);
	}
	kill(child, SIGKILL);
	while (waitpid(child, &status, 0) != child) {
		if (errno != EINTR) {
			fail_now("waitpid", errno);
		}
	}
	return -1;
}

static void case_sent(void) {
	int status = run_child(child_sent_ignored, 10);

	if (status == -1 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fail_now("a sent and ignored signal did not leave the process alone, status", status);
	}
	next_iteration(1);
	status = run_child(child_sent_default, 10);
	if (status == -1 || !WIFSIGNALED(status) || WTERMSIG(status) != SIGSEGV) {
		fail_now("a sent SIGSEGV did not end the process with it, status", status);
	}
	next_iteration(2);
	status = run_child(child_fault_ignored, 3);
	if (status != -1 && !(WIFSIGNALED(status) && (WTERMSIG(status) == SIGSEGV || WTERMSIG(status) == SIGBUS))) {
		fail_now("a process got past a fault whose signal it ignores, status", status);
	}
}
/* END_CASE_SENT */

/* START_CASE_SENT_AT_START */
static const char* self;

/* a new image ignores what the one before it ignored from its first instruction on */
static void case_sent_at_start(void) {
	char* const argv[] = { (char*)self, "started", NULL };
	posix_spawn_file_actions_t actions;

	if (signal(SIGABRT, SIG_IGN) == SIG_ERR || posix_spawn_file_actions_init(&actions) != 0 ||
	    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, ERRORS_FILE,
	        O_WRONLY | O_CREAT | O_APPEND, 0644) != 0) {
		fail_now("setup", errno);
	}
	for (int i = 0; i < ROUNDS / 5; ++i) {
		int status = 0;
		pid_t child;
		int error = posix_spawn(&child, self, &actions, NULL, argv, environ);

		if (error != 0) {
			fail_now("posix_spawn", error);
		}
		next_iteration(i);
		for (;;) {
			pid_t got = waitpid(child, &status, WNOHANG);

			if (got == child) {
				break;
			}
			if (got < 0 && errno != EINTR) {
				fail_now("waitpid", errno);
			}
			/* not faster: a child must get on between two deliveries */
			kill(child, SIGABRT);
			usleep(5000);
		}
		if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			fail_now("a starting process did not discard a sent SIGABRT, status", status);
		}
	}
	posix_spawn_file_actions_destroy(&actions);
	signal(SIGABRT, SIG_DFL);
}
/* END_CASE_SENT_AT_START */

/* START_CASE_MASK */
static volatile sig_atomic_t blocked_delivered;

static void on_blocked(int signo) {
	(void)signo;
	blocked_delivered = 1;
}

static void on_edit(int signo, siginfo_t* info, void* context) {
	(void)signo;
	(void)info;
	sigaddset(&((ucontext_t*)context)->uc_sigmask, SIGXFSZ);
	++handled;
}

/* in a thread of its own: the mask it ends up with goes away with it */
static void* mask_thread(void* unused) {
	unsigned long before = handled;
	sigset_t now;

	ask(SIGUSR1, 0, -1, NULL);
	wait_handled(before);
	sigemptyset(&now);
	pthread_sigmask(SIG_BLOCK, NULL, &now);
	if (!sigismember(&now, SIGXFSZ)) {
		fail_now("the handler's uc_sigmask edit is not in the mask", (long)now);
	}
	pthread_kill(pthread_self(), SIGXFSZ);
	burn(200000000);
	(void)getppid();
	if (blocked_delivered) {
		fail_now("a signal blocked through uc_sigmask was delivered", SIGXFSZ);
	}
	return unused;
}

static void case_mask(void) {
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	sigemptyset(&action.sa_mask);
	action.sa_sigaction = on_edit;
	action.sa_flags = SA_SIGINFO;
	if (sigaction(SIGUSR1, &action, NULL) != 0) {
		fail_now("sigaction", SIGUSR1);
	}
	on(SIGXFSZ, on_blocked, 0);
	for (int i = 0; i < 10; ++i) {
		pthread_t thread;

		next_iteration(i);
		blocked_delivered = 0;
		if (pthread_create(&thread, NULL, mask_thread, NULL) != 0) {
			fail_now("pthread_create", errno);
		}
		pthread_join(thread, NULL);
	}
}
/* END_CASE_MASK */

static const struct {
	const char* name;
	void (*run)(void);
	int only_when_named;
} cases[] = {
	{ "nested", case_nested, 0 },
	{ "vectors", case_vectors, 0 },
	{ "return-wait", case_return_wait, 0 },
	{ "fork", case_fork, 0 },
	{ "jmp-run", case_jump_run, 0 },
	{ "jmp-wait", case_jump_wait, 0 },
	{ "jmp-alt", case_jump_alt, 0 },
	{ "mask", case_mask, 0 },
	{ "sent", case_sent, 0 },
	{ "jmp-mask", case_jump_mask, 1 },
	{ "plain-stack", case_plain_stack, 1 },
	{ "sent-at-start", case_sent_at_start, 1 },
};

int main(int argc, char** argv) {
	const char* only = getenv("PROBE_CASE");
	const char* text = getenv("PROBE_ITER");
	stack_t stack = { .ss_sp = alt_stack, .ss_size = ALT_SIZE, .ss_flags = 0 };
	pthread_t send_thread, guard;
	int ran = 0;

	if (argc > 1 && strcmp(argv[1], "started") == 0) {
		return 0;
	}
	self = argv[0];
	setvbuf(stdout, NULL, _IONBF, 0);
	if (text != NULL && atoi(text) > 0) {
		iterations = atoi(text);
	}
	unsigned char warm = 0;

	if (pipe(pipe_fd) != 0 || sigaltstack(&stack, NULL) != 0) {
		fail_now("setup", errno);
	}
	/* bind read before a jump can cut the binding of its first call */
	if (write(pipe_fd[1], &warm, 1) != 1 || read(pipe_fd[0], &warm, 1) != 1) {
		fail_now("pipe", errno);
	}
	if (pthread_create(&send_thread, NULL, sender, NULL) != 0 || pthread_create(&guard, NULL, stall_guard, NULL) != 0) {
		fail_now("pthread_create", errno);
	}
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		if (only != NULL ? strcmp(only, cases[i].name) != 0 : cases[i].only_when_named) {
			continue;
		}
		current = cases[i].name;
		iteration = 0;
		fprintf(stderr, NAME ": case %s\n", cases[i].name);
		cases[i].run();
		++ran;
	}
	if (ran == 0) {
		current = "setup";
		fail_now("no case of that name", 0);
	}
	printf("PROBE-OK " NAME " iter=%d cases=%d\n", iterations, ran);
	return 0;
}
