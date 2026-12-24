/* exec-path-probe.c - a process is told one path of its program, whoever it asks.
 *
 * START_AI_HEADER
 * MODULE: tests/src/exec-path-probe.c
 * PURPOSE: XNU hands argv over as exec got it and saves the path of the program once (kern_exec.c, for a script the
 *   interpreter as the script names it). _NSGetExecutablePath, proc_pidpath, the path and the arguments of
 *   KERN_PROCARGS2 and the process's own argv say the same thing.
 *   self: the first process, as it was started.
 *   spawned: with a chosen argv[0] and arguments longer than what a kernel keeps at hand.
 *   script: its interpreter is a copy of the probe outside the root of the guest, so argv[0] is its path too.
 *   Another process: a fork and its parent ask proc_pidpath about each other, and it is asked about the copy that runs
 *   beside the probe; a path given about another process is the one of its own program.
 * INTERFACE: no arguments ("long" <filler>, "report" <script> and "wait" <fd> <fd> are the started sides). One line per
 *   check, then one verdict line, exit 0 or 3:
 *   PROBE-OK exec-path: all checks
 *   PROBE-FAIL exec-path: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern int _NSGetExecutablePath(char* buf, unsigned int* bufsize);
extern int proc_pidpath(int pid, void* buffer, uint32_t buffersize);
extern char** environ;

#define FILLER 400

static int failures;

static void say(const char* format, ...) __attribute__((format(printf, 1, 2)));

static void say(const char* format, ...) {
	char line[1400];
	va_list arguments;
	int n;

	va_start(arguments, format);
	n = vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	if (n >= (int)sizeof(line)) {
		n = (int)sizeof(line) - 1;
		line[n - 1] = '\n';
	}
	(void)!write(STDOUT_FILENO, line, (size_t)n);
}

static void check(int ok, const char* side, const char* what, const char* got, const char* wanted) {
	say("exec-path: %s %s: %s (%.400s; wanted %.400s)\n", ok ? "ok  " : "FAIL", side, what, got, wanted);
	if (!ok) {
		++failures;
	}
}

/* START_SELF_CHECKS */
/* what every side checks about itself, against its own argv */
static void about_myself(const char* side, int argc, char** argv) {
	static char reply[65536];
	char executable[4096] = "", listed[4096] = "";
	unsigned int length = sizeof(executable);
	int mib[3] = { CTL_KERN, KERN_PROCARGS2, getpid() };
	size_t size = sizeof(reply) - 1;
	const char *path, *argument, *end;
	int count = 0, i;

	_NSGetExecutablePath(executable, &length);
	proc_pidpath(getpid(), listed, sizeof(listed));
	check(strcmp(listed, executable) == 0, side, "proc_pidpath", listed, executable);

	memset(reply, 0, sizeof(reply));
	if (sysctl(mib, 3, reply, &size, NULL, 0) != 0) {
		check(0, side, "KERN_PROCARGS2", strerror(errno), "success");
		return;
	}
	memcpy(&count, reply, sizeof(count));
	end = reply + size;
	path = reply + sizeof(count);
	check(strcmp(path, executable) == 0, side, "the path in KERN_PROCARGS2", path, executable);
	argument = path + strlen(path);
	while (argument < end && *argument == '\0') {
		++argument;
	}
	check(count == argc, side, "argc in KERN_PROCARGS2", count == argc ? "same" : "another", "same");
	for (i = 0; i < argc && i < count; ++i) {
		const char* found = argument < end ? argument : "";

		check(strcmp(found, argv[i]) == 0, side, "an argument in KERN_PROCARGS2", found, argv[i]);
		argument += strlen(found) + 1;
	}
}
/* END_SELF_CHECKS */

static int verdict_of_a_side(void) {
	return failures == 0 ? 0 : 3;
}

static int copy_file(const char* from, const char* to) {
	static char block[65536];
	int in, out, ok = 1;
	ssize_t n;

	in = open(from, O_RDONLY);
	unlink(to);
	out = open(to, O_WRONLY | O_CREAT | O_EXCL, 0755);
	if (in < 0 || out < 0) {
		return -1;
	}
	while ((n = read(in, block, sizeof(block))) > 0) {
		if (write(out, block, (size_t)n) != n) {
			ok = 0;
			break;
		}
	}
	close(in);
	close(out);
	return ok && n == 0 ? 0 : -1;
}

/* starts the side and waits for it; its failed checks are lines of its own */
static void side_passed(const char* side, const char* program, char** arguments) {
	int status = 0, error;
	pid_t child = 0;

	error = posix_spawn(&child, program, NULL, NULL, arguments, environ);
	if (error == 0 && waitpid(child, &status, 0) != child) {
		error = errno;
	}
	check(error == 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0, side, "the started side passed",
		error != 0 ? strerror(error) : (status == 0 ? "status 0" : "status not 0"), "status 0");
}

