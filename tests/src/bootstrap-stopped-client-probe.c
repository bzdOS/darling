/* bootstrap-stopped-client-probe.c - the name server of a guest without launchd is a process of its own, not a thread
 * of the first process and not a child that process would find.
 *   child     waitpid(-1) of the process that had the server started finds nothing
 *   stopped   an exec'd process stops the client that had the server started, as a crash handler does before it reads
 *             the client's memory, and then uses names: bootstrap_look_up, notify_register_check and localtime_r answer
 *             while the client is stopped. With the server inside the client both sides wait forever
 *   reuse     a name whose owner has ended is unknown, and anybody may register it
 *   own       a process without a bootstrap port gets a server of its own, which ends with the last process that could
 *             ask it, while the first server goes on
 * Run with DYLD_INSERT_LIBRARIES=/usr/lib/darling-bootstrap.dylib.
 * Output: BSC-F lines for checks which failed, then  PROBE-OK bootstrap-stopped-client-probe ...  or  PROBE-FAIL ...  */
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <notify.h>
#include <pthread.h>
#include <servers/bootstrap.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SERVER "/darling-bootstrapd"
#define ANSWER_S 8
#define END_S 10
#define TICK_US 10000

static int checks, failed;
static char first[64], self[MAXPATHLEN];

#define CHECK(what, cond) check((cond) != 0, what, __LINE__)

static int check(int ok, const char *what, int line)
{
	int err = errno;

	checks++;
	if (ok)
		return 1;
	if (!failed++)
		strlcpy(first, what, sizeof first);
	printf("BSC-F %s line=%d errno=%d\n", what, line, err);
	fflush(stdout);
	return 0;
}

static void on_hang(int sig)
{
	static const char line[] = "PROBE-FAIL timeout bootstrap-stopped-client-probe hang\n";

	(void)sig;
	write(1, line, sizeof line - 1);
	_exit(1);
}

/* the port of this process, not the one a forked parent left in the variable */
static mach_port_t names(void)
{
	mach_port_t port = MACH_PORT_NULL;

	task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &port);
	return port;
}

static int wait_status(pid_t pid)
{
	int status = -1;

	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : 256 + WTERMSIG(status);
}

/* A second image of this program. The environment goes with it, the inserted library included. */
static void second_image(const char *role, const char *a, const char *b, const char *c)
{
	execl(self, self, role, a, b, c, (char *)0);
	printf("BSC-F execl %s errno=%d\n", role, errno);
	fflush(stdout);
	_exit(99);
}

/* START_STOPPED */
static mach_port_t client;
static const char *volatile step = "";

/* the client goes on in the end, so that a server which stopped with it still gives a verdict */
static void *end_of_patience(void *unused)
{
	sleep(ANSWER_S);
	printf("BSC-F stopped: %s gave no answer in %d s while the client was stopped\n", step, ANSWER_S);
	fflush(stdout);
	task_resume(client);
	_exit(1);
	return NULL;
}

static int ticks(int fd)
{
	char room[4096];
	ssize_t n;
	int all = 0;

	while ((n = read(fd, room, sizeof room)) > 0)
		all += n;
	return all;
}

/* argv: pid of the client, a name it serves, the end of the pipe the client writes to all the time */
static int stopper(pid_t pid, const char *name, int fd)
{
	mach_port_t found = MACH_PORT_NULL;
	kern_return_t kr;
	pthread_t watch;
	struct tm local;
	time_t now = time(NULL);
	int token = 0, i;

	if (!CHECK("task_for_pid of the client", task_for_pid(mach_task_self(), pid, &client) == KERN_SUCCESS))
		return 1;
	for (i = 0; i < 200 && ticks(fd) == 0; i++)
		usleep(TICK_US);
	CHECK("the client runs before it is stopped", i < 200);
	pthread_create(&watch, NULL, end_of_patience, NULL);
	if (!CHECK("task_suspend of the client", task_suspend(client) == KERN_SUCCESS))
		return 1;
	ticks(fd);
	usleep(20 * TICK_US);
	CHECK("the client is stopped", ticks(fd) == 0);

	step = "bootstrap_look_up";
	kr = bootstrap_look_up(bootstrap_port, (char *)name, &found);
	CHECK("bootstrap_look_up of a name the stopped client serves", kr == KERN_SUCCESS && MACH_PORT_VALID(found));
	kr = bootstrap_look_up(bootstrap_port, "bootstrap-stopped-client-probe.nobody", &found);
	CHECK("bootstrap_look_up of a name nobody serves", kr == BOOTSTRAP_UNKNOWN_SERVICE);
	step = "notify_register_check";
	CHECK("notify_register_check", notify_register_check("bootstrap-stopped-client-probe.note", &token) == NOTIFY_STATUS_OK);
	step = "localtime_r";
	CHECK("localtime_r", localtime_r(&now, &local) == &local);

	CHECK("the client is stopped to the end", ticks(fd) == 0);
	CHECK("task_resume of the client", task_resume(client) == KERN_SUCCESS);
	for (i = 0; i < 200 && ticks(fd) == 0; i++)
		usleep(TICK_US);
	CHECK("the client goes on", i < 200);
	return failed != 0;
}

