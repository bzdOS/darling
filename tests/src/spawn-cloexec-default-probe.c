/* spawn-cloexec-default-probe: posix_spawn with POSIX_SPAWN_CLOEXEC_DEFAULT hands the new image only the descriptors
 * that the file actions name, whatever their numbers: not a plain one, not one above 4096, not the number 1023, not
 * the descriptor that an open action went through, and the launch takes no walk over the descriptor range. The call
 * must also return at the exec, not when the new image ends, when a file action lands on its error pipe. Runs once
 * forking and once with POSIX_SPAWN_SETEXEC. Prints SCD lines and one PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;
extern int posix_spawn_file_actions_addinherit_np(posix_spawn_file_actions_t *, int);
#ifndef POSIX_SPAWN_CLOEXEC_DEFAULT
#define POSIX_SPAWN_CLOEXEC_DEFAULT 0x4000
#endif
#ifndef POSIX_SPAWN_SETEXEC
#define POSIX_SPAWN_SETEXEC 0x0040
#endif

#define FD_PLAIN         100  /* no close-on-exec: must not survive */
#define FD_INHERIT       101  /* close-on-exec, named by an inherit action: must survive */
#define FD_INHERIT_PLAIN 102  /* no close-on-exec, named by an inherit action */
#define FD_DUP_TARGET    103
#define FD_OPEN_TARGET   104
#define FD_UNIX_1023     1023 /* must not survive */
#define FD_HIGH          5000 /* must not survive */
#define SCAN_LIMIT       8192
#define CHILD_SLEEP_MS   3000
#define SPAWN_LIMIT_MS   1500

#define BAD_SURVIVED 1
#define BAD_SOURCE   2
#define BAD_TEMP     4
#define BAD_MISSING  8
#define BAD_BASE     10

struct mark { char path[64]; int fd; struct stat st; };
static struct mark closed_mark, kept_mark, open_mark;

