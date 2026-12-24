/* frame-pacing-probe: a window whose layer marks itself while drawn is composited no faster than the display shows
 * frames, a change made while a frame is pending is drawn later, a display the program asks for is not held, and a
 * compositor that never answers does not stop the window.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "FRAME-PACING <case> ok|FAIL (...)" and then "PROBE-OK frame-pacing: N cases" or
 * "PROBE-FAIL frame-pacing: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <dlfcn.h>
#include <mach/mach_time.h>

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

static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static id app, default_mode, delegate;
static id window[2], layer[2];
static int draws[2];
static int redraws_itself[2]; /* the draw of this layer marks it again */
static int version, drawn_version; /* what the program wants shown, and what the first layer last drew */
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL frame-pacing: %s: %s\n", what, why ? why : "");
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

static void draw_layer(id self, SEL cmd, id drawn, void *context)
{
	int i = drawn == layer[1];

	(void)self;
	(void)cmd;
	(void)context;
	draws[i]++;
	if (i == 0)
		drawn_version = version;
	if (redraws_itself[i])
		SEND(void)(drawn, S("setNeedsDisplay"));
}

/* one turn of the application's event loop, the way -run takes it */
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

static int pump_until_draw(int i, double seconds)
{
	int before = draws[i];
	double end = now() + seconds;

	while (draws[i] == before && now() < end)
		turn();
	return draws[i] != before;
}

static void res(const char *name, int ok, const char *detail)
{
	printf("FRAME-PACING %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void mark(int i) { SEND(void)(layer[i], S("setNeedsDisplay")); }

static void redraw_itself(int i, int on)
{
	redraws_itself[i] = on;
	if (on)
		mark(i);
}

static void open_window(int i, double x, int released_when_closed)
{
	Rect frame = { x, 100, 160, 120 }, inside = { 0, 0, 64, 64 };

	window[i] = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
			S("initWithContentRect:styleMask:backing:defer:"), frame, 1 | 2 | 4 | 8, 2, 0);
	if (!window[i])
		die("no window");
	SEND(void, signed char)(window[i], S("setReleasedWhenClosed:"), released_when_closed);
	id view = SEND(id)(window[i], S("contentView"));
	SEND(void, signed char)(view, S("setWantsLayer:"), 1);
	layer[i] = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));
	SEND(void, Rect)(layer[i], S("setFrame:"), inside);
	SEND(void, id)(layer[i], S("setDelegate:"), delegate);
	SEND(void, id)(SEND(id)(view, S("layer")), S("addSublayer:"), layer[i]);
	SEND(void, id)(window[i], S("makeKeyAndOrderFront:"), 0);
	mark(i);
}

/* draws of the layer over "seconds", against the rate of the display */
static void paced(const char *name, int i, int before, double seconds, double rate)
{
	char detail[128];
	int n = draws[i] - before;
	int most = (int)(rate * seconds * 1.25) + 3;
	int least = (int)(rate * seconds / 4);

	snprintf(detail, sizeof detail, "%d draws in %.2f s at %.0f Hz, allowed %d..%d", n, seconds, rate, least, most);
	res(name, n >= least && n <= most, detail);
}

