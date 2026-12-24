/* guest-exit-probe.c - the guest's _exit ends the process and does nothing else, as on Darwin: no atexit handler of a
 * host library runs, no stream is flushed, and the status is the low 8 bits of its argument.
 *
 * The check: the parent registers a handler with the host's atexit (reached through elfcalls, as the guest reaches any
 * host library), leaves text unflushed in a host stream and in a guest stream, and forks. A child that left through
 * the host's exit(3) would run the handler and send the parent's host text a second time.
 *
 *   _exit(7), _exit(0x107), _exit(-1)   status 7, 7, 255
 *   _exit in a signal handler           status 7
 *   exit(5)                             status 5; the guest's own stream is flushed, the host's is not
 *   last thread                         pthread_exit of the last thread ends the child with status 0, as exit(0)
 *   suspended                           a thread that another one suspends and resumes all the time still leaves with
 *                                       status 7, every time: the reply to a stop that arrives on the way out is not
 *                                       waited for
 *   spawn-missing                       posix_spawn of a missing program: ENOENT, nothing runs, nothing is sent
 *
 * Output: one GEXIT line per case, then  PROBE-OK guest-exit-probe  or  PROBE-FAIL guest-exit-probe bad=N  */
#include <errno.h>
#include <mach/mach.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* the head of struct elf_calls, src/startup/mldr/elfcalls/elfcalls.h */
struct elf_calls {
	void *(*dlopen)(const char *name);
	int (*dlclose)(void *lib);
	void *(*dlsym)(void *lib, const char *name);
};
extern struct elf_calls *_elfcalls;

static int (*host_atexit)(void (*fn)(void));
static void *(*host_fdopen)(int fd, const char *mode);
static int (*host_fputs)(const char *text, void *stream);
static int (*host_fclose)(void *stream);

static int parent_pid;
static int mark_fd = -1;

static void on_host_exit(void)
{
	/* the parent keeps this registered and says nothing at its own end */
	if (getpid() != parent_pid && mark_fd >= 0)
		write(mark_fd, "H", 1);
}

static void on_hang(int sig)
{
	(void)sig;
	write(1, "PROBE-FAIL timeout guest-exit-probe hang\n", 41);
	_exit(3);
}

/* START_CHILDREN */
static void child_exit_7(void) { _exit(7); }
static void child_exit_wide(void) { _exit(0x107); }
static void child_exit_minus(void) { _exit(-1); }
static void on_usr1(int sig) { (void)sig; _exit(7); }

static void child_exit_in_handler(void)
{
	signal(SIGUSR1, on_usr1);
	raise(SIGUSR1);
}

static void child_libc_exit(void) { exit(5); }

static void *late(void *arg)
{
	usleep(50000);
	return arg;
}

static void child_last_thread(void)
{
	pthread_t thread;
	if (pthread_create(&thread, NULL, late, NULL) != 0)
		_exit(98);
	pthread_exit(NULL);
}
/* END_CHILDREN */

