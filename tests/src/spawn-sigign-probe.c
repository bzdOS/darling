/* spawn-sigign-probe: a signal ignored before execv, posix_spawn or posix_spawn with POSIX_SPAWN_SETEXEC stays ignored
 * in the new image, a caught one goes back to default, and POSIX_SPAWN_SETSIGDEF puts the signals it names back to
 * default, in the new image only. In the new image a raised ignored signal does nothing and an ignored SIGCHLD leaves
 * no child to wait for and a defaulted one leaves it to be waited for; the image after that one inherits the same
 * set. An ignored signal sent over and over while the image is being replaced changes nothing. Prints SSI lines and
 * one PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
#ifndef POSIX_SPAWN_SETEXEC
#define POSIX_SPAWN_SETEXEC 0x0040
#endif

enum before { DEFAULTED, IGNORED, CAUGHT };
static const struct {
	int number;
	const char *name;
	enum before before;
	int raised; /* the new image raises it when it finds it ignored */
} sigs[] = {
	{ SIGHUP,  "HUP",  CAUGHT,    0 },
	{ SIGINT,  "INT",  IGNORED,   1 },
	{ SIGPIPE, "PIPE", IGNORED,   1 },
	{ SIGUSR1, "USR1", IGNORED,   1 },
	{ SIGUSR2, "USR2", IGNORED,   1 },
	{ SIGTERM, "TERM", DEFAULTED, 0 },
	{ SIGTTOU, "TTOU", IGNORED,   0 },
	{ SIGCHLD, "CHLD", IGNORED,   0 },
	{ SIGSEGV, "SEGV", IGNORED,   0 },
	{ SIGTRAP, "TRAP", IGNORED,   0 },
	{ SIGINFO, "INFO", IGNORED,   0 },
};
#define SIGS ((int)(sizeof(sigs) / sizeof(sigs[0])))

enum path { BY_EXEC, BY_SPAWN, BY_SPAWN_SIGDEF, BY_SETEXEC_SIGDEF, BY_EXEC_TWICE, BY_EXEC_UNDER_FIRE, PATHS };
static const char *const path_name[PATHS] = {
	"execv", "posix_spawn", "posix_spawn-setsigdef", "setexec-setsigdef", "execv-twice", "execv-under-signals"
};

static const char *self;

static int in_sigdefault(enum path path, int number)
{
	return (path == BY_SPAWN_SIGDEF || path == BY_SETEXEC_SIGDEF) &&
	    (number == SIGUSR1 || number == SIGTTOU || number == SIGCHLD);
}

static void caught(int number)
{
	(void)number;
}

static char disposition(int number)
{
	struct sigaction old;
	if (sigaction(number, NULL, &old) != 0)
		return '?';
	if (old.sa_handler == SIG_DFL)
		return 'D';
	return old.sa_handler == SIG_IGN ? 'I' : 'C';
}

static void say(int fd, const char *text)
{
	if (write(fd, text, strlen(text)) < 0)
		_exit(3);
}

/* what the new image reports about itself: argv is "report" fd */
static int report_main(int fd)
{
	char line[512];
	size_t used = 0;
	int i;

	for (i = 0; i < SIGS; i++)
		used += snprintf(line + used, sizeof(line) - used, "%s=%c ", sigs[i].name, disposition(sigs[i].number));
	say(fd, line);
	/* whatever SIGCHLD is here: a state left over from the ignoring image would show under the default */
	pid_t child = fork();
	if (child == 0)
		_exit(0);
	int status, waited = waitpid(child, &status, 0);
	say(fd, child < 0 ? "wait=nofork " : waited == child ? "wait=reaped " : errno == ECHILD ? "wait=ECHILD " : "wait=error ");
	for (i = 0; i < SIGS; i++)
		if (sigs[i].raised && disposition(sigs[i].number) == 'I')
			raise(sigs[i].number);
	say(fd, "alive");
	return 0;
}

static void expected(enum path path, char *line, size_t size)
{
	size_t used = 0;
	int i, chld_ignored = 0;

	for (i = 0; i < SIGS; i++) {
		int ignored = sigs[i].before == IGNORED && !in_sigdefault(path, sigs[i].number);
		if (sigs[i].number == SIGCHLD)
			chld_ignored = ignored;
		used += snprintf(line + used, size - used, "%s=%c ", sigs[i].name, ignored ? 'I' : 'D');
	}
	snprintf(line + used, size - used, "wait=%s alive", chld_ignored ? "ECHILD" : "reaped");
}

/* sends the launcher an ignored signal until it and every image it started are gone, keeping what they report */
static size_t under_fire(pid_t pid, int ready, int from, char *got, size_t size)
{
	size_t used = 0;
	char byte;
	int rounds;

	if (read(ready, &byte, 1) != 1 || fcntl(from, F_SETFL, O_NONBLOCK) != 0)
		return 0;
	for (rounds = 0; rounds < 15000 && used < size - 1; rounds++) {
		ssize_t n = read(from, got + used, size - 1 - used);
		if (n == 0)
			break;
		if (n > 0)
			used += (size_t)n;
		kill(pid, SIGUSR1);
		usleep(2000);
	}
	return used;
}

