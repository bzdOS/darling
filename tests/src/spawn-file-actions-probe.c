/* spawn-file-actions-probe: posix_spawn does everything it was asked for or says that it did not. A fileport action
 * hands the new image the file behind the port, also when its target number is one the launch uses itself; a dead port
 * and an action of an unknown type refuse the launch; a refused launch leaves no child, no pid to wait for and no
 * descriptor; a dup2 from a closed number fails with EBADF also when the launch itself would stand on that number;
 * POSIX_SPAWN_SETEXEC reports the BSD error number, and a launch that failed leaves the session and the signal mask
 * of the caller alone; a directory is not an image; a descriptor taken from a port is close-on-exec from its first
 * moment; POSIX_SPAWN_SETSID takes effect; a persona, the driver process type and credentials are refused or done.
 * Prints SFA lines and one PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mach/mach.h>

extern char **environ;
extern int fileport_makeport(int fd, mach_port_t *port);
extern int fileport_makefd(mach_port_t port);
extern int posix_spawn_file_actions_add_fileportdup2_np(posix_spawn_file_actions_t *, mach_port_t, int);
extern int posix_spawnattr_set_persona_np(const posix_spawnattr_t *, uid_t, unsigned int);
extern int posix_spawnattr_setprocesstype_np(posix_spawnattr_t *, int);
extern int posix_spawnattr_set_uid_np(const posix_spawnattr_t *, uid_t);
extern int posix_spawnattr_set_gid_np(const posix_spawnattr_t *, gid_t);
#ifndef POSIX_SPAWN_SETEXEC
#define POSIX_SPAWN_SETEXEC 0x0040
#endif
#ifndef POSIX_SPAWN_SETSID
#define POSIX_SPAWN_SETSID 0x0400
#endif

#define FD_SCAN 256
/* a launch that hangs is given up after the first, an image that should not have started ends after the second */
#define LAUNCH_LIMIT_SECONDS 10
#define LINGER_SECONDS 30
#define RECEIVE_FORKS 300

static int cases;
static char failed[256];
static const char *self;

static void check(const char *name, int ok, long value)
{
	cases++;
	if (!ok && strlen(failed) < 200) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("SFA %s %s value=%ld\n", name, ok ? "ok" : "bad", value);
	fflush(stdout);
}

static int open_count(void)
{
	struct stat st;
	int fd, count = 0;

	for (fd = 0; fd < FD_SCAN; fd++)
		count += fstat(fd, &st) == 0;
	return count;
}

static int exit_code(int status)
{
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1000 - WTERMSIG(status);
}

static int wait_code(pid_t pid)
{
	int status = 0;

	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			return -errno;
	return exit_code(status);
}

static int no_child(void)
{
	pid_t pid = waitpid(-1, NULL, WNOHANG);

	return pid == -1 && errno == ECHILD;
}

/* START_CHILD_ROLES */
static int child_write(int argc, char **argv)
{
	int i;

	for (i = 2; i < argc; i++)
		if (write(atoi(argv[i]), argv[i], strlen(argv[i])) != (ssize_t)strlen(argv[i]))
			return 20 + i;
	return 0;
}

static int child_state(void)
{
	return getsid(0) == getpid() ? 0 : 4;
}

static int child_identity(void)
{
	return getuid() == 501 && getgid() == 502 ? 0 : 5;
}
/* END_CHILD_ROLES */

static int spawn_role(posix_spawn_file_actions_t *acts, posix_spawnattr_t *attr, char **argv, pid_t *pid)
{
	*pid = -1;
	return posix_spawn(pid, self, acts, attr, argv, environ);
}