static void drain(int fd, char *text, size_t size)
{
	size_t got = 0;
	for (;;) {
		ssize_t n = read(fd, text + got, size - 1 - got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		got += (size_t)n;
	}
	text[got] = 0;
	close(fd);
}

/* START_ONE_CASE: child is NULL for the posix_spawn of a missing program */
static int one_case(const char *name, void (*child)(void), int want_status, const char *want_guest)
{
	int mark[2], host[2], guest[2], status = 0, spawned = 0, ok;
	char mark_text[32], host_text[32], guest_text[32];

	if (pipe(mark) != 0 || pipe(host) != 0 || pipe(guest) != 0) {
		printf("GEXIT %s no pipes errno=%d\n", name, errno);
		return 1;
	}
	void *host_stream = host_fdopen(host[1], "w");
	FILE *guest_stream = fdopen(guest[1], "w");
	if (!host_stream || !guest_stream) {
		printf("GEXIT %s no streams\n", name);
		return 1;
	}
	host_fputs("once", host_stream);
	fputs("once", guest_stream);
	mark_fd = mark[1];
	fflush(stdout);

	if (child) {
		pid_t pid = fork();
		if (pid == 0) {
			child();
			_exit(99);
		}
		pid_t got;
		while ((got = waitpid(pid, &status, 0)) < 0 && errno == EINTR)
			;
		ok = pid > 0 && got == pid && WIFEXITED(status) && WEXITSTATUS(status) == want_status;
	} else {
		char *argv[] = { "guest-exit-probe-missing", NULL };
		pid_t pid = 0;
		spawned = posix_spawn(&pid, "/nonexistent/guest-exit-probe-missing", NULL, NULL, argv, environ);
		ok = spawned == ENOENT;
	}

	host_fclose(host_stream);
	fclose(guest_stream);
	close(mark[1]);
	mark_fd = -1;
	drain(mark[0], mark_text, sizeof(mark_text));
	drain(host[0], host_text, sizeof(host_text));
	drain(guest[0], guest_text, sizeof(guest_text));

	ok = ok && mark_text[0] == 0 && strcmp(host_text, "once") == 0 && strcmp(guest_text, want_guest) == 0;
	printf("GEXIT %s status=0x%x spawn=%d handlers=%zu host=\"%s\" guest=\"%s\" %s\n", name, status, spawned,
	       strlen(mark_text), host_text, guest_text, ok ? "ok" : "BAD");
	return !ok;
}
/* END_ONE_CASE */

/* START_LEAVE_WHILE_SUSPENDED */
enum { LEAVERS = 150, LEAVE_SECONDS = 10 };

static mach_port_t leaving;
static volatile int stops;

static void *suspender(void *arg)
{
	for (;;) {
		if (thread_suspend(leaving) == KERN_SUCCESS)
			thread_resume(leaving);
		stops++;
	}
	return arg;
}

static void child_exit_suspended(int number)
{
	pthread_t thread;
	leaving = mach_thread_self();
	if (pthread_create(&thread, NULL, suspender, NULL) != 0)
		_exit(98);
	while (stops == 0)
		usleep(100);
	/* the moment of the exit wanders over the cycle of a stop */
	usleep((number * 37) % 700);
	_exit(7);
}

static int leave_while_suspended(void)
{
	int number, status = 0, hung = 0;

	for (number = 0; number < LEAVERS; number++) {
		const time_t until = time(NULL) + LEAVE_SECONDS;
		pid_t got, pid = fork();
		if (pid == 0) {
			child_exit_suspended(number);
			_exit(99);
		}
		if (pid < 0)
			break;
		while ((got = waitpid(pid, &status, WNOHANG)) == 0 || (got < 0 && errno == EINTR)) {
			if (time(NULL) > until) {
				hung = 1;
				kill(pid, SIGKILL);
				waitpid(pid, &status, 0);
				break;
			}
			usleep(500);
		}
		if (hung || got != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 7)
			break;
	}
	printf("GEXIT suspended left=%d of=%d status=0x%x hung=%d %s\n", number, LEAVERS, status, hung,
	       number == LEAVERS ? "ok" : "BAD");
	return number != LEAVERS;
}
/* END_LEAVE_WHILE_SUSPENDED */

int main(void)
{
	signal(SIGALRM, on_hang);
	alarm(75);
	parent_pid = getpid();

	void *libc = _elfcalls->dlopen("libc.so.7");
	if (libc) {
		host_atexit = (int (*)(void (*)(void)))_elfcalls->dlsym(libc, "atexit");
		host_fdopen = (void *(*)(int, const char *))_elfcalls->dlsym(libc, "fdopen");
		host_fputs = (int (*)(const char *, void *))_elfcalls->dlsym(libc, "fputs");
		host_fclose = (int (*)(void *))_elfcalls->dlsym(libc, "fclose");
	}
	if (!host_atexit || !host_fdopen || !host_fputs || !host_fclose || host_atexit(on_host_exit) != 0) {
		printf("PROBE-FAIL guest-exit-probe no host libc\n");
		return 1;
	}

	int bad = 0;
	bad += one_case("_exit(7)", child_exit_7, 7, "once");
	bad += one_case("_exit(0x107)", child_exit_wide, 7, "once");
	bad += one_case("_exit(-1)", child_exit_minus, 255, "once");
	bad += one_case("handler-_exit(7)", child_exit_in_handler, 7, "once");
	/* the child's own exit() flushes its copy of the guest stream, as it does on Darwin */
	bad += one_case("exit(5)", child_libc_exit, 5, "onceonce");
	bad += one_case("last-thread", child_last_thread, 0, "onceonce");
	bad += one_case("spawn-missing", NULL, 0, "once");
	fflush(stdout);
	bad += leave_while_suspended();

	if (bad) {
		printf("PROBE-FAIL guest-exit-probe bad=%d\n", bad);
		return 1;
	}
	printf("PROBE-OK guest-exit-probe\n");
	return 0;
}