/* START_ABOUT_ANOTHER */
static void asked_about(const char* side, const char* what, pid_t pid, const char* wanted) {
	char listed[4096] = "";

	proc_pidpath(pid, listed, sizeof(listed));
	check(strcmp(listed, wanted) == 0, side, what, listed, wanted);
}

static void ended_well(const char* side, pid_t child) {
	int status = 0;

	check(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, side,
		"it passed", status == 0 ? "status 0" : "status not 0", "status 0");
}

/* a fork runs the program of its parent */
static void forked(const char* own) {
	int go[2] = { -1, -1 };
	char byte = 'g';
	pid_t child;

	if (pipe(go) != 0) {
		check(0, "fork", "pipe", strerror(errno), "made");
		return;
	}
	child = fork();
	if (child == 0) {
		alarm(20);
		failures = 0;
		asked_about("fork", "proc_pidpath of the parent", getppid(), own);
		(void)!read(go[0], &byte, 1);
		_exit(verdict_of_a_side());
	}
	asked_about("fork", "proc_pidpath of the fork", child, own);
	(void)!write(go[1], &byte, 1);
	ended_well("fork", child);
	close(go[0]);
	close(go[1]);
}

/* the program of another process is its own, not the asker's */
static void another_program(const char* program) {
	int ready[2] = { -1, -1 }, go[2] = { -1, -1 };
	char ready_end[12], go_end[12], byte = 'g';
	pid_t child = 0;

	if (pipe(ready) != 0 || pipe(go) != 0) {
		check(0, "beside", "pipe", strerror(errno), "made");
		return;
	}
	snprintf(ready_end, sizeof(ready_end), "%d", ready[1]);
	snprintf(go_end, sizeof(go_end), "%d", go[0]);
	{
		char* arguments[] = { (char*)program, "wait", ready_end, go_end, NULL };

		if (posix_spawn(&child, program, NULL, NULL, arguments, environ) != 0) {
			child = 0;
		}
	}
	close(ready[1]);
	/* its byte says that it runs its own image */
	check(child > 0 && read(ready[0], &byte, 1) == 1, "beside", "it runs", child > 0 ? "started" : "not started",
		"started");
	asked_about("beside", "proc_pidpath of it", child, program);
	(void)!write(go[1], &byte, 1);
	ended_well("beside", child);
	close(ready[0]);
	close(go[0]);
	close(go[1]);
}
/* END_ABOUT_ANOTHER */

int main(int argc, char** argv) {
	static char filler[FILLER + 1], text[600];
	char self[4096], outside[200], script[200];
	unsigned int length = sizeof(self);
	int i, fd, size;

	alarm(30);
	if (argc > 3 && strcmp(argv[1], "wait") == 0) {
		char byte = 'r';

		(void)!write(atoi(argv[2]), &byte, 1);
		return read(atoi(argv[3]), &byte, 1) == 1 ? 0 : 3;
	}
	if (argc > 2 && strcmp(argv[1], "long") == 0) {
		about_myself("spawned", argc, argv);
		return verdict_of_a_side();
	}
	if (argc > 2 && strcmp(argv[1], "report") == 0) {
		char executable[4096] = "";

		_NSGetExecutablePath(executable, &length);
		check(strncmp(argv[0], "/Volumes/SystemRoot/", 20) == 0, "script", "argv[0] is the interpreter as named",
			argv[0], "/Volumes/SystemRoot/...");
		check(strcmp(argv[0], executable) == 0, "script", "argv[0] is the path of the program", argv[0], executable);
		about_myself("script", argc, argv);
		return verdict_of_a_side();
	}

	about_myself("self", argc, argv);
	_NSGetExecutablePath(self, &length);

	for (i = 0; i < FILLER; ++i) {
		filler[i] = (char)('a' + i % 26);
	}
	{
		char* arguments[] = { "renamed-argv0", "long", filler, NULL };

		side_passed("spawned", self, arguments);
	}

	snprintf(outside, sizeof(outside), "/Volumes/SystemRoot/tmp/exec-path-probe.%d", (int)getpid());
	snprintf(script, sizeof(script), "/tmp/exec-path-probe.%d.sh", (int)getpid());
	size = snprintf(text, sizeof(text), "#!%s report\n", outside);
	unlink(script);
	fd = open(script, O_WRONLY | O_CREAT | O_EXCL, 0755);
	if (copy_file(self, outside) != 0 || fd < 0 || write(fd, text, (size_t)size) != size) {
		check(0, "script", "the files were made", strerror(errno), "made");
	}
	if (fd >= 0) {
		close(fd);
	}
	{
		char* arguments[] = { script, NULL };

		side_passed("script", script, arguments);
	}
	forked(self);
	another_program(outside);
	unlink(script);
	unlink(outside);

	if (failures == 0) {
		say("PROBE-OK exec-path: all checks\n");
		return 0;
	}
	say("PROBE-FAIL exec-path: %d checks failed\n", failures);
	return 3;
}
