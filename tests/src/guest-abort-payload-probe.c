/* guest-abort-payload-probe.c - a process which ends through abort_with_payload dies by signal, as on Darwin: SIGABRT,
 * and SIGKILL when a handler returns or the signal is ignored. terminate_with_payload takes the pid of a process.
 *
 *   handled   a SIGABRT handler runs and returns: WTERMSIG is SIGKILL
 *   ignored   SIGABRT is ignored: WTERMSIG is SIGKILL
 *   no-pid    terminate_with_payload(-1) is EINVAL and the caller lives on
 *   gone      terminate_with_payload of a reaped child is ESRCH
 *
 * Output: one GABORT line per case, then  PROBE-OK guest-abort-payload-probe  or  PROBE-FAIL ... bad=N */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

/* <sys/reason.h> is not part of the SDK */
extern void abort_with_payload(uint32_t ns, uint64_t code, void *payload, uint32_t size, const char *reason,
                               uint64_t flags);
extern int terminate_with_payload(int pid, uint32_t ns, uint64_t code, void *payload, uint32_t size,
                                  const char *reason, uint64_t flags);
#define REASON_NAMESPACE 1

static int mark_fd;

static void on_abort(int sig)
{
	(void)sig;
	write(mark_fd, "H", 1);
}

static pid_t wait_for(pid_t pid, int *status)
{
	pid_t got;
	while ((got = waitpid(pid, status, 0)) < 0 && errno == EINTR)
		;
	return got;
}

static int dies_by_kill(const char *name, void (*disposition)(int), int want_handler)
{
	int mark[2], status = 0, handled, ok;
	char c;

	if (pipe(mark) != 0)
		return 1;
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		mark_fd = mark[1];
		signal(SIGABRT, disposition);
		abort_with_payload(REASON_NAMESPACE, 1, NULL, 0, "probe", 0);
		_exit(99);
	}
	close(mark[1]);
	ok = pid > 0 && wait_for(pid, &status) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
	handled = read(mark[0], &c, 1) == 1;
	close(mark[0]);
	ok = ok && handled == want_handler;
	printf("GABORT %s status=0x%x handler=%d %s\n", name, status, handled, ok ? "ok" : "BAD");
	return !ok;
}

int main(void)
{
	int bad = 0, status = 0;

	alarm(45);
	bad += dies_by_kill("handled", on_abort, 1);
	bad += dies_by_kill("ignored", SIG_IGN, 0);

	/* in a child: a wrong answer here ends the caller */
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		errno = 0;
		int r = terminate_with_payload(-1, REASON_NAMESPACE, 1, NULL, 0, "probe", 0);
		_exit(r == -1 && errno == EINVAL ? 0 : 1);
	}
	int ok = pid > 0 && wait_for(pid, &status) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
	printf("GABORT no-pid status=0x%x %s\n", status, ok ? "ok" : "BAD");
	bad += !ok;

	/* pid is reaped above */
	errno = 0;
	int r = terminate_with_payload(pid, REASON_NAMESPACE, 1, NULL, 0, "probe", 0);
	ok = r == -1 && errno == ESRCH;
	printf("GABORT gone r=%d errno=%d %s\n", r, errno, ok ? "ok" : "BAD");
	bad += !ok;

	if (bad) {
		printf("PROBE-FAIL guest-abort-payload-probe bad=%d\n", bad);
		return 1;
	}
	printf("PROBE-OK guest-abort-payload-probe\n");
	return 0;
}