/* two pipes go over as ports; the targets are the numbers that the next descriptors of this process would get */
static void fileports(void)
{
	posix_spawn_file_actions_t acts;
	mach_port_t port[2] = { MACH_PORT_NULL, MACH_PORT_NULL };
	int ends[2][2], target[2], i, rc, before;
	char num[2][16], buf[16];
	char *argv[] = { (char *)self, (char *)"write", num[0], num[1], NULL };
	pid_t pid;

	for (i = 0; i < 2; i++) {
		if (pipe(ends[i]) != 0 || fileport_makeport(ends[i][1], &port[i]) != 0) {
			check("fileport-setup", 0, i);
			return;
		}
	}
	close(ends[0][1]);
	close(ends[1][1]);
	target[0] = dup(0);
	target[1] = dup(0);
	close(target[0]);
	close(target[1]);
	snprintf(num[0], sizeof num[0], "%d", target[1]);
	snprintf(num[1], sizeof num[1], "%d", target[0]);

	posix_spawn_file_actions_init(&acts);
	posix_spawn_file_actions_add_fileportdup2_np(&acts, port[0], target[1]);
	posix_spawn_file_actions_add_fileportdup2_np(&acts, port[1], target[0]);
	before = open_count();
	rc = spawn_role(&acts, NULL, argv, &pid);
	check("fileport-spawn", rc == 0, rc);
	check("fileport-no-leak", open_count() == before, open_count() - before);
	posix_spawn_file_actions_destroy(&acts);
	mach_port_deallocate(mach_task_self(), port[0]);
	mach_port_deallocate(mach_task_self(), port[1]);
	if (rc == 0) {
		rc = wait_code(pid);
		check("fileport-child", rc == 0, rc);
	}
	for (i = 0; i < 2; i++) {
		/* end of file at once if nobody wrote: the child is gone and the ports are given back */
		ssize_t len = read(ends[i][0], buf, sizeof buf);
		check(i ? "fileport-second" : "fileport-first",
		    len == (ssize_t)strlen(num[i]) && memcmp(buf, num[i], (size_t)len) == 0, (long)len);
		close(ends[i][0]);
	}
}

static mach_port_t receive_port;
static volatile int receive_stop;

static void *receive_loop(void *arg)
{
	while (!receive_stop) {
		int fd = fileport_makefd(receive_port);

		if (fd >= 0)
			close(fd);
	}
	return arg;
}

/* A fileport becomes a descriptor that is close-on-exec from its first instant: another thread forks while this one
 * receives, and no child may see the file on a descriptor that its exec would keep. */
static void received_marked(void)
{
	char name[] = "/private/tmp/sfa-XXXXXX";
	struct stat file, st;
	pthread_t thread;
	int fd, i, status = 0;

	fd = mkstemp(name);
	if (fd < 0 || fstat(fd, &file) != 0 || fileport_makeport(fd, &receive_port) != 0) {
		check("received-setup", 0, errno);
		return;
	}
	unlink(name);
	close(fd);
	if (pthread_create(&thread, NULL, receive_loop, NULL) != 0) {
		check("received-thread", 0, errno);
		return;
	}
	for (i = 0; i < RECEIVE_FORKS && status == 0; i++) {
		pid_t pid = fork();

		if (pid == 0) {
			for (fd = 3; fd < FD_SCAN; fd++)
				if (fstat(fd, &st) == 0 && st.st_dev == file.st_dev && st.st_ino == file.st_ino
				    && !(fcntl(fd, F_GETFD) & FD_CLOEXEC))
					_exit(1);
			_exit(0);
		}
		status = pid < 0 ? -errno : wait_code(pid);
	}
	receive_stop = 1;
	pthread_join(thread, NULL);
	mach_port_deallocate(mach_task_self(), receive_port);
	/* value: the fork that saw an unmarked descriptor, or all of them */
	check("received-marked", status == 0, i);
}

/* the console comes from the server the same way, and only an open without O_CLOEXEC may leave it unmarked */
static void console_flags(void)
{
	int flags, fd;

	fd = open("/dev/console", O_WRONLY);
	flags = fd < 0 ? -errno : fcntl(fd, F_GETFD);
	check("console-plain", fd >= 0 && flags == 0, flags);
	close(fd);
	fd = open("/dev/console", O_WRONLY | O_CLOEXEC);
	flags = fd < 0 ? -errno : fcntl(fd, F_GETFD);
	check("console-cloexec", fd >= 0 && flags == FD_CLOEXEC, flags);
	close(fd);
}

static void refused_with(const char *name, const char *path, posix_spawn_file_actions_t *acts,
		posix_spawnattr_t *attr, int expect)
{
	char *argv[] = { (char *)self, (char *)"state", NULL };
	char label[64];
	int before = open_count(), rc;
	pid_t pid = -1;

	rc = posix_spawn(&pid, path, acts, attr, argv, environ);
	check(name, rc == expect, rc);
	if (rc == 0)
		wait_code(pid);
	snprintf(label, sizeof label, "%s-no-child", name);
	check(label, no_child(), errno);
	snprintf(label, sizeof label, "%s-no-leak", name);
	check(label, open_count() == before, open_count() - before);
}

static void refused(const char *name, const char *path, posix_spawn_file_actions_t *acts, int expect)
{
	refused_with(name, path, acts, NULL, expect);
}

/* A persona and the driver process type are for holders of entitlements, credentials are for the superuser and go to
 * a new process only: each is done or refused, and a refused launch has made nothing. */
