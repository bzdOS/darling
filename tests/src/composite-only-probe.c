/* composite-only-probe: a change of a layer is composited without any view drawing, a view marked for display is
 * drawn alone and once, and the pixels of the window after either are those of a full redraw. A view that moves,
 * resizes or leaves takes the picture of its layers with it, and a pass that moved pixels on the window while it drew
 * is followed by a full one.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "COMPOSITE-ONLY <case> ok|FAIL (...)" and then "PROBE-OK composite-only: N cases" or
 * "PROBE-FAIL composite-only: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include <mach/mach_time.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static void (*fill_color)(void *, double, double, double, double);
static void (*fill_rect)(void *, Rect);
static void *(*color_space)(void);
static void *(*bitmap_create)(void *, size_t, size_t, size_t, size_t, void *, uint32_t);
static void *(*bitmap_image)(void *);
static unsigned char *(*bitmap_data)(void *);
static size_t (*bitmap_height)(void *);
static size_t (*bitmap_stride)(void *);

/* the content view, two layer backed views and a view hosting a layer */
enum { CONTENT, FIRST, SECOND, HOST, VIEWS };
static id app, default_mode, window, view[VIEWS], hosted;
static int draws[VIEWS];
static int version; /* selects the colour the content view draws */
static int translucent; /* the second view draws at half alpha */
static int scrolls; /* the second view moves pixels, by nothing, the next time it draws */
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL composite-only: %s: %s\n", what, why ? why : "");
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

static int which(id self)
{
	for (int i = 0; i < VIEWS; i++)
		if (view[i] == self)
			return i;
	return -1;
}

static void draw_view(id self, SEL cmd, Rect dirty)
{
	int i = which(self);
	void *port = SEND(void *)(SEND(id)(C("NSGraphicsContext"), S("currentContext")), S("graphicsPort"));
	Rect all = { 0, 0, 2000, 2000 }; /* the context clips to the view */

	(void)cmd;
	(void)dirty;
	if (i < 0)
		return;
	draws[i]++;
	if (i == CONTENT)
		fill_color(port, version ? 0.9 : 0.2, 0.2, version ? 0.2 : 0.9, 1);
	else
		fill_color(port, 0.1 * i, 0.7, 0.3, i == SECOND && translucent ? 0.5 : 1);
	fill_rect(port, all);
	if (i == SECOND && scrolls) {
		Rect some = { 0, 0, 10, 10 };
		Size none = { 0, 0 };

		scrolls = 0;
		SEND(void, Rect, Size)(self, S("scrollRect:by:"), some, none);
	}
}