/* runs in a child of the probe: sets the dispositions and starts the reporting image by one path. ready is -1, or the
 * descriptor that hears when the dispositions are set */
static void launch(enum path path, int fd, int ready)
{
	char number[16];
	char *argv[] = { (char *)self, (char *)"report", number, NULL };
	posix_spawnattr_t attr;
	sigset_t back;
	struct sigaction act;
	pid_t pid;
	int i, rc;

	snprintf(number, sizeof(number), "%d", fd);
	for (i = 0; i < SIGS; i++) {
		memset(&act, 0, sizeof(act));
		sigemptyset(&act.sa_mask);
		act.sa_handler = sigs[i].before == IGNORED ? SIG_IGN : sigs[i].before == CAUGHT ? caught : SIG_DFL;
		if (sigaction(sigs[i].number, &act, NULL) != 0)
			_exit(4);
	}

	sigemptyset(&back);
	sigaddset(&back, SIGUSR1);
	sigaddset(&back, SIGTTOU);
	sigaddset(&back, SIGCHLD);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setsigdefault(&attr, &back);

	switch (path) {
	case BY_EXEC:
		execv(self, argv);
		break;
	case BY_EXEC_UNDER_FIRE:
		say(ready, "r");
		close(ready);
		execv(self, argv);
		break;
	case BY_EXEC_TWICE:
		argv[1] = (char *)"again";
		execv(self, argv);
		break;
	case BY_SPAWN:
		if (posix_spawn(&pid, self, NULL, NULL, argv, environ) == 0)
			_exit(0);
		break;
	case BY_SPAWN_SIGDEF:
		posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
		if (posix_spawn(&pid, self, NULL, &attr, argv, environ) == 0)
			_exit(0);
		break;
	case BY_SETEXEC_SIGDEF:
		posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETEXEC);
		/* an exec that fails leaves the caller as it was */
		rc = posix_spawn(&pid, "/nonexistent/spawn-sigign", NULL, &attr, argv, environ);
		if (rc == 0 || disposition(SIGUSR1) != 'I') {
			say(fd, "a failed SETEXEC changed the caller");
			_exit(5);
		}
		raise(SIGUSR1);
		posix_spawn(&pid, self, NULL, &attr, argv, environ);
		break;
	default:
		break;
	}
	say(fd, "launch failed");
	_exit(6);
}

int main(int argc, char **argv)
{
	char got[512], want[512], failed[256] = "";
	int path;

	self = argv[0];
	if (argc == 3 && strcmp(argv[1], "report") == 0)
		return report_main(atoi(argv[2]));
	if (argc == 3 && strcmp(argv[1], "again") == 0) {
		argv[1] = (char *)"report";
		execv(self, argv);
		return 7;
	}

	for (path = 0; path < PATHS; path++) {
		int ends[2], ready[2] = { -1, -1 }, status = 0;
		size_t used = 0;
		ssize_t n;
		pid_t pid;

		if (pipe(ends) != 0 || (path == BY_EXEC_UNDER_FIRE && pipe(ready) != 0)) {
			printf("PROBE-FAIL spawn-sigign: pipe errno=%d\n", errno);
			return 1;
		}
		fflush(stdout);
		pid = fork();
		if (pid == 0) {
			close(ends[0]);
			if (ready[0] >= 0)
				close(ready[0]);
			launch((enum path)path, ends[1], ready[1]);
		}
		close(ends[1]);
		if (path == BY_EXEC_UNDER_FIRE && pid > 0) {
			close(ready[1]);
			used = under_fire(pid, ready[0], ends[0], got, sizeof(got));
			close(ready[0]);
			fcntl(ends[0], F_SETFL, 0);
		}
		/* end of file comes when the launcher and every image it started are gone */
		while (used < sizeof(got) - 1 && (n = read(ends[0], got + used, sizeof(got) - 1 - used)) != 0) {
			if (n > 0)
				used += (size_t)n;
			else if (errno != EINTR)
				break;
		}
		got[used] = '\0';
		close(ends[0]);
		waitpid(pid, &status, 0);

		expected((enum path)path, want, sizeof(want));
		printf("SSI %s got:  %s\n", path_name[path], got);
		if (pid < 0 || strcmp(got, want) != 0) {
			printf("SSI %s want: %s (launcher status 0x%x)\n", path_name[path], want, status);
			strlcat(failed, " ", sizeof(failed));
			strlcat(failed, path_name[path], sizeof(failed));
		}
		fflush(stdout);
	}

	if (failed[0]) {
		printf("PROBE-FAIL spawn-sigign:%s\n", failed);
		return 1;
	}
	printf("PROBE-OK spawn-sigign execv, posix_spawn, SETSIGDEF and SETEXEC carry ignored signals as XNU does\n");
	return 0;
}
