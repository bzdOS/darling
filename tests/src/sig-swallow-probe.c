/* sig-swallow-probe.c - guest asks to die while a delivery is in flight.
 *
 * The SIGTRAP handler resets the disposition to SIG_DFL and re-raises the
 * signal from inside the handler, as a crash handler does. The signal is
 * blocked until the handler returns: the explicit death request must be
 * completed then, not lost.
 *
 * The request is made by a child, so that the parent can say how it ended.
 * Pass:  "PROBE-OK sig-swallow ..." - the child entered the handler, came to
 *        the end of it and died of SIGTRAP.
 * Fail:  "PROBE-FAIL sig-swallow ..." - a swallowed death lets the interrupted
 *        code run on (continued=1 exit=3).
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int report = -1; /* what the child reached, one byte each */

static void mark(char step)
{
	(void)!write(report, &step, 1);
}

static void handler(int sig, siginfo_t* info, void* uctx)
{
	(void)sig; (void)info; (void)uctx;
	mark('E');
	struct sigaction dfl;
	memset(&dfl, 0, sizeof(dfl));
	dfl.sa_handler = SIG_DFL;
	sigemptyset(&dfl.sa_mask);
	if (sigaction(SIGTRAP, &dfl, NULL) != 0)
		_exit(4);
	kill(getpid(), SIGTRAP);
	mark('R');
}

static int child(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGTRAP, &sa, NULL) != 0)
		return 2;
	kill(getpid(), SIGTRAP);
	mark('C');
	return 3;
}

int main(void)
{
	int fd[2], status = 0, entered = 0, returned = 0, continued = 0;
	char step;

	if (pipe(fd) != 0) {
		printf("PROBE-FAIL sig-swallow: pipe errno=%d\n", errno);
		return 1;
	}
	pid_t pid = fork();
	if (pid < 0) {
		printf("PROBE-FAIL sig-swallow: fork errno=%d\n", errno);
		return 1;
	}
	if (pid == 0) {
		close(fd[0]);
		report = fd[1];
		_exit(child());
	}
	close(fd[1]);
	while (waitpid(pid, &status, 0) != pid) {
		if (errno != EINTR) {
			printf("PROBE-FAIL sig-swallow: waitpid errno=%d\n", errno);
			return 1;
		}
	}
	while (read(fd[0], &step, 1) == 1) {
		entered |= step == 'E';
		returned |= step == 'R';
		continued |= step == 'C';
	}
	int signo = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
	int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	int ok = entered && returned && !continued && signo == SIGTRAP;
	printf("PROBE-%s sig-swallow: entered=%d returned=%d continued=%d exit=%d signal=%d\n",
		ok ? "OK" : "FAIL", entered, returned, continued, code, signo);
	return ok ? 0 : 1;
}
