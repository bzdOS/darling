/* execv-signal-probe: a child sender fires a caught SIGUSR1 while the chain image re-execs itself.
 *
 * The server-side defect this exercises: a signal arriving between the checkout reply and execve left the
 * answered call active on the thread, so the interrupt returned to a call that was already over and the
 * server ended with every guest. The server now replies through the normal pushCallReply path (taking the
 * call off the thread for a dead one) and holds a reference on the thread for the whole call.
 *
 * Guest-side survival rule (XNU/POSIX): a caught disposition is reset to default across execve while the
 * blocked signal mask is preserved. A signal still in flight into the new, default-disposition image would
 * kill it. Each image therefore catches the burst in the old image, stops and reaps the sender, lets the
 * last straggler be handled while unblocked, blocks SIGUSR1, and only then execv's; the next image installs
 * its handler under that inherited block and starts its own sender before unblocking. The signal is handled
 * AROUND execv, not left for the new default image. Re-exec depth and the running handler count are passed
 * through argv. The final image makes one more server-mediated call and prints:
 *   PROBE-OK execs=10 handler=<N>
 * A 90 second backstop prints PROBE-FAIL and exits 3; the sender child has the same limit and is reaped, so
 * no child is left behind.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define NAME "execv-signal-probe"
#define EXECS 10
#define CATCH_TARGET 24
#define BURST_GRACE_US 30000
#define LIMIT_SECONDS 90

static volatile sig_atomic_t caught;

static void on_usr1(int signo)
{
	(void)signo;
	caught++;
}

static void on_alarm(int signo)
{
	(void)signo;
	const char msg[] = "PROBE-FAIL timeout " NAME " after 90s\n";
	ssize_t w = write(STDERR_FILENO, msg, sizeof(msg) - 1);
	(void)w;
	_exit(3);
}

static void install_alarm_backstop(void)
{
	struct sigaction aa;
	memset(&aa, 0, sizeof(aa));
	aa.sa_handler = on_alarm;
	sigemptyset(&aa.sa_mask);
	aa.sa_flags = 0;
	sigaction(SIGALRM, &aa, NULL);
	alarm(LIMIT_SECONDS);
}

/* looping sender: a child of the chain image, same 90s limit, exits once the parent is gone */
static void run_sender(pid_t parent)
{
	install_alarm_backstop();
	for (;;) {
		if (kill(parent, SIGUSR1) != 0)
			_exit(0);
		usleep(1000);
	}
}

int main(int argc, char **argv)
{
	const char *self = argv[0];
	int depth = 0;
	long handler_sum = 0;
	sigset_t usr1, oldmask;
	struct sigaction sa;
	pid_t sender = -1;
	int status;
	char dstr[16], sstr[32];
	char *nargv[] = { (char *)self, dstr, sstr, NULL };
	long next_sum;

	install_alarm_backstop();

	if (argc >= 3) {
		depth = atoi(argv[1]);
		handler_sum = atol(argv[2]);
	}

	sigemptyset(&usr1);
	sigaddset(&usr1, SIGUSR1);
	sigemptyset(&oldmask);

	/* block across handler install, sender fork and the exec transition; the mask survives execve */
	sigprocmask(SIG_BLOCK, &usr1, &oldmask);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_usr1;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	if (sigaction(SIGUSR1, &sa, NULL) != 0) {
		const char m[] = "PROBE-FAIL " NAME " sigaction\n";
		ssize_t w = write(STDERR_FILENO, m, sizeof(m) - 1);
		(void)w;
		_exit(4);
	}

	if (depth >= EXECS) {
		/* final image after the last execv: no sender runs and SIGUSR1 stayed blocked; ignore any
		 * straggler, restore the mask, make one more server-mediated call and report the chain */
		signal(SIGUSR1, SIG_IGN);
		sigprocmask(SIG_UNBLOCK, &usr1, NULL);
		(void)getpid();
		(void)getppid();
		printf("PROBE-OK " NAME " execs=%d handler=%ld\n", EXECS, handler_sum);
		fflush(stdout);
		return 0;
	}

	/* sender child fires SIGUSR1 while the handler is installed; the parent unblocks below to catch it */
	sender = fork();
	if (sender == 0)
		run_sender(getppid());
	if (sender < 0) {
		const char m[] = "PROBE-FAIL " NAME " fork sender\n";
		ssize_t w = write(STDERR_FILENO, m, sizeof(m) - 1);
		(void)w;
		_exit(4);
	}

	/* unblock and wait until the burst is handled; the child keeps sending until the target is reached */
	sigprocmask(SIG_UNBLOCK, &usr1, NULL);
	while (caught < CATCH_TARGET)
		pause();

	/* stop and reap the sender: no child crosses the exec, no orphan, no further kill into the new image */
	kill(sender, SIGKILL);
	while (waitpid(sender, &status, 0) != sender) {
		if (errno != EINTR)
			break;
	}

	/* one unblocked grace window lets a signal already in flight be handled by this caught image; only then
	 * block before exec, so the defaulted new image never receives SIGUSR1 (caught resets to default on exec) */
	usleep(BURST_GRACE_US);
	sigprocmask(SIG_BLOCK, &usr1, NULL);

	next_sum = handler_sum + (long)caught;
	snprintf(dstr, sizeof(dstr), "%d", depth + 1);
	snprintf(sstr, sizeof(sstr), "%ld", next_sum);
	execv(self, nargv);

	/* execv returns only on failure */
	{
		const char m[] = "PROBE-FAIL " NAME " execv\n";
		ssize_t w = write(STDERR_FILENO, m, sizeof(m) - 1);
		(void)w;
	}
	_exit(4);
}