/* only the content view paints everything under the others */
static signed char is_opaque(id self, SEL cmd)
{
	(void)cmd;
	return self == view[CONTENT];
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

static void *window_port(void)
{
	return SEND(void *)(SEND(id)(window, S("graphicsContext")), S("graphicsPort"));
}

static unsigned char *snapshot(size_t *size)
{
	void *port = window_port();
	unsigned char *copy;

	*size = bitmap_height(port) * bitmap_stride(port);
	copy = malloc(*size);
	if (!copy || !bitmap_data(port))
		die("cannot read the window");
	memcpy(copy, bitmap_data(port), *size);
	return copy;
}

/* the pixel of the window at a point of a view */
static uint32_t pixel(int i, double x, double y)
{
	Point at = { x, y };
	Point in_window = SEND(Point, Point, id)(view[i], S("convertPoint:toView:"), at, 0);
	void *port = window_port();
	size_t row = bitmap_height(port) - 1 - (size_t)in_window.y;
	uint32_t value;

	memcpy(&value, bitmap_data(port) + row * bitmap_stride(port) + (size_t)in_window.x * 4, 4);
	return value;
}

static void res(const char *name, int ok, const char *detail)
{
	printf("COMPOSITE-ONLY %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void forget_draws(void) { memset(draws, 0, sizeof draws); }

/* after the change: the views drew as often as told, the window holds what a full redraw holds, and so does whatever
 * else is asked of the case. That is read once the change is shown, hence the macro: an argument of a function would be
 * read before the event loop ran. */
#define check(name, content, first, second, also) \
	do { \
		pump(0.6); \
		check_shown(name, content, first, second, also); \
	} while (0)

static void check_shown(const char *name, int content, int first, int second, int also)
{
	char detail[192];
	size_t size, full_size, at, different = 0;
	int counted[VIEWS];

	memcpy(counted, draws, sizeof draws);
	unsigned char *shown = snapshot(&size);

	SEND(void)(window, S("display"));
	unsigned char *full = snapshot(&full_size);

	if (size != full_size)
		die("the window changed its size under the probe");
	for (at = 0; at < size; at++)
		different += shown[at] != full[at];
	snprintf(detail, sizeof detail, "draws content %d first %d second %d host %d, wanted %d %d %d 0; %zu bytes differ, "
			"the rest %s", counted[CONTENT], counted[FIRST], counted[SECOND], counted[HOST], content, first,
			second, different, also ? "holds" : "does not hold");
	res(name, counted[CONTENT] == content && counted[FIRST] == first && counted[SECOND] == second &&
			counted[HOST] == 0 && different == 0 && also, detail);
	free(shown);
	free(full);
	pump(0.4);
	forget_draws();
}

static id image(double red, double green, double blue, double alpha)
{
	Rect all = { 0, 0, 80, 60 };
	/* premultiplied first, host byte order */
	void *bitmap = bitmap_create(0, 80, 60, 8, 0, color_space(), 2 | (2 << 12));

	fill_color(bitmap, red, green, blue, alpha);
	fill_rect(bitmap, all);
	return bitmap_image(bitmap);
}

static void set_contents(id contents)
{
	SEND(void)(C("CATransaction"), S("begin"));
	SEND(void, signed char)(C("CATransaction"), S("setDisableActions:"), 1);
	SEND(void, id)(hosted, S("setContents:"), contents);
	SEND(void)(C("CATransaction"), S("commit"));
}

static void mark(int i) { SEND(void, signed char)(view[i], S("setNeedsDisplay:"), 1); }

static void mark_rect(int i, double x, double y, double w, double h)
{
	Rect r = { x, y, w, h };

	SEND(void, Rect)(view[i], S("setNeedsDisplayInRect:"), r);
}

static id make_view(double x, double y, double w, double h)
{
	Rect frame = { x, y, w, h };

	return SEND(id, Rect)(SEND(id)(C("CompositeProbeView"), S("alloc")), S("initWithFrame:"), frame);
}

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
	fill_color = need(graphics, "CGContextSetRGBFillColor");
	fill_rect = need(graphics, "CGContextFillRect");
	color_space = need(graphics, "CGColorSpaceCreateDeviceRGB");
	bitmap_create = need(graphics, "CGBitmapContextCreate");
	bitmap_image = need(graphics, "CGBitmapContextCreateImage");
	bitmap_data = need(graphics, "CGBitmapContextGetData");
	bitmap_height = need(graphics, "CGBitmapContextGetHeight");
	bitmap_stride = need(graphics, "CGBitmapContextGetBytesPerRow");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	pool_push();

	id view_class = allocate_class(C("NSView"), "CompositeProbeView", 0);
	add_method(view_class, S("drawRect:"), (void *)draw_view, "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
	add_method(view_class, S("isOpaque"), (void *)is_opaque, "c16@0:8");
	register_class(view_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	Rect frame = { 100, 100, 320, 240 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
			S("initWithContentRect:styleMask:backing:defer:"), frame, 1 | 2 | 4 | 8, 2, 0);
	if (!window)
		die("no window");
	view[CONTENT] = make_view(0, 0, 320, 240);
	view[FIRST] = make_view(10, 10, 80, 60);
	view[SECOND] = make_view(100, 10, 80, 60);
	view[HOST] = make_view(190, 10, 80, 60);
	SEND(void, id)(window, S("setContentView:"), view[CONTENT]);
	for (int i = FIRST; i < VIEWS; i++)
		SEND(void, id)(view[CONTENT], S("addSubview:"), view[i]);
	SEND(void, signed char)(view[FIRST], S("setWantsLayer:"), 1);
	SEND(void, signed char)(view[SECOND], S("setWantsLayer:"), 1);
	hosted = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));
	set_contents(image(1, 0, 0, 1));
	SEND(void, id)(view[HOST], S("setLayer:"), hosted);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1.5);
	if (!draws[CONTENT] || !draws[FIRST] || !draws[SECOND])
		die("the views of a shown window were never drawn");
	forget_draws();

	uint32_t before = pixel(HOST, 40, 30);
	set_contents(image(0, 1, 0, 1));
	pump(0.3);
	check("layer-change-draws-no-view", 0, 0, 0, pixel(HOST, 40, 30) != before);

	mark(FIRST);
	check("marked-layer-view-draws-alone", 0, 1, 0, 1);

	mark_rect(FIRST, 5, 5, 10, 10);
	check("marked-rect-of-a-layer-view", 0, 1, 0, 1);

	mark(CONTENT);
	check("marked-content-keeps-the-stores", 1, 0, 0, 1);

	before = pixel(HOST, 40, 30);
	mark(FIRST);
	set_contents(image(0, 0, 1, 1));
	pump(0.3);
	check("mark-and-layer-change-together", 0, 1, 0, pixel(HOST, 40, 30) != before);

	set_contents(image(0.5, 0, 0, 0.5));
	pump(0.3);
	set_contents(image(0, 0.5, 0, 0.5));
	check("translucent-layer-is-not-doubled", 0, 0, 0, 1);

	Point moved = { 190, 120 };
	SEND(void, Point)(view[HOST], S("setFrameOrigin:"), moved);
	set_contents(image(0.6, 0.6, 0, 1));
	pump(0.3);
	check("moved-layer-leaves-nothing-behind", 0, 0, 0, pixel(HOST, 40, 30) != pixel(CONTENT, 12, 200));

	/* a pass for a mark between a move and the change that is told must not forget the old place */
	Point back = { 190, 10 };
	SEND(void, Point)(view[HOST], S("setFrameOrigin:"), back);
	mark(FIRST);
	SEND(void)(window, S("displayIfNeeded"));
	set_contents(image(0.6, 0, 0.6, 1));
	pump(0.3);
	check("pass-between-a-move-and-a-layer-change", 0, 1, 0, pixel(HOST, 40, 30) != pixel(CONTENT, 12, 200));

	uint32_t left = pixel(CONTENT, 12, 200), right = pixel(CONTENT, 290, 200);
	version = 1;
	mark_rect(CONTENT, 2, 190, 20, 20);
	mark_rect(CONTENT, 280, 190, 20, 20);
	pump(0.6);
	{
		char detail[128];
		int both = pixel(CONTENT, 12, 200) != left && pixel(CONTENT, 290, 200) != right;

		snprintf(detail, sizeof detail, "content %d first %d second %d draws, both rects changed %d",
				draws[CONTENT], draws[FIRST], draws[SECOND], both);
		res("two-marked-rects", both && draws[CONTENT] == 1 && !draws[FIRST] && !draws[SECOND], detail);
	}
	mark(CONTENT);
	pump(0.6);
	forget_draws();

	Rect larger = { 100, 100, 440, 340 };
	SEND(void, Rect, signed char)(window, S("setFrame:display:"), larger, 1);
	pump(1.2);
	forget_draws();
	set_contents(image(0, 0.6, 0.6, 1));
	check("layer-change-after-a-resize", 0, 0, 0, 1);

	/* a half transparent store composited over its own earlier picture shows it */
	translucent = 1;
	mark(SECOND);
	pump(0.6);
	mark(CONTENT);
	pump(0.6);
	forget_draws();
	scrolls = 1;
	mark(SECOND);
	check("pixels-moved-while-drawing-are-repaired-by-a-full-pass", 1, 0, 1, !scrolls);
	translucent = 0;
	mark(SECOND);
	pump(0.6);
	mark(CONTENT);
	pump(0.6);
	forget_draws();

	/* nothing but the frame changes from here on: no layer is told and no view is marked by hand */
	Point away = { 190, 120 };
	SEND(void, Point)(view[HOST], S("setFrameOrigin:"), away);
	check("a-moved-layer-view-is-composited-at-its-new-place", 0, 0, 0,
			pixel(HOST, 40, 30) != pixel(CONTENT, 12, 200) && pixel(CONTENT, 230, 40) == pixel(CONTENT, 12, 200));

	Size smaller = { 60, 40 };
	SEND(void, Size)(view[FIRST], S("setFrameSize:"), smaller);
	check("a-resized-layer-view-draws-again", 0, 1, 0, pixel(CONTENT, 80, 60) == pixel(CONTENT, 12, 200));

	Rect spot = { 20, 150, 100, 70 }, inside = { 10, 10, 40, 30 };
	id box = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), spot);
	id carried = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), inside);
	id carried_layer = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));
	SEND(void, id)(carried_layer, S("setContents:"), image(0, 0.9, 0.9, 1));
	SEND(void, id)(carried, S("setLayer:"), carried_layer);
	SEND(void, id)(box, S("addSubview:"), carried);
	SEND(void, id)(view[CONTENT], S("addSubview:"), box);
	mark(CONTENT);
	pump(0.6);
	forget_draws();
	uint32_t shown_there = pixel(CONTENT, 40, 175);
	if (shown_there == pixel(CONTENT, 12, 200))
		die("the layer under a plain view was never composited");
	Point lower = { 20, 250 };
	SEND(void, Point)(box, S("setFrameOrigin:"), lower);
	check("a-layer-under-a-moved-plain-view-follows", 0, 0, 0,
			pixel(CONTENT, 40, 175) == pixel(CONTENT, 12, 200) && pixel(CONTENT, 40, 275) == shown_there);

	/* moved and taken out before anything is composited: what is left is at the old place */
	SEND(void, Point)(view[HOST], S("setFrameOrigin:"), back);
	SEND(void)(view[HOST], S("removeFromSuperview"));
	check("a-removed-layer-view-leaves-nothing-behind", 1, 0, 0,
			pixel(CONTENT, 230, 150) == pixel(CONTENT, 12, 200));

	if (failed)
		printf("PROBE-FAIL composite-only: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK composite-only: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
