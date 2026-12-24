/* window-resize-animation-probe: an animated change of a window frame is complete when the call returns, one made
 * from an observer of the notifications of another does not raise, the later change wins, an animated change announces
 * itself around the change and a plain one does not, and the resize time grows with the distance.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "WINDOW-RESIZE <case> ok|FAIL (...)" and then "PROBE-OK window-resize-animation: N cases" or
 * "PROBE-FAIL window-resize-animation: F of N cases failed"; exit code 0 / 1. An uncaught exception ends it in the
 * case that was announced last. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <mach/mach_time.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static void (*msg_stret)(Rect *, id, SEL);
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static id app, default_mode, window;
static int finished;       /* NSWindowDidAnimateNotification seen */
static int on_resize;      /* set next_frame from the next didResize */
static int on_finish;      /* animate to next_frame from the next didAnimate */
static Rect next_frame;
/* the notifications of the window, a letter each: will animate, resized, moved, animating, did animate */
static char heard[32];
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-resize-animation: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static double now(void)
{
	static mach_timebase_info_data_t timebase;

	if (timebase.denom == 0)
		mach_timebase_info(&timebase);
	return (double)mach_absolute_time() * timebase.numer / timebase.denom / 1e9;
}

static void turn(void)
{
	void *pool = pool_push();
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.002);
	id event = SEND(id, unsigned long, id, id, signed char)(app,
			S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, default_mode, 1);

	if (event)
		SEND(void, id)(app, S("sendEvent:"), event);
	pool_pop(pool);
}

static void pump(double seconds)
{
	double end = now() + seconds;

	do
		turn();
	while (now() < end);
}

static void set(Rect frame, int animate)
{
	SEND(void, Rect, signed char, signed char)(window, S("setFrame:display:animate:"), frame, 1, animate);
}

static void hear(char letter)
{
	size_t used = strlen(heard);
	if (used + 1 < sizeof heard) {
		heard[used] = letter;
		heard[used + 1] = 0;
	}
}

static void will_animate(id self, SEL cmd, id note) { hear('w'); }
static void did_move(id self, SEL cmd, id note) { hear('m'); }
static void animating(id self, SEL cmd, id note) { hear('g'); }

static void did_resize(id self, SEL cmd, id note)
{
	(void)self;
	(void)cmd;
	(void)note;
	hear('r');
	if (on_resize) {
		on_resize = 0;
		set(next_frame, 0);
	}
}

static void did_animate(id self, SEL cmd, id note)
{
	(void)self;
	(void)cmd;
	(void)note;
	hear('d');
	finished++;
	if (on_finish) {
		on_finish = 0;
		set(next_frame, 1);
	}
}

