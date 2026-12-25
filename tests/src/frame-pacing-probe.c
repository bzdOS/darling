/* frame-pacing-probe: a window whose layer marks itself while drawn is composited no faster than the display shows
 * frames, a change made while a frame is pending is drawn later, a display the program asks for is not held, a
 * compositor that never answers does not stop the window, one that keeps the buffers neither blocks the program
 * nor loses the frame, one that keeps those of the old size does not delay the frame of the new one, and a buffer
 * that cannot be allocated costs one frame and not the ones after it. A request of the compositor to close a window
 * reaches the delegate from the event loop, and not at all once the window is off screen. A window asked to
 * miniaturize that the compositor goes on showing is not reported hidden.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "FRAME-PACING <case> ok|FAIL (...)" and then "PROBE-OK frame-pacing: N cases" or
 * "PROBE-FAIL frame-pacing: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <dlfcn.h>
#include <signal.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/resource.h>
#include <mach/mach_time.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
/* WaylandShmBuffer of the backend */
typedef struct { void *wl_buffer; void *data; size_t size; int fd; int32_t width, height, stride; signed char busy; }
		Buffer;
#define MOST_BUFFERS 8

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
static int asked_to_close;
static Buffer *buffers; /* of the first window */
static int buffer_count;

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

/* the window stays, the question is only counted */
static signed char should_close(id self, SEL cmd, id sender)
{
	(void)self;
	(void)cmd;
	(void)sender;
	asked_to_close++;
	return 0;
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

static void still_waiting(int signal_number)
{
	static const char line[] = "FRAME-PACING held-buffers-do-not-block FAIL (-flushBuffer did not return)\n"
			"PROBE-FAIL frame-pacing: the main thread waits for a buffer release\n";

	(void)signal_number;
	write(1, line, sizeof line - 1);
	_exit(1);
}

/* the buffers the window has of one width */
static int of_width(int32_t width)
{
	int n = 0;

	for (int i = 0; i < buffer_count; i++)
		n += buffers[i].wl_buffer && buffers[i].width == width;
	return n;
}

struct kept { void *wl_buffer[MOST_BUFFERS]; signed char busy[MOST_BUFFERS]; };

/* marks the buffers of one width, or all for 0, as a compositor that keeps them does */
static struct kept keep(int32_t width)
{
	struct kept kept;

	for (int i = 0; i < buffer_count; i++) {
		int taken = buffers[i].wl_buffer && (!width || buffers[i].width == width);
		kept.wl_buffer[i] = taken ? buffers[i].wl_buffer : 0;
		kept.busy[i] = buffers[i].busy;
		if (taken)
			buffers[i].busy = 1;
	}
	return kept;
}

static void give_back(struct kept kept)
{
	for (int i = 0; i < buffer_count; i++)
		if (kept.wl_buffer[i] && buffers[i].wl_buffer == kept.wl_buffer[i])
			buffers[i].busy = kept.busy[i];
}

/* a frame drawn while the one before is kept takes a second buffer of the size */
static void two_of_width(id backing, int32_t width)
{
	if (of_width(width) >= 2)
		return;
	struct kept kept = keep(width);
	SEND(void)(backing, S("flushBuffer"));
	give_back(kept);
	pump(0.5);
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
	void *(*instance_variable)(id, const char *) = need(objc, "class_getInstanceVariable");
	ptrdiff_t (*variable_offset)(void *) = need(objc, "ivar_getOffset");
	const char *(*variable_type)(void *) = need(objc, "ivar_getTypeEncoding");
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

	id backing = SEND(id)(window[0], S("platformWindow"));
	void *variable = instance_variable(backend, "_buffers");
	if (!backing || !variable)
		die("the window backend has no buffers");
	buffers = (Buffer *)((char *)backing + variable_offset(variable));
	/* "[<count>{...}]" */
	const char *type = variable_type(variable);
	buffer_count = type && type[0] == '[' ? atoi(type + 1) : 0;
	if (buffer_count < 2 || buffer_count > MOST_BUFFERS)
		die("the buffers of the window backend are not an array this probe knows");
	int busy = 0;
	for (int i = 0; i < buffer_count; i++)
		busy += buffers[i].busy != 0;
	/* at most the one on screen */
	snprintf(detail, sizeof detail, "%d of %d buffers busy when idle", busy, buffer_count);
	res("releases-are-delivered", busy <= 1, detail);

	/* every buffer kept by the compositor, as one that sends no release leaves them */
	signed char was_busy[MOST_BUFFERS];
	for (int i = 0; i < buffer_count; i++) {
		was_busy[i] = buffers[i].busy;
		buffers[i].busy = 1;
	}
	signal(SIGALRM, still_waiting);
	alarm(5);
	start = now();
	SEND(void)(backing, S("flushBuffer"));
	alarm(0);
	double took = now() - start;
	snprintf(detail, sizeof detail, "-flushBuffer returned after %.3f s", took);
	res("held-buffers-do-not-block", took < 0.5, detail);

	before = draws[0];
	mark(0);
	pump(0.3);
	snprintf(detail, sizeof detail, "%d draws in 0.3 s", draws[0] - before);
	res("held-while-no-buffer-is-free", draws[0] == before, detail);

	/* the release of the first buffer the window has, as the compositor would send it */
	int one = 0;
	while (one < buffer_count - 1 && !buffers[one].wl_buffer)
		one++;
	for (int i = 0; i < buffer_count; i++)
		if (i != one)
			buffers[i].busy = was_busy[i];
	SEND(void, void *)(backing, S("_bufferReleased:"), buffers[one].wl_buffer);
	snprintf(detail, sizeof detail, "busy %d after the release", buffers[one].busy);
	res("release-presents-the-held-frame", buffers[one].busy == 1, detail);
	pump(0.5);
	snprintf(detail, sizeof detail, "%d draws after the release", draws[0] - before);
	res("held-pass-runs-after-the-release", draws[0] > before, detail);

	/* a buffer that cannot be allocated, while others are free: no release is due, so nothing may wait for one.
	 * A file size limit below the size of the new buffer makes the allocation itself fail */
	Rect own = { 100, 100, 160, 120 }, grown = { 100, 100, 400, 300 };
	struct rlimit unlimited, small;
	pump(0.5);
	SEND(void, Rect, signed char)(window[0], S("setFrame:display:"), grown, 0);
	SEND(void *)(backing, S("cgContext"));
	if (getrlimit(RLIMIT_FSIZE, &unlimited))
		die("getrlimit");
	small = unlimited;
	small.rlim_cur = 256 * 1024;
	fflush(stdout);
	signal(SIGXFSZ, SIG_IGN);
	if (setrlimit(RLIMIT_FSIZE, &small))
		die("setrlimit");
	SEND(void)(backing, S("flushBuffer"));
	setrlimit(RLIMIT_FSIZE, &unlimited);
	signal(SIGXFSZ, SIG_DFL);
	if (!of_width((int32_t)grown.w)) {
		signed char awaiting = SEND(signed char)(backing, S("isAwaitingFrame"));
		snprintf(detail, sizeof detail, "awaiting a frame %d after the flush that allocated nothing", awaiting);
		res("failed-allocation-is-not-waited-for", !awaiting, detail);
		before = draws[0];
		mark(0);
		pump(0.5);
		snprintf(detail, sizeof detail, "%d draws, %d buffers of the new width", draws[0] - before,
				of_width((int32_t)grown.w));
		res("next-frame-after-failed-allocation", draws[0] > before && of_width((int32_t)grown.w), detail);
	} else {
		printf("FRAME-PACING failed-allocation-is-not-waited-for skipped (the file size limit did not stop it)\n");
	}
	SEND(void, Rect, signed char)(window[0], S("setFrame:display:"), own, 1);
	pump(0.5);

	/* a compositor may keep the buffers of the old size until it has a frame of the new one */
	Rect other = { 100, 100, 208, 156 }, third = { 100, 100, 176, 136 };
	two_of_width(backing, (int32_t)own.w);
	struct kept kept = keep(0);
	SEND(void, Rect, signed char)(window[0], S("setFrame:display:"), other, 0);
	SEND(void *)(backing, S("cgContext"));
	SEND(void)(backing, S("flushBuffer"));
	int sent = 0;
	for (int i = 0; i < buffer_count; i++)
		sent += buffers[i].busy && buffers[i].width == (int32_t)other.w;
	snprintf(detail, sizeof detail, "%d frames of the new width on their way", sent);
	res("a-new-size-does-not-wait-for-the-buffers-of-the-old", sent > 0, detail);
	give_back(kept);
	SEND(void)(backing, S("flushBuffer"));
	pump(0.5);
	SEND(void, Rect, signed char)(window[0], S("setFrame:display:"), own, 1);
	pump(0.5);

	/* guard: two frames of one size on their way are the limit */
	two_of_width(backing, (int32_t)own.w);
	kept = keep(0);
	SEND(void)(backing, S("flushBuffer"));
	snprintf(detail, sizeof detail, "%d buffers of the present width", of_width((int32_t)own.w));
	res("two-frames-of-one-size-are-the-limit", of_width((int32_t)own.w) == 2, detail);
	/* the frame held just now is of the old size, and no release comes for it */
	before = draws[0];
	SEND(void, Rect, signed char)(window[0], S("setFrame:display:"), third, 0);
	mark(0);
	pump(0.5);
	snprintf(detail, sizeof detail, "%d draws, %d buffers of the new width", draws[0] - before,
			of_width((int32_t)third.w));
	res("a-frame-held-for-the-old-size-does-not-hold-the-new", draws[0] > before && of_width((int32_t)third.w), detail);
	give_back(kept);
	SEND(void)(backing, S("flushBuffer"));
	pump(0.5);
	SEND(void, Rect, signed char)(window[0], S("setFrame:display:"), own, 1);
	pump(0.5);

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

	/* xdg_toplevel.close, through the backend's own listener, as a dispatch of the display calls it */
	void *wayland = dlopen("/usr/lib/native/libwayland-client.dylib", RTLD_NOW | RTLD_GLOBAL);
	const void *(*listener_of)(void *) = need(wayland, "wl_proxy_get_listener");
	void *(*data_of)(void *) = need(wayland, "wl_proxy_get_user_data");
	variable = instance_variable(backend, "_xdgToplevel");
	if (!variable)
		die("the window backend has no toplevel");
	void *toplevel = *(void **)((char *)backing + variable_offset(variable));
	const struct { void *configure; void (*close)(void *, void *); } *listener = listener_of(toplevel);
	add_method(delegate_class, S("windowShouldClose:"), (void *)should_close, "c24@0:8@16");
	SEND(void, id)(window[0], S("setDelegate:"), delegate);
	listener->close(data_of(toplevel), toplevel);
	int at_once = asked_to_close;
	pump(0.5);
	snprintf(detail, sizeof detail, "asked %d times inside the listener, %d after the event loop", at_once,
			asked_to_close);
	res("close-is-asked-from-the-event-loop", at_once == 0 && asked_to_close == 1, detail);

	/* whether the window left the screen is told by its frames: a hidden one gets no done and draws once a second */
	SEND(void, id)(window[0], S("miniaturize:"), 0);
	redraw_itself(0, 1);
	pump(0.5);
	before = draws[0];
	pump(1.5);
	int shown = draws[0] - before >= (int)(rate / 4);
	unsigned long visible = SEND(unsigned long)(window[0], S("occlusionState")) & 2;
	signed char miniaturized = SEND(signed char)(window[0], S("isMiniaturized"));
	snprintf(detail, sizeof detail, "%d draws in 1.5 s, visible bit %lu, miniaturized %d", draws[0] - before, visible,
			miniaturized);
	res("miniaturize-answers-as-the-screen-does", shown ? visible && !miniaturized : !visible && miniaturized,
			detail);
	/* the window goes on redrawing itself: the cases below are about when it stops and starts again */
	SEND(void, id)(window[0], S("deminiaturize:"), 0);
	pump(0.3);

	SEND(void, id)(window[0], S("orderOut:"), 0);
	pump(0.2);
	before = draws[0];
	pump(1.3);
	snprintf(detail, sizeof detail, "%d draws in 1.3 s", draws[0] - before);
	res("ordered-out-draws-nothing", draws[0] == before, detail);

	/* a request that arrives while the window is being taken off screen, as in the roundtrip of -orderOut: */
	asked_to_close = 0;
	listener->close(data_of(toplevel), toplevel);
	pump(0.3);
	snprintf(detail, sizeof detail, "asked %d times", asked_to_close);
	res("close-of-an-ordered-out-window-is-dropped", asked_to_close == 0, detail);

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