static long long now_ms(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static int same(const struct stat *a, unsigned long long dev, unsigned long long ino)
{
	return (unsigned long long)a->st_dev == dev && (unsigned long long)a->st_ino == ino;
}

/* argv: child closed_dev closed_ino kept_dev kept_ino open_dev open_ino sleep_ms */
static int child_main(char **argv)
{
	unsigned long long id[6];
	int i, fd, bad = 0, have = 0;
	for (i = 0; i < 6; i++)
		id[i] = strtoull(argv[2 + i], NULL, 10);
	/* fstat and not fcntl: it is no cancellation point, so the scan costs no server call per number */
	for (fd = 0; fd < SCAN_LIMIT; fd++) {
		struct stat st;
		if (fstat(fd, &st) != 0)
			continue;
		if (same(&st, id[0], id[1])) {
			printf("SCD child leak fd=%d (not named by any action)\n", fd);
			bad |= BAD_SURVIVED;
		} else if (same(&st, id[2], id[3])) {
			if (fd == FD_INHERIT)
				have |= 1;
			else if (fd == FD_INHERIT_PLAIN)
				have |= 2;
			else if (fd == FD_DUP_TARGET)
				have |= 4;
			else {
				printf("SCD child leak fd=%d (source of a dup2 action)\n", fd);
				bad |= BAD_SOURCE;
			}
		} else if (same(&st, id[4], id[5])) {
			if (fd == FD_OPEN_TARGET)
				have |= 8;
			else {
				printf("SCD child leak fd=%d (descriptor an open action went through)\n", fd);
				bad |= BAD_TEMP;
			}
		}
	}
	if (have != 15) {
		printf("SCD child missing inherit=%d inherit_plain=%d dup2=%d open=%d\n",
		    !(have & 1), !(have & 2), !(have & 4), !(have & 8));
		bad |= BAD_MISSING;
	}
	printf("SCD child checked bad=%d\n", bad);
	fflush(stdout);
	usleep((useconds_t)atoi(argv[8]) * 1000);
	return bad ? BAD_BASE + bad : 0;
}

static int fail(const char *what)
{
	printf("PROBE-FAIL spawn-cloexec-default %s errno=%d\n", what, errno);
	fflush(stdout);
	return 1;
}

static int make_mark(struct mark *m, const char *tag)
{
	snprintf(m->path, sizeof(m->path), "/tmp/scd-%s.XXXXXX", tag);
	m->fd = mkstemp(m->path);
	return m->fd >= 0 && fstat(m->fd, &m->st) == 0;
}

/* Puts a copy of fd at exactly the number to, which must be free: the runtime keeps descriptors of its own. */
static int place(int fd, int to)
{
	struct stat st;
	if (fstat(to, &st) == 0) {
		errno = EEXIST;
		return 0;
	}
	return dup2(fd, to) == to;
}

static int spawn_child(const char *self, short flags, int errpipe_target, int devnull, int sleep_ms, pid_t *pid)
{
	posix_spawn_file_actions_t acts;
	posix_spawnattr_t attr;
	char num[7][32];
	char *argv[10];
	struct stat st;
	int i, rc;

	snprintf(num[0], 32, "%llu", (unsigned long long)closed_mark.st.st_dev);
	snprintf(num[1], 32, "%llu", (unsigned long long)closed_mark.st.st_ino);
	snprintf(num[2], 32, "%llu", (unsigned long long)kept_mark.st.st_dev);
	snprintf(num[3], 32, "%llu", (unsigned long long)kept_mark.st.st_ino);
	snprintf(num[4], 32, "%llu", (unsigned long long)open_mark.st.st_dev);
	snprintf(num[5], 32, "%llu", (unsigned long long)open_mark.st.st_ino);
	snprintf(num[6], 32, "%d", sleep_ms);
	argv[0] = (char *)self;
	argv[1] = (char *)"child";
	for (i = 0; i < 7; i++)
		argv[2 + i] = num[i];
	argv[9] = NULL;

	posix_spawn_file_actions_init(&acts);
	posix_spawnattr_init(&attr);
	posix_spawnattr_setflags(&attr, flags);
	for (i = 0; i < 3; i++)
		if (fstat(i, &st) == 0)
			posix_spawn_file_actions_addinherit_np(&acts, i);
	posix_spawn_file_actions_addinherit_np(&acts, FD_INHERIT);
	posix_spawn_file_actions_addinherit_np(&acts, FD_INHERIT_PLAIN);
	posix_spawn_file_actions_adddup2(&acts, kept_mark.fd, FD_DUP_TARGET);
	posix_spawn_file_actions_addopen(&acts, FD_OPEN_TARGET, open_mark.path, O_RDONLY, 0);
	if (errpipe_target >= 0)
		posix_spawn_file_actions_adddup2(&acts, devnull, errpipe_target);

	rc = posix_spawn(pid, self, &acts, &attr, argv, environ);

	posix_spawn_file_actions_destroy(&acts);
	posix_spawnattr_destroy(&attr);
	return rc;
}

static int wait_code(pid_t pid)
{
	int status = 0;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1000 - WTERMSIG(status);
}

int main(int argc, char **argv)
{
	struct rlimit lim;
	int devnull, ends[2], rc, code, setexec_code;
	long long start, spent;
	pid_t pid = -1;

	if (argc == 9 && strcmp(argv[1], "child") == 0)
		return child_main(argv);

	if (getrlimit(RLIMIT_NOFILE, &lim) != 0)
		return fail("getrlimit");
	if (lim.rlim_cur <= FD_HIGH) {
		lim.rlim_cur = SCAN_LIMIT;
		if (setrlimit(RLIMIT_NOFILE, &lim) != 0)
			return fail("setrlimit");
	}
	if (!make_mark(&closed_mark, "closed") || !make_mark(&kept_mark, "kept") || !make_mark(&open_mark, "open"))
		return fail("marker files");
	/* the open action must be the only way to this file in the new image */
	close(open_mark.fd);
	devnull = open("/dev/null", O_RDWR);
	if (devnull < 0)
		return fail("/dev/null");
	if (!place(closed_mark.fd, FD_PLAIN) || !place(closed_mark.fd, FD_HIGH) ||
	    !place(closed_mark.fd, FD_UNIX_1023) || !place(kept_mark.fd, FD_INHERIT) ||
	    !place(kept_mark.fd, FD_INHERIT_PLAIN))
		return fail("descriptor setup");
	if (fcntl(FD_INHERIT, F_SETFD, FD_CLOEXEC) != 0)
		return fail("F_SETFD");

	/* posix_spawn takes the two lowest free numbers for its error pipe: aim a dup2 action at the writing one */
	if (pipe(ends) != 0)
		return fail("pipe");
	close(ends[0]);
	close(ends[1]);
	printf("SCD error pipe expected at %d,%d\n", ends[0], ends[1]);
	fflush(stdout);

	start = now_ms();
	rc = spawn_child(argv[0], POSIX_SPAWN_CLOEXEC_DEFAULT, ends[1], devnull, CHILD_SLEEP_MS, &pid);
	spent = now_ms() - start;
	printf("SCD posix_spawn rc=%d pid=%d spawn_ms=%lld\n", rc, (int)pid, spent);
	fflush(stdout);
	if (rc != 0) {
		errno = rc;
		return fail("posix_spawn");
	}
	code = wait_code(pid);
	printf("SCD child exit=%d\n", code);
	fflush(stdout);

	/* the same without a fork: the calling process becomes the new image */
	pid = fork();
	if (pid < 0)
		return fail("fork");
	if (pid == 0) {
		pid_t unused;
		rc = spawn_child(argv[0], POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETEXEC, -1, devnull, 0, &unused);
		printf("SCD setexec returned rc=%d\n", rc);
		fflush(stdout);
		_exit(2);
	}
	setexec_code = wait_code(pid);
	printf("SCD setexec child exit=%d\n", setexec_code);

	unlink(closed_mark.path);
	unlink(kept_mark.path);
	unlink(open_mark.path);

	if (code == 0 && setexec_code == 0 && spent < SPAWN_LIMIT_MS)
		printf("PROBE-OK spawn-cloexec-default spawn_ms=%lld\n", spent);
	else
		printf("PROBE-FAIL spawn-cloexec-default spawn_ms=%lld limit_ms=%d child=%d setexec=%d\n",
		    spent, SPAWN_LIMIT_MS, code, setexec_code);
	fflush(stdout);
	return !(code == 0 && setexec_code == 0 && spent < SPAWN_LIMIT_MS);
}