static void *tick(void *arg)
{
	int fd = *(int *)arg;

	for (;;) {
		write(fd, ".", 1);
		usleep(TICK_US);
	}
	return NULL;
}

static void check_stopped(void)
{
	static int ends[2];
	mach_port_t mine = MACH_PORT_NULL;
	char name[64], pid[16], fd[16];
	pthread_t ticker;
	pid_t child;

	snprintf(name, sizeof name, "bootstrap-stopped-client-probe.%d", getpid());
	snprintf(pid, sizeof pid, "%d", getpid());
	CHECK("bootstrap_check_in", bootstrap_check_in(names(), name, &mine) == KERN_SUCCESS && MACH_PORT_VALID(mine));
	if (!CHECK("pipe", pipe(ends) == 0))
		return;
	fcntl(ends[0], F_SETFL, O_NONBLOCK);
	fcntl(ends[1], F_SETFL, O_NONBLOCK);
	pthread_create(&ticker, NULL, tick, &ends[1]);
	snprintf(fd, sizeof fd, "%d", ends[0]);
	if ((child = fork()) == 0)
		second_image("stopper", pid, name, fd);
	CHECK("names answer while the client is stopped", child > 0 && wait_status(child) == 0);
}
/* END_STOPPED */

/* START_REUSE */
static void check_reuse(void)
{
	mach_port_t found = MACH_PORT_NULL, port = MACH_PORT_NULL;
	kern_return_t kr = KERN_SUCCESS;
	char name[80];
	pid_t child;
	int i;

	snprintf(name, sizeof name, "bootstrap-stopped-client-probe.%d.owner", getpid());
	if ((child = fork()) == 0)
		_exit(bootstrap_check_in(names(), name, &port) == KERN_SUCCESS ? 0 : 1);
	CHECK("a child registers a name", child > 0 && wait_status(child) == 0);
	/* the server learns of the end of the owner a little after waitpid() does */
	for (i = 0; i < END_S * 20; i++) {
		if ((kr = bootstrap_look_up(names(), name, &found)) == BOOTSTRAP_UNKNOWN_SERVICE)
			break;
		usleep(50000);
	}
	CHECK("the name of an ended owner is unknown", kr == BOOTSTRAP_UNKNOWN_SERVICE);
	CHECK("the name of an ended owner is free", bootstrap_check_in(names(), name, &port) == KERN_SUCCESS);
	CHECK("a served name is not free", bootstrap_check_in(names(), name, &found) == BOOTSTRAP_NAME_IN_USE);
	CHECK("the new owner is found", bootstrap_look_up(names(), name, &found) == KERN_SUCCESS && found == port);
}
/* END_REUSE */

/* START_OWN */
/* the name servers of this guest */
static int servers(pid_t *pids, int most)
{
	static struct kinfo_proc list[1024];
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 }, n = 0;
	size_t size = sizeof list, i;

	if (sysctl(mib, 4, list, &size, NULL, 0) != 0)
		return -1;
	for (i = 0; i < size / sizeof *list; i++) {
		char path[PROC_PIDPATHINFO_MAXSIZE];
		pid_t pid = list[i].kp_proc.p_pid;
		int length = proc_pidpath(pid, path, sizeof path);

		if (length < (int)sizeof SERVER || strncmp(path + length - (sizeof SERVER - 1), SERVER, sizeof SERVER - 1) != 0)
			continue;
		if (n < most)
			pids[n] = pid;
		n++;
	}
	return n;
}

