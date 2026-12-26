/* appkit-window-notes-probe: a child window is ordered in next to its parent and leaves the main window as it was, and a
 * delegate hears of the screen, backing and full screen changes of its window. A closed child stays closed, and a window
 * closed before a change of full screen ends is not told of the end, nor one that left the screen of a screen change.
 * Miniaturizing is announced, takes the key and the main status and then is done; restoring is done and then gives them
 * back, and the children leave and return with the window. The compositor is told to have said that it minimizes, so
 * that one which does not (sway) runs the same AppKit path; and to hold the window active already, so that the focus it
 * gets back when the children leave is no news.
 * Needs a wlroots compositor, a headless one is enough: the seat gets a virtual keyboard, without which no window is
 * ever the key window, and a virtual pointer, which gives the parent the focus that the children took when they appeared.
 * Give XDG_RUNTIME_DIR, WAYLAND_DISPLAY and DARLING_GUEST_EXPOSE
 * in PROBE_ENV. With SCREEN_CHANGE_SECS=<n> it also waits that long for the delegate to hear of another output size,
 * which the host has to make meanwhile (swaymsg output HEADLESS-1 resolution ...). The only link dependency is
 * libSystem; everything else is loaded at run time. Prints "WINDOW-NOTES <case> ok|FAIL [log]" and then
 * "PROBE-OK window-notes: N cases" or "PROBE-FAIL window-notes: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
static id app, run_mode, parent;
/* what the delegate heard about miniaturizing, key and main, a letter each, while it is recorded */
static char heard[32];
static int recording;
static void *(*method_impl)(id, SEL);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static void (*orig_window_dealloc)(id, SEL);
static void *dealloc_window_addr;
static int dealloc_snapshot_seen;
static int dealloc_snapshot_has_self;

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

#include "virtual-input.h"

