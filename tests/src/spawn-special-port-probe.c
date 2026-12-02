/* spawn-special-port-probe: posix_spawnattr_setspecialport_np(TASK_BOOTSTRAP_PORT)
 * in the parent returns 0, but the child reads bootstrap_port=0 via
 * task_get_special_port(TASK_BOOTSTRAP_PORT). The special port is lost across
 * spawn because darling does not implement the task_set_special_port /
 * task_get_special_port Mach traps. Prints SSP lines and a final
 * "SSP RESULT pass|fail ..." line. Exit 0 on pass, 1 otherwise. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <errno.h>
#include <spawn.h>
typedef unsigned int mp_t;
extern char **environ;
extern mp_t mach_task_self_;
extern mp_t bootstrap_port;
extern int task_get_special_port(mp_t, int, mp_t *);
extern int posix_spawnattr_setspecialport_np(posix_spawnattr_t *, int, int);
extern const char *mach_error_string(int);
#define TASK_BOOTSTRAP_PORT 4
#define MACH_PORT_NULL 0
static const char *kind(mp_t p)
{
	if (p == 0) return "NULL";
	if (p == (mp_t)-1) return "DEAD_NAME(-1)";
	return "live";
}
int child_main(void)
{
	mp_t cbp = 0;
	int kr = task_get_special_port(mach_task_self_, TASK_BOOTSTRAP_PORT, &cbp);
	printf("SSP child task_get_special_port kr=%d port=0x%x state=%s global=0x%x\n",
	       kr, cbp, kind(cbp), bootstrap_port);
	fflush(stdout);
	return (cbp == 0) ? 0 : 1;
}
int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "child") == 0)
		return child_main();

	pid_t parent_pid = getpid();
	mp_t bp = 0;
	int kr = task_get_special_port(mach_task_self_, TASK_BOOTSTRAP_PORT, &bp);
	printf("SSP parent pid=%d task_get_special_port kr=%d port=0x%x state=%s global=0x%x\n",
	       (int)parent_pid, kr, bp, kind(bp), bootstrap_port);
	fflush(stdout);

	posix_spawnattr_t attr;
	posix_spawnattr_init(&attr);
	int setkr = posix_spawnattr_setspecialport_np(&attr, bp, TASK_BOOTSTRAP_PORT);
	printf("SSP parent posix_spawnattr_setspecialport_np kr=%d port=0x%x which=%d\n",
	       setkr, bp, TASK_BOOTSTRAP_PORT);
	fflush(stdout);

	pid_t cpid;
	char *child_argv[] = { argv[0], (char *)"child", NULL };
	int sprc = posix_spawn(&cpid, argv[0], NULL, &attr, child_argv, environ);
	printf("SSP parent posix_spawn kr=%d child_pid=%d\n", sprc, (int)cpid);
	fflush(stdout);

	posix_spawnattr_destroy(&attr);

	int status = 0;
	while (waitpid(cpid, &status, 0) < 0) {
		if (errno == EINTR) continue;
		printf("SSP parent waitpid failed errno=%d\n", errno);
		printf("SSP RESULT fail waitpid\n");
		return 1;
	}
	int exited = WIFEXITED(status);
	int code = exited ? WEXITSTATUS(status) : -1;
	printf("SSP parent child_pid=%d exited=%s code=%d raw=0x%x\n",
	       (int)cpid, exited ? "yes" : "no", code, status);
	if (exited && code == 0)
		printf("SSP RESULT pass child_bootstrap_port=0 (special port lost)\n");
	else
		printf("SSP RESULT fail child_code=%d\n", code);
	fflush(stdout);
	return (exited && code == 0) ? 0 : 1;
}
