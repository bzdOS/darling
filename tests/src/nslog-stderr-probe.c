/* nslog-stderr-probe.c - a line NSLog wrote has left the process when NSLog returns, on standard error.
 *
 * START_AI_HEADER
 * MODULE: tests/src/nslog-stderr-probe.c
 * PURPOSE: a process can be killed without flushing; what NSLog said before must not die in a stdio buffer.
 *   Standard output and standard error are two pipes, standard output is fully buffered (what a pipe gets by default),
 *   NSLog is called with a format without and with a trailing newline, and the pipes are read before any flush:
 *   err    both lines are in the pipe of standard error, each ended by one newline
 *   out    nothing of them is in standard output, also after its flush
 * INTERFACE: no arguments. Prints one line, exit 0 or 3:
 *   PROBE-OK nslog-stderr-probe err=2 ends=2 out=0
 *   PROBE-FAIL nslog-stderr-probe <the same fields, or what could not be set up>
 * END_AI_HEADER
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NAME "nslog-stderr-probe"
#define PLAIN "nslog-probe-plain"
#define ENDED "nslog-probe-ended"
#define UTF8 0x08000100u

typedef const void* ref;

static int occurs(const char* text, const char* what) {
	int n = 0;
	for (const char* p = strstr(text, what); p; p = strstr(p + 1, what))
		n++;
	return n;
}

/* what is in the pipe now; never waits */
static void drain(int fd, char* text, size_t size) {
	size_t used = strlen(text);
	ssize_t n;
	fcntl(fd, F_SETFL, O_NONBLOCK);
	while (used < size - 1 && (n = read(fd, text + used, size - 1 - used)) > 0)
		used += (size_t)n;
	text[used] = 0;
}

int main(void) {
	static char err_text[8192], out_text[8192];
	void* cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW);
	void* foundation = dlopen("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation", RTLD_NOW);
	ref (*string)(ref, const char*, unsigned) = cf ? dlsym(cf, "CFStringCreateWithCString") : 0;
	void (*nslog)(ref, ...) = foundation ? dlsym(foundation, "NSLog") : 0;
	int out[2], err[2], real_out, real_err;

	if (!string || !nslog) {
		printf("PROBE-FAIL " NAME " setup: CFString=%d NSLog=%d\n", string != 0, nslog != 0);
		return 3;
	}
	ref plain = string(0, PLAIN, UTF8), ended = string(0, ENDED "\n", UTF8);
	fflush(stdout);
	real_out = dup(1);
	real_err = dup(2);
	if (real_out < 0 || real_err < 0 || pipe(out) || pipe(err)) {
		printf("PROBE-FAIL " NAME " setup: pipes\n");
		return 3;
	}
	dup2(out[1], 1);
	dup2(err[1], 2);
	setvbuf(stdout, NULL, _IOFBF, BUFSIZ);

	nslog(plain);
	nslog(ended);
	drain(err[0], err_text, sizeof(err_text));
	fflush(stdout);
	drain(out[0], out_text, sizeof(out_text));

	dup2(real_out, 1);
	dup2(real_err, 2);
	int in_err = occurs(err_text, PLAIN) + occurs(err_text, ENDED);
	int ends = occurs(err_text, PLAIN "\n") + occurs(err_text, ENDED "\n") - occurs(err_text, "\n\n");
	int in_out = occurs(out_text, PLAIN) + occurs(out_text, ENDED);
	int ok = in_err == 2 && ends == 2 && in_out == 0;
	printf("%s " NAME " err=%d ends=%d out=%d\n", ok ? "PROBE-OK" : "PROBE-FAIL", in_err, ends, in_out);
	return ok ? 0 : 3;
}