static void res(const char *name, int ok)
{
	printf("WINDOW-NOTES %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void hear(char letter)
{
	size_t used = strlen(heard);
	if (recording && used + 1 < sizeof heard) {
		heard[used] = letter;
		heard[used + 1] = 0;
	}
}

static void record(void)
{
	heard[0] = 0;
	recording = 1;
}

static void res_heard(const char *name, int ok)
{
	printf("WINDOW-NOTES %s heard [%s]\n", name, heard);
	res(name, ok);
	recording = 0;
}

static void on_will_miniaturize(id self, SEL cmd, id note) { hear('W'); }
static void on_did_miniaturize(id self, SEL cmd, id note) { hear('M'); }
static void on_did_deminiaturize(id self, SEL cmd, id note) { hear('D'); }
/* capitals: the application still named the window when it was said to have lost the status */
static void on_resign_key(id self, SEL cmd, id note) { hear(SEND(id)(app, S("keyWindow")) == parent ? 'K' : 'k'); }
static void on_resign_main(id self, SEL cmd, id note) { hear(SEND(id)(app, S("mainWindow")) == parent ? 'N' : 'm'); }
static void on_become_key(id self, SEL cmd, id note) { hear('b'); }
static void on_become_main(id self, SEL cmd, id note) { hear('a'); }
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

/* whether the window became the key and the main window: over the output, to where the compositor has put it */
static int focus(id window)
{
	/* the compositor puts the windows where it likes and need not stretch them: look at the whole screen in steps
	   smaller than a window */
	for (uint32_t y = 60; y < 1000; y += 160)
		for (uint32_t x = 20; x < 1000; x += 120) {
			move_pointer(x, y);
			pump(3, 0);
			if (SEND(id)(app, S("keyWindow")) == window)
				return SEND(id)(app, S("mainWindow")) == window;
		}
	return 0;
}

static id new_window(double x, double y)
{
	Rect frame = { x, y, 200, 150 };
	/* titled, so that it may become the key and the main window */
	return SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
}

/* what a backend does for each window on screen when the screen they are on changes */
static void queue_screen_change(id window)
{
	SEND(void, SEL, id, signed char)(window, S("performSelectorOnMainThread:withObject:waitUntilDone:"),
	    S("_postScreenChange"), 0, 0);
}

static void post(id window, void *appkit, const char *name)
{
	id center = SEND(id)(C("NSNotificationCenter"), S("defaultCenter"));
	SEND(void, id, id)(center, S("postNotificationName:object:"), *(id *)need(appkit, name), window);
}

static void on_window_dealloc(id self, SEL cmd)
{
	if (self == dealloc_window_addr) {
		id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
		id snap = app ? SEND(id)(app, S("windows")) : (id)0;
		dealloc_snapshot_seen = 1;
		dealloc_snapshot_has_self = snap ?
		    (int)SEND(signed char, id)(snap, S("containsObject:"), self) : -1;
	}
	orig_window_dealloc(self, cmd);
}

static int window_dealloc_not_retained_in_snapshot(void)
{
	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	id window;
	void *pool;
	int ok = 0;

	if (!app)
		return 0;
	pool = pool_push();
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(
	    SEND(id)(C("ProbeDeallocWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"),
	    (Rect){10, 10, 40, 30}, 0, 2UL, 0);
	if (!window) {
		pool_pop(pool);
		return 0;
	}
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
	dealloc_window_addr = window;
	dealloc_snapshot_seen = 0;
	dealloc_snapshot_has_self = -1;
	ok = (int)SEND(signed char, id)(SEND(id)(app, S("windows")),
	    S("containsObject:"), window) == 1;
	pool_pop(pool);
	SEND(void)(window, S("release"));
	return ok && dealloc_snapshot_seen == 1 && dealloc_snapshot_has_self == 0;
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
	method_impl = need(objc, "class_getMethodImplementation");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	pool_push();

	SEND(id)(C("NSObject"), S("class"));
	id delegate_class = allocate_class(C("NSObject"), "NotesProbeDelegate", 0);
	add_method(delegate_class, S("windowDidChangeScreen:"), (void *)on_screen, "v24@0:8@16");
	add_method(delegate_class, S("windowDidChangeBackingProperties:"), (void *)on_backing, "v24@0:8@16");
	add_method(delegate_class, S("windowWillEnterFullScreen:"), (void *)on_will_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowDidEnterFullScreen:"), (void *)on_did_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowWillExitFullScreen:"), (void *)on_will_exit, "v24@0:8@16");
	add_method(delegate_class, S("windowDidExitFullScreen:"), (void *)on_did_exit, "v24@0:8@16");
	add_method(delegate_class, S("windowWillMiniaturize:"), (void *)on_will_miniaturize, "v24@0:8@16");
	add_method(delegate_class, S("windowDidMiniaturize:"), (void *)on_did_miniaturize, "v24@0:8@16");
	add_method(delegate_class, S("windowDidDeminiaturize:"), (void *)on_did_deminiaturize, "v24@0:8@16");
	add_method(delegate_class, S("windowDidResignKey:"), (void *)on_resign_key, "v24@0:8@16");
	add_method(delegate_class, S("windowDidResignMain:"), (void *)on_resign_main, "v24@0:8@16");
	add_method(delegate_class, S("windowDidBecomeKey:"), (void *)on_become_key, "v24@0:8@16");
	add_method(delegate_class, S("windowDidBecomeMain:"), (void *)on_become_main, "v24@0:8@16");
	register_class(delegate_class);

	id window_class = allocate_class(C("NSWindow"), "ProbeDeallocWindow", 0);
	if (!window_class)
		die("cannot allocate the window subclass");
	orig_window_dealloc = (void (*)(id, SEL))method_impl(C("NSWindow"), S("dealloc"));
	if (!orig_window_dealloc ||
	    !add_method(window_class, S("dealloc"), (void *)on_window_dealloc, "v16@0:8"))
		die("cannot add the window dealloc hook");
	register_class(window_class);

	make_input_devices();
	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	run_mode = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "kCFRunLoopDefaultMode");

	parent = new_window(100, 100);
	id child = new_window(120, 120), under = new_window(140, 140);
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

	res("the-window-with-the-focus-is-key-and-main", focus(parent));
	id platform = SEND(id)(parent, S("platformWindow"));

	/* the event loop does not run between a call and what is looked at after it, but a call that hides a window hears
	   the compositor: with its children gone it may give the miniaturized window the focus back at once */
	SEND(void, signed char)(platform, S("_setActivated:"), 1);
	SEND(void, signed char)(platform, S("_setCompositorMinimizes:"), 0);
	record();
	SEND(void, id)(parent, S("miniaturize:"), 0);
	res_heard("a-window-that-cannot-be-miniaturized-is-not-told-that-it-will",
	    !SEND(signed char)(parent, S("isMiniaturized")) && !heard[0]);

	SEND(void, signed char)(platform, S("_setCompositorMinimizes:"), 1);
	record();
	SEND(void, id)(parent, S("miniaturize:"), 0);
	res_heard("miniaturizing-is-announced-takes-key-and-main-and-is-done", !strcmp(heard, "WkmM"));
	res("a-child-leaves-with-its-miniaturized-parent", !SEND(signed char)(under, S("isVisible")));
	/* the deactivation a backend reports for a window that left orders the children in again: not now */
	SEND(void, id, signed char)(parent, S("platformWindowDeactivated:checkForAppDeactivation:"), 0, 0);
	res("a-deactivation-leaves-the-children-of-a-miniaturized-window-away",
	    !SEND(signed char)(under, S("isVisible")));
	record();
	SEND(void, id)(parent, S("deminiaturize:"), 0);
	res_heard("restoring-is-done-and-then-gives-key-and-main-back", !strcmp(heard, "Dba"));
	res("a-child-comes-back-with-its-restored-parent",
	    SEND(signed char)(under, S("isVisible")) && SEND(signed char)(child, S("isVisible")));
	pump(5, 0);
	SEND(void, signed char)(platform, S("_setActivated:"), 1);
	SEND(void, id)(parent, S("miniaturize:"), 0);
	record();
	SEND(void, id)(parent, S("makeKeyAndOrderFront:"), 0);
	res_heard("ordering-a-miniaturized-window-front-restores-it-and-says-so",
	    !SEND(signed char)(parent, S("isMiniaturized")) && heard[0] == 'D');
	SEND(void, signed char)(platform, S("_setCompositorMinimizes:"), 0);
	pump(5, 0);

	id other = new_window(160, 160);
	SEND(void, id)(other, S("setDelegate:"), delegate);
	SEND(void, id)(other, S("orderFront:"), 0);
	pump(5, 0);
	screen = 0;
	queue_screen_change(other);
	pump(20, &screen);
	res("a-window-on-screen-is-told-of-a-queued-screen-change", screen == 1);
	screen = 0;
	queue_screen_change(other);
	SEND(void, id)(other, S("orderOut:"), 0);
	pump(5, 0);
	res("a-window-that-left-the-screen-meanwhile-is-not-told", screen == 0);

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
	res("window-dealloc-not-retained-in-snapshot", window_dealloc_not_retained_in_snapshot());

	if (failed)
		printf("PROBE-FAIL window-notes: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-notes: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
