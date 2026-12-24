/* appkit-window-notes-probe: a child window is ordered in next to its parent and leaves the main window as it was, and a
 * delegate hears of the screen, backing and full screen changes of its window. A closed child stays closed, and a window
 * closed before a change of full screen ends is not told of the end.
 * Needs a Wayland compositor, a headless one is enough: give XDG_RUNTIME_DIR, WAYLAND_DISPLAY and DARLING_GUEST_EXPOSE
 * in PROBE_ENV. With SCREEN_CHANGE_SECS=<n> it also waits that long for the delegate to hear of another output size,
 * which the host has to make meanwhile (swaymsg output HEADLESS-1 resolution ...). The only link dependency is
 * libSystem; everything else is loaded at run time. Prints "WINDOW-NOTES <case> ok|FAIL" and then
 * "PROBE-OK window-notes: N cases" or "PROBE-FAIL window-notes: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static int screen, backing, will_enter, did_enter, will_exit, did_exit;
static id app, run_mode;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-notes: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void res(const char *name, int ok)
{
	printf("WINDOW-NOTES %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void on_screen(id self, SEL cmd, id note) { screen++; }
static void on_backing(id self, SEL cmd, id note) { backing++; }
static void on_will_enter(id self, SEL cmd, id note) { will_enter++; }
static void on_did_enter(id self, SEL cmd, id note) { did_enter++; }
static void on_will_exit(id self, SEL cmd, id note) { will_exit++; }
static void on_did_exit(id self, SEL cmd, id note) { did_exit++; }

/* runs the event loop until *count is not 0, at most for the given time */
static void pump(int tenths, const int *count)
{
	for (int turn = 0; turn < tenths && !(count && *count); turn++) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.1);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
		    S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

static id new_window(double x, double y)
{
	Rect frame = { x, y, 200, 150 };
	/* titled, so that it may become the key and the main window */
	return SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
}

static void post(id window, void *appkit, const char *name)
{
	id center = SEND(id)(C("NSNotificationCenter"), S("defaultCenter"));
	SEND(void, id, id)(center, S("postNotificationName:object:"), *(id *)need(appkit, name), window);
}

int main(void)
{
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
	pool_push();

	SEND(id)(C("NSObject"), S("class"));
	id delegate_class = allocate_class(C("NSObject"), "NotesProbeDelegate", 0);
	add_method(delegate_class, S("windowDidChangeScreen:"), (void *)on_screen, "v24@0:8@16");
	add_method(delegate_class, S("windowDidChangeBackingProperties:"), (void *)on_backing, "v24@0:8@16");
	add_method(delegate_class, S("windowWillEnterFullScreen:"), (void *)on_will_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowDidEnterFullScreen:"), (void *)on_did_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowWillExitFullScreen:"), (void *)on_will_exit, "v24@0:8@16");
	add_method(delegate_class, S("windowDidExitFullScreen:"), (void *)on_did_exit, "v24@0:8@16");
	register_class(delegate_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	run_mode = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "kCFRunLoopDefaultMode");

	id parent = new_window(100, 100), child = new_window(120, 120), under = new_window(140, 140);
	id delegate = SEND(id)(SEND(id)(C("NotesProbeDelegate"), S("alloc")), S("init"));
	SEND(void, id)(parent, S("setDelegate:"), delegate);
	SEND(void, id)(parent, S("makeKeyAndOrderFront:"), 0);
	pump(10, 0);
	res("the-parent-is-the-main-window", SEND(id)(app, S("mainWindow")) == parent);

	/* NSWindowAbove, then NSWindowBelow; both are looked at before the compositor is heard again */
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), child, 1);
	res("a-child-is-ordered-in", SEND(signed char)(child, S("isVisible")) && SEND(id)(child, S("parentWindow")) == parent);
	res("a-child-leaves-the-main-window", SEND(id)(app, S("mainWindow")) == parent);
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), under, -1);
	res("a-child-below-leaves-the-main-window",
	    SEND(signed char)(under, S("isVisible")) && SEND(id)(app, S("mainWindow")) == parent);

	screen = backing = 0;
	post(parent, appkit, "NSWindowDidChangeScreenNotification");
	post(parent, appkit, "NSWindowDidChangeBackingPropertiesNotification");
	res("the-delegate-hears-of-screen-and-backing", screen == 1 && backing == 1);

	SEND(void, id)(parent, S("toggleFullScreen:"), 0);
	res("entering-full-screen-is-announced-before-it-is-over", will_enter == 1 && did_enter == 0);
	pump(20, &did_enter);
	res("entering-full-screen-ends", did_enter == 1);
	SEND(void, id)(parent, S("toggleFullScreen:"), 0);
	pump(20, &did_exit);
	res("leaving-full-screen", will_exit == 1 && did_exit == 1);

	const char *wait = getenv("SCREEN_CHANGE_SECS");
	if (wait) {
		screen = 0;
		printf("WINDOW-NOTES waiting for another output size\n");
		fflush(stdout);
		pump(atoi(wait) * 10, &screen);
		res("another-output-size-is-a-screen-change", screen > 0);
	}

	/* the activation a backend reports orders the children in again: a closed one is none of them */
	SEND(void)(child, S("close"));
	SEND(void, id, signed char)(parent, S("platformWindowActivated:displayIfNeeded:"), 0, 0);
	res("a-closed-child-stays-closed",
	    !SEND(signed char)(child, S("isVisible")) && !SEND(id)(child, S("parentWindow")));

	int told = did_enter;
	SEND(void, id)(parent, S("toggleFullScreen:"), 0);
	SEND(void)(parent, S("close"));
	pump(20, 0);
	res("a-closed-window-is-not-told-that-full-screen-was-entered", did_enter == told);

	if (failed)
		printf("PROBE-FAIL window-notes: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-notes: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
