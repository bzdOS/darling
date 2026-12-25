/* window-closed-early-probe: our window-creation probe sends nothing to a window after the creation call returns,
 * so an off-main-thread message never reaches a window, and a window that is closed and freed early gets no
 * message at all while the process stays alive. The window subclass counts every performSelectorOnMainThread:
 * called off the main thread or on a window already marked deallocated, and marks each dealloc by address.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time. Prints "WINDOW-CLOSED-EARLY <case> ok|FAIL (...)" and then
 * "PROBE-OK window-closed-early-probe: N cases" or "PROBE-FAIL window-closed-early-probe: F of N cases failed";
 * exit code 0 / 1. */
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define PUMP_SECS 7
#define FREED_MAX 8

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static const char *(*sel_name)(SEL);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, run_mode;
static pthread_t main_thread;
static void (*orig_perform)(id, SEL, SEL, id, signed char);
static void (*orig_dealloc)(id, SEL);
static int failed, total;
static int off_main_calls, dead_calls, deallocs, created;
static id freed[FREED_MAX];
static int freed_n;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-closed-early-probe: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

static int was_freed(id self)
{
	for (int i = 0; i < freed_n; i++)
		if (freed[i] == self)
			return 1;
	return 0;
}

static void on_perform(id self, SEL cmd, SEL sel, id obj, signed char wait)
{
	int off = !pthread_equal(pthread_self(), main_thread);
	int dead = was_freed(self);
	(void)cmd; (void)obj; (void)wait;
	if (off) {
		off_main_calls++;
		printf("WINDOW-CLOSED-EARLY off-main self=%p sel=%s\n", self, sel_name(sel));
		fflush(stdout);
	}
	if (dead) {
		dead_calls++;
		printf("WINDOW-CLOSED-EARLY to-freed self=%p sel=%s\n", self, sel_name(sel));
		fflush(stdout);
	}
	if (!off && !dead && orig_perform)
		orig_perform(self, cmd, sel, obj, wait);
}

static void on_dealloc(id self, SEL cmd)
{
	int i;
	deallocs++;
	for (i = 0; i < freed_n; i++)
		if (freed[i] == self)
			break;
	if (i == freed_n && freed_n < FREED_MAX)
		freed[freed_n++] = self;
	orig_dealloc(self, cmd);
}

static void pump(int seconds)
{
	for (int i = 0; i < seconds * 20; i++) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.05);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
		    S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

static void res(const char *name, int ok, const char *detail)
{
	printf("WINDOW-CLOSED-EARLY %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	failed += !ok;
}

static void forget_freed(id addr)
{
	for (int i = 0; i < freed_n; i++) {
		if (freed[i] == addr) {
			for (int j = i; j + 1 < freed_n; j++)
				freed[j] = freed[j + 1];
			freed_n--;
			return;
		}
	}
}

static id new_window(id cls, double x)
{
	Rect frame = { x, 100, 200, 150 };
	id raw = SEND(id)(cls, S("alloc"));
	/* alloc may reuse a freed address: drop its tombstone before init can message it. */
	forget_freed(raw);
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(raw,
	    S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
	if (!made)
		die("no window");
	created++;
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	return made;
}

int main(void)
{
	char detail[128];
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	void (*pool_pop)(void *) = need(objc, "objc_autoreleasePoolPop");
	sel_name = need(objc, "sel_getName");
	void *(*method_impl)(id, SEL) = need(objc, "class_getMethodImplementation");
	main_thread = pthread_self();
	void *pool = pool_push();

	SEND(id)(C("NSObject"), S("class"));
	id window_class = allocate_class(C("NSWindow"), "ClosedEarlyProbeWindow", 0);
	orig_perform = (void (*)(id, SEL, SEL, id, signed char))method_impl(C("NSWindow"),
	    S("performSelectorOnMainThread:withObject:waitUntilDone:"));
	orig_dealloc = (void (*)(id, SEL))method_impl(C("NSWindow"), S("dealloc"));
	if (!window_class || !orig_perform || !orig_dealloc)
		die("no NSWindow methods");
	add_method(window_class, S("performSelectorOnMainThread:withObject:waitUntilDone:"),
	    (void *)on_perform, "v40@0:8@16@24c32");
	add_method(window_class, S("dealloc"), (void *)on_dealloc, "v16@0:8");
	register_class(window_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	run_mode = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "kCFRunLoopDefaultMode");
	/* The statics outlive each case's autorelease pool: own the convenience returns. */
	app = SEND(id)(app, S("retain"));
	run_mode = SEND(id)(run_mode, S("retain"));

	{
		int before = off_main_calls;
		id w = new_window((id)window_class, 100);
		SEND(void, id)(w, S("makeKeyAndOrderFront:"), 0);
		pump(PUMP_SECS);
		snprintf(detail, sizeof detail, "off-main=%d deallocs=%d", off_main_calls - before, deallocs);
		res("foreign-message", off_main_calls == before, detail);
		SEND(void, id)(w, S("orderOut:"), 0);
		SEND(void)(w, S("close"));
		SEND(void)(w, S("release"));
		pool_pop(pool);
		pool = pool_push();
	}

	{
		int before_dead = dead_calls, before_off = off_main_calls;
		for (int i = 0; i < 5; i++) {
			id w = new_window((id)window_class, 120 + i * 20);
			SEND(void, id)(w, S("makeKeyAndOrderFront:"), 0);
			SEND(void, id)(w, S("orderOut:"), 0);
			SEND(void)(w, S("close"));
			SEND(void)(w, S("release"));
		}
		pool_pop(pool);
		pool = pool_push();
		pump(PUMP_SECS);
		snprintf(detail, sizeof detail, "deallocs=%d created=%d dead=%d off-main=%d freed-tracked=%d",
		    deallocs, created, dead_calls - before_dead, off_main_calls - before_off, freed_n);
		res("closed-early", deallocs == created &&
		    dead_calls == before_dead && off_main_calls == before_off, detail);
	}

	pool_pop(pool);
	if (failed)
		printf("PROBE-FAIL window-closed-early-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-closed-early-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