static void restricted_attributes(void)
{
	char *argv[] = { (char *)self, (char *)"identity", NULL };
	posix_spawnattr_t attr;
	pid_t pid, child;
	int rc, code;

	posix_spawnattr_init(&attr);
	posix_spawnattr_set_persona_np(&attr, 99, 0);
	refused_with("persona", self, NULL, &attr, EPERM);
	posix_spawnattr_destroy(&attr);

	posix_spawnattr_init(&attr);
	posix_spawnattr_setprocesstype_np(&attr, 0x700);
	refused_with("driver-type", self, NULL, &attr, EPERM);
	posix_spawnattr_destroy(&attr);

	posix_spawnattr_init(&attr);
	posix_spawnattr_set_uid_np(&attr, 501);
	posix_spawnattr_set_gid_np(&attr, 502);
	if (getuid() != 0) {
		refused_with("credentials", self, NULL, &attr, EPERM);
		posix_spawnattr_destroy(&attr);
		return;
	}
	rc = spawn_role(NULL, &attr, argv, &pid);
	check("credentials-spawn", rc == 0, rc);
	if (rc == 0) {
		code = wait_code(pid);
		check("credentials", code == 0, code);
	}
	check("credentials-caller-unchanged", getuid() == 0, getuid());

	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC);
	child = fork();
	if (child == 0) {
		rc = posix_spawn(&pid, self, NULL, &attr, argv, environ);
		_exit(rc == ENOTSUP && getuid() == 0 ? 0 : 100 + rc);
	}
	code = wait_code(child);
	check("setexec-credentials", code == 0, code);
	posix_spawnattr_destroy(&attr);
}

static void refusals(void)
{
	posix_spawn_file_actions_t acts;
	mach_port_t receive = MACH_PORT_NULL;

	refused("missing-file", "/tmp/no-such-image", NULL, ENOENT);

	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &receive);
	mach_port_insert_right(mach_task_self(), receive, receive, MACH_MSG_TYPE_MAKE_SEND);
	posix_spawn_file_actions_init(&acts);
	posix_spawn_file_actions_add_fileportdup2_np(&acts, receive, 200);
	refused("not-a-fileport", self, &acts, EINVAL);
	posix_spawn_file_actions_destroy(&acts);
	mach_port_destroy(mach_task_self(), receive);

	/* no call makes such an action: libc's list starts with two counters, then the type of the first action */
	posix_spawn_file_actions_init(&acts);
	posix_spawn_file_actions_addclose(&acts, 200);
	((int *)acts)[2] = 99;
	refused("unknown-action", self, &acts, EINVAL);
	posix_spawn_file_actions_destroy(&acts);
}

/* The channel of the launch stands on 3 and 4 when only 0-2 are open, and the action duplicates the closed 3 onto 4.
 * A channel that moves under that source ends up in the new image and posix_spawn waits for the image to end, so the
 * image lingers and the launch runs in a helper with a time limit. */
static void closed_source(void)
{
	posix_spawn_file_actions_t acts;
	char *argv[] = { (char *)self, (char *)"linger", NULL };
	struct stat st;
	pid_t helper, pid, got = 0;
	int status = 0, tick;

	posix_spawn_file_actions_init(&acts);
	posix_spawn_file_actions_adddup2(&acts, 3, 4);
	helper = fork();
	if (helper == 0) {
		/* a group of its own: whatever hangs goes away together */
		setpgid(0, 0);
		close(3);
		close(4);
		if (fstat(3, &st) == 0 || fstat(4, &st) == 0)
			_exit(200);
		_exit(posix_spawn(&pid, self, &acts, NULL, argv, environ));
	}
	posix_spawn_file_actions_destroy(&acts);
	if (helper < 0) {
		check("dup2-closed-source", 0, -errno);
		return;
	}
	for (tick = 0; tick < LAUNCH_LIMIT_SECONDS * 100 && got == 0; tick++) {
		got = waitpid(helper, &status, WNOHANG);
		if (got == 0)
			usleep(10000);
	}
	if (got == 0) {
		kill(-helper, SIGKILL);
		kill(helper, SIGKILL);
		wait_code(helper);
		check("dup2-closed-source-returns", 0, LAUNCH_LIMIT_SECONDS);
		return;
	}
	check("dup2-closed-source", got == helper && exit_code(status) == EBADF, exit_code(status));
}