static int among(pid_t pid, const pid_t *pids, int n)
{
	while (n-- > 0)
		if (pids[n] == pid)
			return 1;
	return 0;
}

/* argv: a name, a descriptor to answer on, a descriptor whose end means "exit" */
static int own(const char *name, int answer, int go)
{
	mach_port_t port = MACH_PORT_NULL, found = MACH_PORT_NULL;
	char c;

	CHECK("own: a server for a process without a bootstrap port", MACH_PORT_VALID(names()) && bootstrap_port == names());
	CHECK("own: the server is not a child", waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
	CHECK("own: bootstrap_check_in", bootstrap_check_in(bootstrap_port, name, &port) == KERN_SUCCESS);
	CHECK("own: bootstrap_look_up", bootstrap_look_up(bootstrap_port, (char *)name, &found) == KERN_SUCCESS && found == port);
	write(answer, failed ? "f" : "k", 1);
	while (read(go, &c, 1) < 0 && errno == EINTR)
		continue;
	return failed != 0;
}

static void check_own(void)
{
	enum { MOST = 32 };
	pid_t before[MOST], after[MOST], child, new_server = 0;
	mach_port_t found = MACH_PORT_NULL;
	int answer[2], go[2], old, now, i, more = 0;
	char name[80], a[16], g[16], c = 0;

	snprintf(name, sizeof name, "bootstrap-stopped-client-probe.%d.own", getpid());
	old = servers(before, MOST);
	CHECK("own: the server of this process is listed", old >= 1 && old <= MOST);
	if (!CHECK("own: pipe", pipe(answer) == 0 && pipe(go) == 0))
		return;
	snprintf(a, sizeof a, "%d", answer[1]);
	snprintf(g, sizeof g, "%d", go[0]);
	if ((child = fork()) == 0) {
		close(go[1]);
		close(answer[0]);
		if (task_set_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, MACH_PORT_NULL) != KERN_SUCCESS)
			_exit(98);
		second_image("own", name, a, g);
	}
	close(answer[1]);
	close(go[0]);
	while (read(answer[0], &c, 1) < 0 && errno == EINTR)
		continue;
	CHECK("own: names work with the second server", c == 'k');
	CHECK("own: the first server does not know them",
	      bootstrap_look_up(names(), name, &found) == BOOTSTRAP_UNKNOWN_SERVICE);
	now = servers(after, MOST);
	for (i = 0; i < now && i < MOST; i++)
		if (!among(after[i], before, old)) {
			new_server = after[i];
			more++;
		}
	CHECK("own: one more server", more == 1);
	close(go[1]);
	CHECK("own: the client exits", child > 0 && wait_status(child) == 0);
	for (i = 0; i < END_S * 20; i++) {
		now = servers(after, MOST);
		if (now >= 0 && !among(new_server, after, now < MOST ? now : MOST))
			break;
		usleep(50000);
	}
	CHECK("own: the second server ends with its last client", new_server != 0 && i < END_S * 20);
	CHECK("own: the first server goes on", bootstrap_check_in(names(), name, &found) == KERN_SUCCESS);
}
/* END_OWN */

int main(int argc, char **argv)
{
	uint32_t size = sizeof self;

	signal(SIGALRM, on_hang);
	alarm(50);
	if (argc == 5 && strcmp(argv[1], "stopper") == 0)
		return stopper(atoi(argv[2]), argv[3], atoi(argv[4]));
	if (argc == 5 && strcmp(argv[1], "own") == 0)
		return own(argv[2], atoi(argv[3]), atoi(argv[4]));

	errno = 0;
	CHECK("no child nobody asked for", waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
	CHECK("a bootstrap port", MACH_PORT_VALID(names()));
	if (_NSGetExecutablePath(self, &size) != 0)
		strlcpy(self, argv[0], sizeof self);
	check_stopped();
	check_reuse();
	check_own();
	if (failed)
		printf("PROBE-FAIL bootstrap-stopped-client-probe failed=%d first=%s\n", failed, first);
	else
		printf("PROBE-OK bootstrap-stopped-client-probe checks=%d\n", checks);
	return failed != 0;
}