/* in place of the backend's handler: the compositor's answer is lost */
static void no_answer(id self, SEL cmd) { (void)self; (void)cmd; }

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *graphics = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW | RTLD_GLOBAL);
	void *quartz = dlopen(FW "QuartzCore.framework/Versions/A/QuartzCore", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !cf || !foundation || !graphics || !quartz || !appkit)
		die("cannot load the frameworks");
	/* the behaviour library of the product, which replaces the event wait of the backend */
	dlopen("/usr/lib/AppKitExtras.dylib", RTLD_NOW | RTLD_GLOBAL);
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	void *(*replace_method)(id, SEL, void *, const char *) = need(objc, "class_replaceMethod");
	void *(*instance_method)(id, SEL) = need(objc, "class_getInstanceMethod");
	uint32_t (*main_display)(void) = need(graphics, "CGMainDisplayID");
	void *(*display_mode)(uint32_t) = need(graphics, "CGDisplayCopyDisplayMode");
	double (*refresh_rate)(void *) = need(graphics, "CGDisplayModeGetRefreshRate");
	pool_push();

	id delegate_class = allocate_class(C("NSObject"), "PacingProbeDelegate", 0);
	add_method(delegate_class, S("drawLayer:inContext:"), (void *)draw_layer, "v32@0:8@16^v24");
	register_class(delegate_class);
	delegate = SEND(id)(SEND(id)(C("PacingProbeDelegate"), S("alloc")), S("init"));

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	open_window(0, 100, 0);
	pump(1.0);
	if (!draws[0])
		die("the layer of a shown window was never drawn");

	void *mode = display_mode(main_display());
	double rate = mode ? refresh_rate(mode) : 0;
	if (rate < 1.0)
		rate = 60.0;
	char detail[128];

	redraw_itself(0, 1);
	pump(0.5);
	int before = draws[0];
	double start = now();
	pump(2.0);
	paced("self-redraw-at-the-display-rate", 0, before, now() - start, rate);
	redraw_itself(0, 0);
	pump(0.3);

	/* the second mark comes right after the commit of the first, while its frame is pending */
	version = 1;
	mark(0);
	int drawn = pump_until_draw(0, 2.0);
	version = 2;
	mark(0);
	pump(0.5);
	snprintf(detail, sizeof detail, "first mark drawn %d, last drawn version %d of 2", drawn, drawn_version);
	res("change-while-pending-is-drawn", drawn && drawn_version == 2, detail);

	id backend = C("WaylandWindow");
	if (!backend)
		die("the window backend is not WaylandWindow");
	void *answer = replace_method(backend, S("_frameDone"), (void *)no_answer, "v16@0:8");

	mark(0);
	drawn = pump_until_draw(0, 2.0);
	before = draws[0];
	mark(0);
	pump(0.3);
	snprintf(detail, sizeof detail, "%d draws in 0.3 s without an answer", draws[0] - before);
	res("held-while-pending", drawn && draws[0] == before, detail);

	before = draws[0];
	SEND(void, signed char)(SEND(id)(window[0], S("contentView")), S("setNeedsDisplay:"), 1);
	SEND(void)(window[0], S("displayIfNeeded"));
	snprintf(detail, sizeof detail, "%d draws at once", draws[0] - before);
	res("display-if-needed-is-not-held", draws[0] == before + 1, detail);

	redraw_itself(0, 1);
	before = draws[0];
	pump(2.5);
	snprintf(detail, sizeof detail, "%d draws in 2.5 s without any answer", draws[0] - before);
	res("no-answer-does-not-stop-the-window", draws[0] - before >= 2 && draws[0] - before <= 6, detail);
	redraw_itself(0, 0);
	if (answer)
		replace_method(backend, S("_frameDone"), answer, "v16@0:8");
	pump(1.2);

	open_window(1, 400, 1);
	pump(1.0);
	redraw_itself(0, 1);
	redraw_itself(1, 1);
	pump(0.5);
	before = draws[0];
	int before_second = draws[1];
	start = now();
	pump(1.5);
	double span = now() - start;
	paced("two-windows-first", 0, before, span, rate);
	paced("two-windows-second", 1, before_second, span, rate);

	/* closed with a frame pending: the window goes away, the other one keeps drawing */
	drawn = pump_until_draw(1, 2.0);
	redraws_itself[1] = 0;
	SEND(void)(window[1], S("close"));
	before = draws[0];
	pump(1.0);
	snprintf(detail, sizeof detail, "%d draws of the other window in 1 s", draws[0] - before);
	res("close-while-pending", drawn && draws[0] - before >= (int)(rate / 4), detail);

	Rect larger = { 100, 100, 240, 180 };
	before = draws[0];
	SEND(void, Rect, signed char)(window[0], S("setFrame:display:"), larger, 1);
	pump(1.0);
	snprintf(detail, sizeof detail, "%d draws in 1 s after the resize", draws[0] - before);
	res("resize-keeps-drawing", draws[0] - before >= (int)(rate / 4), detail);

	SEND(void, id)(window[0], S("orderOut:"), 0);
	pump(0.2);
	before = draws[0];
	pump(1.3);
	snprintf(detail, sizeof detail, "%d draws in 1.3 s", draws[0] - before);
	res("ordered-out-draws-nothing", draws[0] == before, detail);

	/* a backend without -_presentFrame cannot map a window a second time, and the compositor would drop us */
	if (instance_method(backend, S("_presentFrame"))) {
		SEND(void, id)(window[0], S("orderFront:"), 0);
		mark(0);
		pump(1.0);
		snprintf(detail, sizeof detail, "%d draws in 1 s", draws[0] - before);
		res("ordered-in-again-draws", draws[0] - before >= (int)(rate / 4), detail);
	} else {
		printf("FRAME-PACING ordered-in-again-draws skipped (the backend cannot map a window again)\n");
	}

	if (failed)
		printf("PROBE-FAIL frame-pacing: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK frame-pacing: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