/* ENAMETOOLONG is 63 here and another number on the host, and 63 is another error there */
static void setexec_error(void)
{
	static char path[600] = "/tmp/";
	pid_t child;

	memset(path + 5, 'x', sizeof path - 6);
	child = fork();
	if (child == 0) {
		char *argv[] = { (char *)self, (char *)"state", NULL };
		posix_spawnattr_t attr;
		pid_t pid;

		posix_spawnattr_init(&attr);
		posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC);
		_exit(posix_spawn(&pid, path, NULL, &attr, argv, environ));
	}
	int code = wait_code(child);
	check("setexec-errno", code == ENAMETOOLONG, code);
}

/* XNU executes regular files only. SETEXEC keeps the caller, so what the attempt opened has to be closed again. */
static void directory_image(void)
{
	pid_t child;

	refused("directory-image", "/private/tmp", NULL, EACCES);
	child = fork();
	if (child == 0) {
		char *argv[] = { (char *)self, (char *)"state", NULL };
		posix_spawnattr_t attr;
		int before = open_count(), rc;
		pid_t pid;

		posix_spawnattr_init(&attr);
		posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC);
		rc = posix_spawn(&pid, "/private/tmp", NULL, &attr, argv, environ);
		_exit(open_count() == before ? rc : 100);
	}
	int code = wait_code(child);
	check("setexec-directory", code == EACCES, code);
}

static int sigusr2_blocked(void)
{
	sigset_t now;

	sigemptyset(&now);
	sigprocmask(SIG_BLOCK, NULL, &now);
	return sigismember(&now, SIGUSR2);
}

/* XNU changes what the process is only after the file actions, and masks the new image only: the caller of SETEXEC
 * whose launch failed is in the session and has the mask it had. Runs in a child of its own. */
static int setexec_failure(short flags, const char *path, int failing_action, int expect)
{
	posix_spawn_file_actions_t acts;
	posix_spawnattr_t attr;
	sigset_t mask;
	char *argv[] = { (char *)self, (char *)"state", NULL };
	pid_t pid;
	int rc;

	sigemptyset(&mask);
	sigprocmask(SIG_SETMASK, &mask, NULL);
	sigaddset(&mask, SIGUSR2);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setsigmask(&attr, &mask);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC | POSIX_SPAWN_SETSIGMASK | flags);
	posix_spawn_file_actions_init(&acts);
	if (failing_action) {
		close(200);
		posix_spawn_file_actions_adddup2(&acts, 200, 201);
	}
	rc = posix_spawn(&pid, path, &acts, &attr, argv, environ);
	if (rc != expect)
		return 100 + rc;
	if (getsid(0) == getpid())
		return 2;
	return sigusr2_blocked() ? 3 : 0;
}

static void setexec_untouched(void)
{
	pid_t child;
	int code;

	child = fork();
	if (child == 0)
		_exit(setexec_failure(POSIX_SPAWN_SETSID, self, 1, EBADF));
	code = wait_code(child);
	check("setexec-action-fails", code == 0, code);

	child = fork();
	if (child == 0)
		_exit(setexec_failure(0, "/tmp/no-such-image", 0, ENOENT));
	code = wait_code(child);
	check("setexec-image-fails", code == 0, code);
}

static void attributes(void)
{
	char *argv[] = { (char *)self, (char *)"state", NULL };
	posix_spawnattr_t attr;
	pid_t pid;
	int rc;

	posix_spawnattr_init(&attr);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
	rc = spawn_role(NULL, &attr, argv, &pid);
	check("attributes-spawn", rc == 0, rc);
	posix_spawnattr_destroy(&attr);
	if (rc != 0)
		return;
	rc = wait_code(pid);
	check("setsid", rc == 0, rc);
}

int main(int argc, char **argv)
{
	self = argv[0];
	if (argc > 1 && strcmp(argv[1], "write") == 0)
		return child_write(argc, argv);
	if (argc > 1 && strcmp(argv[1], "state") == 0)
		return child_state();
	if (argc > 1 && strcmp(argv[1], "identity") == 0)
		return child_identity();
	if (argc > 1 && strcmp(argv[1], "linger") == 0) {
		sleep(LINGER_SECONDS);
		return 0;
	}

	fileports();
	received_marked();
	console_flags();
	refusals();
	closed_source();
	setexec_error();
	setexec_untouched();
	directory_image();
	attributes();
	restricted_attributes();
	if (failed[0])
		printf("PROBE-FAIL spawn-file-actions:%s\n", failed);
	else
		printf("PROBE-OK spawn-file-actions: %d cases\n", cases);
	fflush(stdout);
	return failed[0] != 0;
}
