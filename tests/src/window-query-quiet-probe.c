/* window-query-quiet-probe: asking AppKit again what has not changed writes nothing to stderr, and a change is still
 * written. The behaviour library prints diagnostic lines from calls that AppKit and a program make on every turn of the
 * event loop (-isVisible, -occlusionState, +currentDisplay, +screens); a line per call is a write per call on the thread
 * that draws.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time. With DARLING_APPKIT_TRACE=1 the same cases expect a line for every call.
 * Prints "QUIET <case> ok|FAIL (...)" and then "PROBE-OK window-query-quiet: N cases" or
 * "PROBE-FAIL window-query-quiet: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
#include "../../src/include/darling/env_switch.h"

#define FW "/System/Library/Frameworks/"
#define CALLS 100
#define TURNS 20

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, default_mode, window;
static int trace_all, failed, total;

/* what went to stderr between capture_begin() and capture_end() */
static char captured[1 << 20];
static int capture_fd = -1, real_stderr = -1;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-query-quiet: %s%s%s\n", what, why ? ": " : "", why ? why : "");
	fflush(stdout);
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void capture_begin(void)
{
	char path[] = "/tmp/window-query-quiet.XXXXXX";
	capture_fd = mkstemp(path);
	if (capture_fd < 0)
		die("mkstemp");
	unlink(path);
	fflush(stderr);
	real_stderr = dup(2);
	if (real_stderr < 0 || dup2(capture_fd, 2) < 0)
		die("cannot redirect stderr");
}

static void capture_end(void)
{
	size_t used = 0;
	ssize_t n;

	fflush(stderr);
	dup2(real_stderr, 2);
	close(real_stderr);
	lseek(capture_fd, 0, SEEK_SET);
	while (used < sizeof(captured) - 1 && (n = read(capture_fd, captured + used, sizeof(captured) - 1 - used)) > 0)
		used += (size_t)n;
	captured[used] = 0;
	close(capture_fd);
}

static int occurs(const char *what)
{
	int n = 0;
	for (const char *p = strstr(captured, what); p; p = strstr(p + 1, what))
		n++;
	return n;
}

static void report(const char *name, int ok, int count)
{
	printf("QUIET %s %s (%d)\n", name, ok ? "ok" : "FAIL", count);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* one turn of the event loop: AppKit looks at every window on each */
static void turn(double wait)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), wait);
	id event = SEND(id, unsigned long, id, id, signed char)(app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"),
			~0UL, until, default_mode, 1);
	if (event)
		SEND(void, id)(app, S("sendEvent:"), event);
}

static void pump(int milliseconds)
{
	for (int i = 0; i < milliseconds / 50; i++)
		turn(0.05);
}

static void ask_visible(void) { SEND(signed char)(window, S("isVisible")); }
static void ask_occlusion(void) { SEND(unsigned long)(window, S("occlusionState")); }
static void ask_screens(void) { SEND(id)(C("NSScreen"), S("screens")); }
static void ask_display(void) { SEND(id)(C("NSDisplay"), S("currentDisplay")); }

/* the first answer may be written; the same answer asked for again must not be */
static void unchanged(const char *name, void (*ask)(void), const char *line, const char *other_line)
{
	ask();
	capture_begin();
	for (int i = 0; i < CALLS; i++)
		ask();
	capture_end();
	int n = occurs(line) + (other_line ? occurs(other_line) : 0);
	report(name, trace_all ? n >= CALLS : n == 0, n);
}

/* a new answer is written, with the object and the value: tools read these lines */
static void reported(const char *name, const char *selname, int value)
{
	char line[128];
	snprintf(line, sizeof(line), "VISPROBE: %s self=%p -> %d\n", selname, window, value);
	int n = occurs(line);
	report(name, n >= 1, n);
}

int main(void)
{
	trace_all = darling_env_switch("DARLING_APPKIT_TRACE");

	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	/* the behaviour library of the product, which writes the lines */
	if (!dlopen("/usr/lib/AppKitExtras.dylib", RTLD_NOW | RTLD_GLOBAL))
		die("cannot load AppKitExtras.dylib");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	pool_push();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	Rect frame = { 100, 100, 400, 300 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
			S("initWithContentRect:styleMask:backing:defer:"), frame, 1 | 2 | 4 | 8, 2, 0);
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1500);

	unchanged("isVisible-unchanged", ask_visible, "VISPROBE: isVisible", 0);
	unchanged("occlusionState-unchanged", ask_occlusion, "VISPROBE: occlusionState", 0);
	unchanged("screens-unchanged", ask_screens, "SCREEN-DUMP", "screens");
	unchanged("currentDisplay-unchanged", ask_display, "currentDisplay", 0);

	capture_begin();
	for (int i = 0; i < TURNS; i++)
		turn(0.0);
	capture_end();
	int n = occurs("VISPROBE: isVisible");
	report("event-loop-turns", trace_all ? n >= TURNS : n < TURNS, n);

	capture_begin();
	SEND(void, id)(window, S("orderOut:"), 0);
	pump(800);
	ask_visible();
	ask_occlusion();
	capture_end();
	reported("hidden-is-reported", "isVisible", 0);
	reported("occlusion-change-is-reported", "occlusionState", 0);

	capture_begin();
	SEND(void, id)(window, S("orderFront:"), 0);
	pump(1000);
	ask_visible();
	capture_end();
	reported("shown-again-is-reported", "isVisible", 1);

	/* a step of the program that happens once is written every time it happens */
	Rect content = { 0, 0, 400, 300 };
	id view = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), content);
	capture_begin();
	SEND(void, id)(window, S("setContentView:"), view);
	capture_end();
	n = occurs("SHOW-TRACE: setContentView:");
	report("setContentView-is-reported", n >= 1, n);

	SEND(void)(window, S("close"));
	if (failed)
		printf("PROBE-FAIL window-query-quiet: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-query-quiet: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
