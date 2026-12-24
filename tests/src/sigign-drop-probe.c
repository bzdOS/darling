/* sigign-drop-probe: a signal the process ignores, by its choice or by default, is dropped as it is sent: it ends no
 * wait, and one already pending is gone once the action says so. A disposition nobody set reads as SIG_DFL. Every case
 * runs in a child of its own. Prints SID lines and one PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t released;
static volatile sig_atomic_t hits;

static void on_release(int sig) { (void)sig; released = 1; }
static void on_hit(int sig) { (void)sig; hits++; }

static void set_action(int sig, void (*handler)(int), int flags)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handler;
	sa.sa_flags = flags;
	sigemptyset(&sa.sa_mask);
	sigaction(sig, &sa, NULL);
}

/* START_CASE_WAIT: another process sends the ignored signal into a sigsuspend(), then the one that may end it. */
static int ignored_wakes_nothing(int sig, void (*how)(int))
{
	sigset_t block, none;
	pid_t self = getpid(), kicker;
	int early;

	set_action(sig, how, 0);
	set_action(SIGUSR2, on_release, 0);
	sigemptyset(&block);
	sigaddset(&block, SIGUSR2);
	sigprocmask(SIG_BLOCK, &block, NULL);

	kicker = fork();
	if (kicker == 0)
	{
		usleep(300 * 1000);
		kill(self, sig);
		usleep(500 * 1000);
		kill(self, SIGUSR2);
		_exit(0);
	}
	if (kicker < 0)
		return 2;

	sigemptyset(&none);
	sigsuspend(&none);
	early = !released;
	while (!released)
		sigsuspend(&none);
	waitpid(kicker, NULL, 0);
	return early;
}
/* END_CASE_WAIT */

static int wait_ign_usr1(void) { return ignored_wakes_nothing(SIGUSR1, SIG_IGN); }
static int wait_dfl_winch(void) { return ignored_wakes_nothing(SIGWINCH, SIG_DFL); }
static int wait_dfl_urg(void) { return ignored_wakes_nothing(SIGURG, SIG_DFL); }
#ifdef __APPLE__
/* Linux ends a process on SIGIO by default, XNU ignores it */
static int wait_dfl_io(void) { return ignored_wakes_nothing(SIGIO, SIG_DFL); }
#endif

/* START_CASE_PENDING: a blocked signal is pending, the action becomes SIG_IGN and then a handler again. */
static int ignore_discards_pending(void)
{
	sigset_t block;

	set_action(SIGUSR1, on_hit, 0);
	sigemptyset(&block);
	sigaddset(&block, SIGUSR1);
	sigprocmask(SIG_BLOCK, &block, NULL);
	kill(getpid(), SIGUSR1);
	set_action(SIGUSR1, SIG_IGN, 0);
	set_action(SIGUSR1, on_hit, 0);
	sigprocmask(SIG_UNBLOCK, &block, NULL);
	usleep(100 * 1000);
	return hits != 0;
}
/* END_CASE_PENDING */

/* START_CASE_BACK: what was ignored is delivered again, and ends the process again. */
static int handler_after_ignore(void)
{
	set_action(SIGUSR1, SIG_IGN, 0);
	set_action(SIGWINCH, SIG_IGN, 0);
	set_action(SIGUSR1, on_hit, 0);
	set_action(SIGWINCH, on_hit, 0);
	kill(getpid(), SIGUSR1);
	usleep(100 * 1000);
	kill(getpid(), SIGWINCH);
	usleep(100 * 1000);
	return hits != 2;
}

static int default_after_ignore(void)
{
	set_action(SIGUSR1, SIG_IGN, 0);
	set_action(SIGUSR1, SIG_DFL, 0);
	kill(getpid(), SIGUSR1);
	sleep(2);
	return 1;
}
/* END_CASE_BACK */

static const struct {
	const char *name;
	int (*run)(void);
	int dies_of; /* 0: the case must exit 0 */
} cases[] = {
	{ "wait-ignored-usr1",    wait_ign_usr1,           0 },
	{ "wait-default-winch",   wait_dfl_winch,          0 },
	{ "wait-default-urg",     wait_dfl_urg,            0 },
#ifdef __APPLE__
	{ "wait-default-io",      wait_dfl_io,             0 },
#endif
	{ "pending-discarded",    ignore_discards_pending, 0 },
	{ "handler-after-ignore", handler_after_ignore,    0 },
	{ "default-after-ignore", default_after_ignore,    SIGUSR1 },
};
#define CASES ((int)(sizeof(cases) / sizeof(cases[0])))

/* START_RESETHAND_NOTE: not part of the verdict: what sigaction() reads after SA_RESETHAND has taken the handler. */
static void note_resethand(void)
{
	pid_t pid = fork();

	if (pid == 0)
	{
		struct sigaction now;

		set_action(SIGWINCH, on_hit, SA_RESETHAND);
		kill(getpid(), SIGWINCH);
		usleep(100 * 1000);
		sigaction(SIGWINCH, NULL, &now);
		printf("SID note resethand-winch hits=%d reads=%s\n", (int)hits,
			now.sa_handler == SIG_DFL ? "SIG_DFL" : now.sa_handler == SIG_IGN ? "SIG_IGN" : "handler");
		fflush(stdout);
		_exit(0);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}
/* END_RESETHAND_NOTE */

int main(void)
{
	static const struct { int number; const char *name; } untouched[] = { { SIGWINCH, "WINCH" }, { SIGURG, "URG" } };
	char failed[512] = "";
	size_t used = 0;

	setvbuf(stdout, NULL, _IONBF, 0);

	for (int i = 0; i < 2; i++)
	{
		struct sigaction now;
		int ok;

		memset(&now, 0, sizeof(now));
		ok = sigaction(untouched[i].number, NULL, &now) == 0 && now.sa_handler == SIG_DFL;
		printf("SID case=initial-%s ok=%d\n", untouched[i].name, ok);
		if (!ok && used < sizeof(failed))
			used += snprintf(failed + used, sizeof(failed) - used, " initial-%s", untouched[i].name);
	}

	for (int i = 0; i < CASES; i++)
	{
		int status = 0, ok;
		pid_t pid = fork();

		if (pid == 0)
		{
			alarm(20);
			_exit(cases[i].run());
		}
		if (pid < 0 || waitpid(pid, &status, 0) != pid)
			ok = 0;
		else if (cases[i].dies_of)
			ok = WIFSIGNALED(status) && WTERMSIG(status) == cases[i].dies_of;
		else
			ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
		printf("SID case=%s ok=%d status=0x%x\n", cases[i].name, ok, status);
		if (!ok && used < sizeof(failed))
			used += snprintf(failed + used, sizeof(failed) - used, " %s", cases[i].name);
	}

	note_resethand();

	if (failed[0])
		printf("PROBE-FAIL sigign-drop:%s\n", failed);
	else
		printf("PROBE-OK sigign-drop cases=%d\n", CASES + 2);
	return failed[0] != 0;
}
