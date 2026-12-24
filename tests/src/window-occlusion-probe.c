/* window-occlusion-probe: NSWindowDidChangeOcclusionStateNotification comes at every change of -occlusionState and
 * never without one, to observers and to the delegate.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "OCCL <case> ok|FAIL (...)" and then "PROBE-OK window-occlusion: N cases" or
 * "PROBE-FAIL window-occlusion: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define VISIBLE 2UL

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
static int failed, total;
/* notifications heard by an observer and by the delegate, and the state the observer read at the last one */
static int observed, delegated;
static unsigned long state_at_post;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-occlusion: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static unsigned long state(void) { return SEND(unsigned long)(window, S("occlusionState")) & VISIBLE; }

static void on_observed(id self, SEL cmd, id notification)
{
	(void)self;
	(void)cmd;
	(void)notification;
	observed++;
	state_at_post = state();
}

static void on_delegated(id self, SEL cmd, id notification)
{
	(void)self;
	(void)cmd;
	(void)notification;
	delegated++;
}

static void pump(int milliseconds)
{
	for (int i = 0; i < milliseconds / 50; i++) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.05);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
				S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, default_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

/* after a step: the state is "visible", and exactly "changes" more notifications have come to both */
static void expect(const char *name, unsigned long visible, int changes)
{
	static int observed_before, delegated_before;
	int heard = observed - observed_before, told = delegated - delegated_before;
	unsigned long now = state();
	int ok = now == visible && heard == changes && told == changes && (!changes || state_at_post == visible);

	printf("OCCL %s %s (state %lu, %d to the observer, %d to the delegate)\n", name, ok ? "ok" : "FAIL", now,
			heard, told);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
	observed_before = observed;
	delegated_before = delegated;
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !cf || !foundation || !appkit)
		die("cannot load the frameworks");
	/* the behaviour library of the product, which takes part in what the compositor says about a window */
	dlopen("/usr/lib/AppKitExtras.dylib", RTLD_NOW | RTLD_GLOBAL);
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	pool_push();

	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	id listener_class = allocate_class(C("NSObject"), "OcclusionListener", 0);
	add_method(listener_class, S("occlusionObserved:"), (void *)on_observed, "v@:@");
	add_method(listener_class, S("windowDidChangeOcclusionState:"), (void *)on_delegated, "v@:@");
	register_class(listener_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	Rect frame = { 100, 100, 400, 300 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
			S("initWithContentRect:styleMask:backing:defer:"), frame, 1 | 2 | 4 | 8, 2, 0);
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
	if (!SEND(signed char, SEL)(window, S("respondsToSelector:"), S("occlusionState")))
		die("-[NSWindow occlusionState] is missing");

	id observer = SEND(id)(SEND(id)(C("OcclusionListener"), S("alloc")), S("init"));
	id delegate = SEND(id)(SEND(id)(C("OcclusionListener"), S("alloc")), S("init"));
	id (*string_create)(void *, const char *, uint32_t) = need(cf, "CFStringCreateWithCString");
	id name = string_create(0, "NSWindowDidChangeOcclusionStateNotification", 0x08000100);
	id center = SEND(id)(C("NSNotificationCenter"), S("defaultCenter"));
	SEND(void, id, SEL, id, id)(center, S("addObserver:selector:name:object:"), observer,
			S("occlusionObserved:"), name, window);
	SEND(void, id)(window, S("setDelegate:"), delegate);

	pump(300);
	expect("not-ordered-in", 0, 0);

	/* the compositor configures the window some time after AppKit showed it: still one change */
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1500);
	expect("shown", VISIBLE, 1);

	SEND(void, id)(window, S("orderFront:"), 0);
	pump(500);
	expect("shown-again", VISIBLE, 0);

	SEND(void, id)(window, S("orderOut:"), 0);
	pump(800);
	expect("ordered-out", 0, 1);

	SEND(void, id)(window, S("orderOut:"), 0);
	pump(500);
	expect("ordered-out-again", 0, 0);

	SEND(void, id)(window, S("orderFront:"), 0);
	pump(1000);
	expect("ordered-in", VISIBLE, 1);

	/* a compositor that cannot minimize leaves the window on screen and visible, and there is nothing to tell */
	SEND(void, id)(window, S("miniaturize:"), 0);
	pump(800);
	int minimized = SEND(signed char)(window, S("isMiniaturized"));
	expect("miniaturized", minimized ? 0 : VISIBLE, minimized);

	SEND(void, id)(window, S("deminiaturize:"), 0);
	pump(800);
	expect("deminiaturized", VISIBLE, minimized);

	SEND(void, signed char)(window, S("setIsVisible:"), 0);
	pump(500);
	expect("made-invisible", 0, 1);

	SEND(void, signed char)(window, S("setIsVisible:"), 1);
	pump(1000);
	expect("made-visible", VISIBLE, 1);

	/* without a turn of the run loop: whoever hears a closing window may be gone by the next one */
	SEND(void)(window, S("close"));
	expect("closed", 0, 1);
	pump(500);
	expect("after-close", 0, 0);

	if (failed)
		printf("PROBE-FAIL window-occlusion: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-occlusion: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