static void expect_frame(const char *name, Rect wanted, int notified)
{
	Rect at_once, later;
	char detail[192];

	msg_stret(&at_once, window, S("frame"));
	pump(1.0);
	msg_stret(&later, window, S("frame"));
	snprintf(detail, sizeof detail,
			"%.0fx%.0f+%.0f+%.0f at once, %.0fx%.0f+%.0f+%.0f later, wanted %.0fx%.0f+%.0f+%.0f; "
			"%d finished, wanted %d",
			at_once.w, at_once.h, at_once.x, at_once.y, later.w, later.h, later.x, later.y,
			wanted.w, wanted.h, wanted.x, wanted.y, finished, notified);
	int ok = !memcmp(&at_once, &wanted, sizeof wanted) && !memcmp(&later, &wanted, sizeof wanted) &&
			finished == notified;
	printf("WINDOW-RESIZE %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	failed += !ok;
}

/* what is heard while the frame changes, with and without animation */
static void expect_announced(const char *name, Rect from, Rect to)
{
	char animated[sizeof heard];

	set(from, 0);
	heard[0] = 0;
	set(to, 1);
	strcpy(animated, heard);
	set(from, 0);
	heard[0] = 0;
	set(to, 0);

	int ok = !strcmp(animated, "wrmgd") && !strcmp(heard, "rm");

	printf("WINDOW-RESIZE %s %s (animated [%s], plain [%s])\n", name, ok ? "ok" : "FAIL", animated, heard);
	fflush(stdout);
	total++;
	failed += !ok;
}

static void expect_time(const char *name, double grow, double wanted)
{
	Rect frame;
	msg_stret(&frame, window, S("frame"));
	frame.w += grow;

	double seconds = SEND(double, Rect)(window, S("animationResizeTime:"), frame);
	int ok = seconds > wanted - 0.001 && seconds < wanted + 0.001;

	printf("WINDOW-RESIZE %s %s (%.3f s, wanted %.3f s)\n", name, ok ? "ok" : "FAIL", seconds, wanted);
	fflush(stdout);
	total++;
	failed += !ok;
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	dlopen("/usr/lib/AppKitExtras.dylib", RTLD_NOW | RTLD_GLOBAL);
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	pool_push();

	id observer_class = allocate_class(C("NSObject"), "ResizeProbeObserver", 0);
	add_method(observer_class, S("didResize:"), (void *)did_resize, "v24@0:8@16");
	add_method(observer_class, S("didAnimate:"), (void *)did_animate, "v24@0:8@16");
	add_method(observer_class, S("willAnimate:"), (void *)will_animate, "v24@0:8@16");
	add_method(observer_class, S("didMove:"), (void *)did_move, "v24@0:8@16");
	add_method(observer_class, S("animating:"), (void *)animating, "v24@0:8@16");
	register_class(observer_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	Rect content = { 100, 100, 320, 240 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
			S("initWithContentRect:styleMask:backing:defer:"), content, 1 | 2 | 4 | 8, 2, 0);
	if (!window)
		die("no window");
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1.0);

	id observer = SEND(id)(SEND(id)(C("ResizeProbeObserver"), S("alloc")), S("init"));
	id center = SEND(id)(C("NSNotificationCenter"), S("defaultCenter"));
	SEND(void, id, SEL, id, id)(center, S("addObserver:selector:name:object:"), observer, S("didResize:"),
			*(id *)need(appkit, "NSWindowDidResizeNotification"), window);
	SEND(void, id, SEL, id, id)(center, S("addObserver:selector:name:object:"), observer, S("didAnimate:"),
			*(id *)need(appkit, "NSWindowDidAnimateNotification"), window);
	SEND(void, id, SEL, id, id)(center, S("addObserver:selector:name:object:"), observer, S("willAnimate:"),
			*(id *)need(appkit, "NSWindowWillAnimateNotification"), window);
	SEND(void, id, SEL, id, id)(center, S("addObserver:selector:name:object:"), observer, S("didMove:"),
			*(id *)need(appkit, "NSWindowDidMoveNotification"), window);
	SEND(void, id, SEL, id, id)(center, S("addObserver:selector:name:object:"), observer, S("animating:"),
			*(id *)need(appkit, "NSWindowAnimatingNotification"), window);

	Rect start = { 100, 100, 320, 260 }, grown = { 130, 80, 470, 390 }, other = { 100, 100, 600, 390 };

	set(start, 0);
	finished = 0;
	expect_time("time-of-150-points", 150, 0.2);
	expect_time("time-of-300-points", 300, 0.4);
	expect_time("time-of-no-change", 0, 0);

	set(grown, 1);
	expect_frame("complete-on-return", grown, 1);

	expect_announced("an-animated-change-is-announced-around-the-change", start, grown);

	set(start, 0);
	finished = 0;
	on_resize = 1;
	next_frame = other;
	set(grown, 1);
	expect_frame("change-from-a-resize-observer-wins", other, 1);

	printf("WINDOW-RESIZE animate-from-did-animate runs\n");
	fflush(stdout);
	set(start, 0);
	finished = 0;
	on_finish = 1;
	next_frame = other;
	set(grown, 1);
	expect_frame("animate-from-did-animate", other, 2);

	if (failed)
		printf("PROBE-FAIL window-resize-animation: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-resize-animation: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
