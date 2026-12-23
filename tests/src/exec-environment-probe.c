/* exec-environment-probe: a program runs whatever environment and arguments it is given, and sees exactly those. XNU
 * keeps nothing it needs in either, so an empty environment, one with only the program's own variables, the inherited
 * one and an empty argv all start it. The child reports through a pipe: argc, its argv[0], its variables and that it can
 * open a file of the guest's root by its path. One PROBE-OK / PROBE-FAIL line. */
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <mach-o/dyld.h>

#define NAME "exec-environment"
#define OPENED "/usr/lib/dyld"
#define REPORT "REPORT_FD="

extern char** environ;

static int failures;
static int cases;
static char report_variable[32]; /* tells the child which has no arguments where to report */

/* START_REPORT_FROM_CHILD */
static int report(int fd_out, int argc, char** argv) {
	char line[1200];
	int variables = 0, hidden = 0, length;
	int fd = open(OPENED, O_RDONLY);

	for (char** e = environ; *e != NULL; e++) {
		variables++;
		if (strncmp(*e, "__mldr", 6) == 0)
			hidden++;
	}
	length = snprintf(line, sizeof(line), "argc=%d argv0=%s own=%s hidden=%d open=%d variables=%d\n", argc, argc > 0 ? argv[0] : "-",
		getenv("OWN") == NULL ? "-" : getenv("OWN"), hidden, fd >= 0 ? 0 : errno, variables);
	return write(fd_out, line, (size_t)length) == length ? 0 : 3;
}
/* END_REPORT_FROM_CHILD */

/* START_CASE */
enum how { EXECVE, SPAWN };

static void one_case(const char* name, enum how how, const char* path, char** environment, int with_arguments) {
	char fd_text[16], got[1200] = "", want[160];
	char* arguments[] = { (char*)"exec-environment-child", (char*)"--report", fd_text, NULL };
	char* no_arguments[] = { NULL };
	char** child_argv = with_arguments ? arguments : no_arguments;
	const char* own = "-";
	int variables = 0;
	int ends[2], status = 0, error = 0;
	pid_t pid = -1;
	ssize_t length = 0, n;

	cases++;
	if (pipe(ends) != 0) {
		printf("%s: failed: %s: pipe errno %d\n", NAME, name, errno);
		failures++;
		return;
	}
	snprintf(fd_text, sizeof(fd_text), "%d", ends[1]);
	snprintf(report_variable, sizeof(report_variable), REPORT "%d", ends[1]);
	for (char** e = environment; *e != NULL; e++) {
		variables++;
		if (strncmp(*e, "OWN=", 4) == 0)
			own = *e + 4;
	}
	fflush(stdout);
	if (how == SPAWN) {
		error = posix_spawn(&pid, path, NULL, NULL, child_argv, environment);
	} else {
		pid = fork();
		if (pid == 0) {
			execve(path, child_argv, environment);
			_exit(100);
		}
		error = pid < 0 ? errno : 0;
	}
	close(ends[1]);
	while (error == 0 && length < (ssize_t)sizeof(got) - 1 && (n = read(ends[0], got + length, sizeof(got) - 1 - (size_t)length)) > 0)
		length += n;
	got[length] = '\0';
	close(ends[0]);
	if (error == 0)
		waitpid(pid, &status, 0);
	snprintf(want, sizeof(want), "argc=%d argv0=%s own=%s hidden=0 open=0 variables=%d\n", with_arguments ? 3 : 0,
		with_arguments ? arguments[0] : "-", own, variables);
	if (error != 0 || status != 0 || strcmp(got, want) != 0) {
		printf("%s: failed: %s: error %d status 0x%x report \"%s\", expected \"%s\"\n", NAME, name, error, status, got, want);
		failures++;
	} else {
		printf("%s: ok: %s: %s", NAME, name, got);
	}
	fflush(stdout);
}
/* END_CASE */

int main(int argc, char** argv) {
	char path[1024];
	uint32_t size = sizeof(path);
	char* none[] = { NULL };
	char* own[] = { (char*)"OWN=1", NULL };
	char* own_and_report[] = { (char*)"OWN=1", report_variable, NULL };

	if (argc == 3 && strcmp(argv[1], "--report") == 0)
		return report(atoi(argv[2]), argc, argv);
	if (argc == 0)
		return getenv("REPORT_FD") == NULL ? 4 : report(atoi(getenv("REPORT_FD")), argc, argv);
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (_NSGetExecutablePath(path, &size) != 0) {
		printf("PROBE-FAIL " NAME ": no path of its own\n");
		return 1;
	}
	unsetenv("OWN");
	one_case("execve, inherited environment", EXECVE, path, environ, 1);
	one_case("execve, own variable only", EXECVE, path, own, 1);
	one_case("execve, empty environment", EXECVE, path, none, 1);
	one_case("execve, empty argv", EXECVE, path, own_and_report, 0);
	one_case("posix_spawn, inherited environment", SPAWN, path, environ, 1);
	one_case("posix_spawn, own variable only", SPAWN, path, own, 1);
	one_case("posix_spawn, empty environment", SPAWN, path, none, 1);
	one_case("posix_spawn, empty argv", SPAWN, path, own_and_report, 0);
	if (failures == 0)
		printf("PROBE-OK " NAME ": %d cases\n", cases);
	else
		printf("PROBE-FAIL " NAME ": %d of %d cases\n", failures, cases);
	return failures != 0;
}
