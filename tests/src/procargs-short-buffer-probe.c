/* procargs-short-buffer-probe.c - KERN_PROCARGS2 answers a buffer too small for it with success.
 *
 * START_AI_HEADER
 * MODULE: tests/src/procargs-short-buffer-probe.c
 * PURPOSE: XNU (kern_sysctl.c, sysctl_procargsx) gives argc and the end of the strings to a buffer too small for all
 *   of them, the used length being the given one. What comes is what XNU got when it copied no more than the buffer
 *   holds into whole pages and handed out the end of those pages: the first 2 * room - round_up(room, page) bytes of
 *   the last room bytes of the strings, then zeros. A buffer without room for one byte after argc is EINVAL.
 *   The probe spawns itself with an argument longer than a page, so that both parts are there to be seen.
 * INTERFACE: no arguments ("long" <filler> is the spawned side). One line per check, then one verdict line, exit 0 or 3:
 *   PROBE-OK procargs-short-buffer: all checks
 *   PROBE-FAIL procargs-short-buffer: <n> checks failed
 * END_AI_HEADER
 */
#include <errno.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern int _NSGetExecutablePath(char* buf, unsigned int* bufsize);
extern char** environ;

#define FILLER 6000
#define ROOM 32768

static int failures;

static void say(const char* format, ...) __attribute__((format(printf, 1, 2)));

static void say(const char* format, ...) {
	char line[300];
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

static void check(int ok, const char* what, long got) {
	say("procargs-short-buffer: %s %s (%ld)\n", ok ? "ok  " : "FAIL", what, got);
	if (!ok) {
		++failures;
	}
}

/* 0 or the errno */
static int ask(int pid, void* buf, size_t* size) {
	int mib[3] = { CTL_KERN, KERN_PROCARGS2, pid };

	return sysctl(mib, 3, buf, size, NULL, 0) == 0 ? 0 : errno;
}

/* START_SHORT_CASE */
/* full is the whole reply of this process, of whole bytes */
static void short_case(const char* full, size_t whole, size_t given) {
	static char got[ROOM + 1];
	const size_t page = 4096;
	const size_t strings = whole - sizeof(int);
	const size_t room = given - sizeof(int);
	const size_t pages = (room + page - 1) / page * page;
	const size_t kept = 2 * room > pages ? 2 * room - pages : 0;
	size_t size = given, i, wrong = 0;
	int error;

	memset(got, 0x55, sizeof(got));
	error = ask(getpid(), got, &size);
	say("procargs-short-buffer: a buffer of %lu of %lu bytes, %lu of them kept\n", (unsigned long)given,
		(unsigned long)whole, (unsigned long)kept);
	check(error == 0, "  success, errno", error);
	check(size == given, "  the used length is the given one", (long)size);
	check(memcmp(got, full, sizeof(int)) == 0, "  argc", *(int*)(void*)got);
	for (i = 0; i < room; ++i) {
		const char expected = i < kept ? full[sizeof(int) + strings - room + i] : 0;

		if (got[sizeof(int) + i] != expected) {
			++wrong;
		}
	}
	check(wrong == 0, "  the end of the strings, then zeros; wrong bytes", (long)wrong);
	check(got[given] == 0x55, "  nothing past the buffer", got[given]);
}
/* END_SHORT_CASE */

static int asked_side(const char* filler) {
	static char full[ROOM], parents[ROOM];
	char few[64];
	size_t whole = sizeof(full), size = 0, parent_size = sizeof(parents);
	int error;

	error = ask(getpid(), full, &whole);
	check(error == 0 && whole > FILLER && whole < sizeof(full), "the whole reply", error != 0 ? -error : (long)whole);
	if (failures != 0) {
		goto verdict;
	}
	check(*(int*)(void*)full == 3, "its argc", *(int*)(void*)full);
	check(full[whole - 1] == 0 && whole > strlen(filler) + 1, "it ends with a string", full[whole - 1]);

	error = ask(getpid(), NULL, &size);
	check(error == 0 && size >= whole, "a size query covers it", (long)size);

	short_case(full, whole, 5);
	short_case(full, whole, 8);
	short_case(full, whole, 100);
	short_case(full, whole, 5000);
	short_case(full, whole, whole - 1);

	size = sizeof(int);
	error = ask(getpid(), few, &size);
	check(error == EINVAL, "no room after argc is EINVAL", error);

	error = ask(getppid(), parents, &parent_size);
	check(error == 0, "the parent in full", error);
	size = 20;
	memset(few, 0x55, sizeof(few));
	error = ask(getppid(), few, &size);
	check(error == 0 && size == 20 && memcmp(few, parents, sizeof(int)) == 0, "the parent in a short buffer", error);

verdict:
	if (failures == 0) {
		say("PROBE-OK procargs-short-buffer: all checks\n");
		return 0;
	}
	say("PROBE-FAIL procargs-short-buffer: %d checks failed\n", failures);
	return 3;
}

int main(int argc, char** argv) {
	static char filler[FILLER + 1];
	char self[4096];
	char* arguments[] = { self, "long", filler, NULL };
	unsigned int length = sizeof(self);
	int i, status = 0, error;
	pid_t child;

	alarm(30);
	if (argc > 2 && strcmp(argv[1], "long") == 0) {
		return asked_side(argv[2]);
	}
	for (i = 0; i < FILLER; ++i) {
		filler[i] = (char)('a' + i % 26);
	}
	error = _NSGetExecutablePath(self, &length);
	if (error == 0) {
		error = posix_spawn(&child, self, NULL, NULL, arguments, environ);
	}
	if (error != 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
		say("PROBE-FAIL procargs-short-buffer: the asked side did not run: %d, status %d\n", error, status);
		return 3;
	}
	return WEXITSTATUS(status);
}
