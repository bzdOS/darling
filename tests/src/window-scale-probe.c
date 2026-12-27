/* window-scale-probe: the Wayland output scale reaches the screen and the window buffer.
 * backingScaleFactor is the integer wl_output scale (1 or 2); point/pixel conversions scale by it, the
 * AppKit screen frame is in points (mode pixels / scale), and point coordinates are not multiplied again.
 * The window is mapped and pumped like the neighboring window probes, so window.screen and the window
 * scale are real (never a counted "n/a"). The default gate run is sway at scale 1 (identity: green with or
 * without the HiDPI patch); the scale-2 live run sets `swaymsg output <name> scale 2`, where the unpatched
 * factor=1.0, physical-pixel frame and 1x buffer make the factor/mode-pixel/half-point cases FAIL. The
 * independent mode check compares screen points * factor against CGDisplayModeGetPixelWidth/Height.
 * libSystem only; AppKit/Foundation/CoreGraphics and objc_msgSend are loaded at run time, as in
 * field-editor-probe.c. Prints "WINDOW-SCALE <case> ok|FAIL (<detail>)" and then
 * "PROBE-OK window-scale: N cases" or "PROBE-FAIL window-scale: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef unsigned int CGDirectDisplayID;
typedef const void *CGDisplayModeRef;

static void *msg, *msg_stret, *appkit_handle;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, run_mode;
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-scale: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

/* CoreGraphics is a dependency of AppKit (loaded RTLD_GLOBAL); try the framework image, the AppKit
 * handle and the global scope before giving up. */
static void *cg_symbol(const char *name)
{
	void *cg = dlopen(FW "CoreGraphics.framework/CoreGraphics", RTLD_NOW | RTLD_GLOBAL);
	void *p = cg ? dlsym(cg, name) : NULL;
	if (!p && appkit_handle)
		p = dlsym(appkit_handle, name);
	if (!p)
		p = dlsym(RTLD_DEFAULT, name);
	if (!p)
		die(name);
	return p;
}

/* Same lookup, but a missing symbol is NULL instead of a program exit:
 * the PixelWidth/PixelHeight stubs are optional, a missing one is the
 * red case, not the end of the probe. */
static void *cg_try_symbol(const char *name)
{
	void *cg = dlopen(FW "CoreGraphics.framework/CoreGraphics", RTLD_NOW | RTLD_GLOBAL);
	void *p = cg ? dlsym(cg, name) : NULL;
	if (!p && appkit_handle)
		p = dlsym(appkit_handle, name);
	if (!p)
		p = dlsym(RTLD_DEFAULT, name);
	return p;
}

static int near(double a, double b) { return a - b < 1e-6 && b - a < 1e-6; }

static double scale_of(id object)
{
	if (!object)
		return -1.0;
	signed char yes = SEND(signed char, SEL)(object, S("respondsToSelector:"), S("backingScaleFactor"));
	if (!yes)
		return -1.0;
	return SEND(double)(object, S("backingScaleFactor"));
}

static Rect rect_of(id object, const char *name)
{
	Rect out = { -1, -1, -1, -1 };
	if (object)
		((void (*)(Rect *, id, SEL))msg_stret)(&out, object, S(name));
	return out;
}

static Rect convert_rect(id object, const char *name, Rect in)
{
	Rect out = { -1, -1, -1, -1 };
	if (object)
		((void (*)(Rect *, id, SEL, Rect))msg_stret)(&out, object, S(name), in);
	return out;
}

static void res(const char *name, int ok, double factor, const char *detail)
{
	printf("WINDOW-SCALE %s %s (scale %.1f; %s)\n", name, ok ? "ok" : "FAIL", factor, detail ? detail : "");
	fflush(stdout);
	total++;
	failed += !ok;
}

/* 4x4 points at two pixels a point are 64 pixels, inside a transparency layer as well; scaled twice they are 256. */
static void layer_case(double factor)
{
	void *(*space)(void) = cg_symbol("CGColorSpaceCreateDeviceRGB");
	void *(*make)(void *, size_t, size_t, size_t, size_t, void *, unsigned) = cg_symbol("CGBitmapContextCreate");
	void (*begin)(void *, void *) = cg_symbol("CGContextBeginTransparencyLayer");
	void (*end)(void *) = cg_symbol("CGContextEndTransparencyLayer");
	void (*color)(void *, double, double, double, double) = cg_symbol("CGContextSetRGBFillColor");
	void (*fill)(void *, Rect) = cg_symbol("CGContextFillRect");
	void (*scale)(void *, double) = cg_try_symbol("O2ContextApplyUserToDeviceScale");
	static unsigned char bits[32 * 32 * 4];
	void *context = make(bits, 32, 32, 8, 32 * 4, space(), 1 /* premultiplied last */);
	int painted = 0;
	char detail[96];

	if (!context || !scale) {
		res("layer-is-not-scaled-twice", 0, factor, context ? "no O2ContextApplyUserToDeviceScale" : "no bitmap context");
		return;
	}
	scale(context, 2.0);
	begin(context, NULL);
	color(context, 1, 0, 0, 1);
	fill(context, (Rect){ 0, 0, 4, 4 });
	end(context);
	for (int i = 0; i < 32 * 32; i++)
		painted += bits[i * 4 + 3] != 0;
	snprintf(detail, sizeof(detail), "%d pixels painted, 64 expected", painted);
	res("layer-is-not-scaled-twice", painted == 64, factor, detail);
}

/* Same as layer-is-not-scaled-twice but without transparency layer: tests the scale itself, not layer errors. */
static void fill_case(double factor)
{
	void *(*space)(void) = cg_symbol("CGColorSpaceCreateDeviceRGB");
	void *(*make)(void *, size_t, size_t, size_t, size_t, void *, unsigned) = cg_symbol("CGBitmapContextCreate");
	void (*color)(void *, double, double, double, double) = cg_symbol("CGContextSetRGBFillColor");
	void (*fill)(void *, Rect) = cg_symbol("CGContextFillRect");
	void (*scale)(void *, double) = cg_try_symbol("O2ContextApplyUserToDeviceScale");
	static unsigned char bits[32 * 32 * 4];
	void *context = make(bits, 32, 32, 8, 32 * 4, space(), 1 /* premultiplied last */);
	int painted = 0;
	char detail[96];

	if (!context || !scale) {
		res("fill-is-scaled-once", 0, factor, context ? "no O2ContextApplyUserToDeviceScale" : "no bitmap context");
		return;
	}
	scale(context, 2.0);
	color(context, 1, 0, 0, 1);
	fill(context, (Rect){ 0, 0, 4, 4 });
	for (int i = 0; i < 32 * 32; i++)
		painted += bits[i * 4 + 3] != 0;
	snprintf(detail, sizeof(detail), "%d pixels painted, 64 expected", painted);
	res("fill-is-scaled-once", painted == 64, factor, detail);
}

/* run the event loop until *count is set, at most milliseconds (as in window-compositor-size-probe) */
static void pump(int milliseconds)
{
	for (int i = 0; i < milliseconds / 50; i++) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.05);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
		    S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	appkit_handle = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);

	if (!objc || !foundation || !appkit_handle)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	id screen = SEND(id)(C("NSScreen"), S("mainScreen"));
	double factor = scale_of(screen);

	CGDirectDisplayID (*cg_main_id)(void) = cg_symbol("CGMainDisplayID");
	CGDisplayModeRef (*cg_copy_mode)(CGDirectDisplayID) = cg_symbol("CGDisplayCopyDisplayMode");
	size_t (*cg_mode_pixels_w)(CGDisplayModeRef) = (size_t (*)(CGDisplayModeRef)) cg_try_symbol("CGDisplayModeGetPixelWidth");
	size_t (*cg_mode_pixels_h)(CGDisplayModeRef) = (size_t (*)(CGDisplayModeRef)) cg_try_symbol("CGDisplayModeGetPixelHeight");
	size_t (*cg_mode_w)(CGDisplayModeRef) = (size_t (*)(CGDisplayModeRef)) cg_try_symbol("CGDisplayModeGetWidth");
	size_t (*cg_mode_h)(CGDisplayModeRef) = (size_t (*)(CGDisplayModeRef)) cg_try_symbol("CGDisplayModeGetHeight");
	void (*cg_mode_release)(CGDisplayModeRef) = cg_symbol("CGDisplayModeRelease");

	/* START_WINDOW_SCALE_PROBE */
	if (factor < 1.0 || !near(factor, (double)(long long)(factor + 0.5))) {
		res("output-scale", 0, factor, "backingScaleFactor is not a positive integer wl_output scale");
	} else {
		res("output-scale", 1, factor, factor > 1.5 ? "compositor output is HiDPI" : "compositor output is 1x");
	}

	/* A real mapped window: its screen and window scale are read after the event loop maps it. */
	id window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), (Rect){ 100, 100, 300, 200 }, 0UL, 2UL, 0);
	if (window) {
		SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
		SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
		pump(1500);
		id winScreen = SEND(id)(window, S("screen"));
		double winFactor = scale_of(window);
		if (winScreen && winFactor >= 1.0)
			res("window-matches-screen-scale", near(winFactor, factor), factor,
			    "mapped window backingScaleFactor equals the screen factor");
		else
			res("window-matches-screen-scale", 0, factor,
			    "window did not map to a screen or exposes no backingScaleFactor");
	} else {
		res("window-matches-screen-scale", 0, factor, "NSWindow alloc/init returned nil");
	}

	/* A point rect converts to factor x pixels in the backing buffer: scale 1 buffer = window, scale 2 x2. */
	Rect points = { 10, 20, 40, 30 };
	id conv = window ? window : screen;
	Rect pixels = convert_rect(conv, "convertRectToBacking:", points);
	int buffer_size_ok = near(pixels.x, points.x * factor) && near(pixels.y, points.y * factor) &&
	    near(pixels.w, points.w * factor) && near(pixels.h, points.h * factor);
	res("backing-buffer-is-points-times-scale", buffer_size_ok, factor,
	    "convertRectToBacking scales origin and size by the output factor");

	/* Mouse and xdg sizes arrive in points; a backing round trip returns the same points, never a double scale. */
	Rect back = convert_rect(conv, "convertRectFromBacking:", pixels);
	int points_kept = near(back.x, points.x) && near(back.y, points.y) &&
	    near(back.w, points.w) && near(back.h, points.h);
	res("point-coordinates-survive-the-backing-round-trip", points_kept, factor,
	    "fromBacking(toBacking(points)) == points; pointer/xdg coordinates are not multiplied");

	/* A line 1/factor points wide occupies exactly one backing pixel (half a point at scale 2, one at scale 1). */
	Rect half = convert_rect(conv, "convertRectToBacking:", (Rect){ 0, 0, 1.0 / factor, 1.0 });
	res("half-point-line-is-one-pixel", near(half.w, 1.0), factor,
	    "1/factor points convert to a one-pixel backing width");

	/* Independent of convertRectToBacking: the AppKit screen frame is in points, so frame * factor is the
	 * physical output mode size reported by CoreGraphics (wl_output mode), not the same conversion twice. */
	Rect frame = rect_of(screen, "frame");
	CGDisplayModeRef mode = cg_copy_mode(cg_main_id());
	size_t modeW = (mode && cg_mode_pixels_w) ? cg_mode_pixels_w(mode) : 0;
	size_t modeH = (mode && cg_mode_pixels_h) ? cg_mode_pixels_h(mode) : 0;
	int mode_pixels = modeW > 0 && modeH > 0 && frame.w > 0 && frame.h > 0 &&
	    near(frame.w * factor, (double)modeW) && near(frame.h * factor, (double)modeH);
	char detail[160];
	snprintf(detail, sizeof(detail), "frame %.0fx%.0f pt * %.0f vs mode pixels %zux%zu",
	    frame.w, frame.h, factor, modeW, modeH);
	res("screen-points-times-scale-is-mode-pixels", mode_pixels, factor, detail);
	/* The mode Width/Height are in points and equal the AppKit screen frame. */
	int mode_points_ok = mode && frame.w > 0 && frame.h > 0 &&
	    cg_mode_w && cg_mode_h &&
	    near((double)cg_mode_w(mode), frame.w) && near((double)cg_mode_h(mode), frame.h);
	res("mode-width-is-points", mode_points_ok, factor,
	    "mode Width/Height equal the screen frame");
	if (mode)
		cg_mode_release(mode);
	/* END_WINDOW_SCALE_PROBE */

	layer_case(factor);
	fill_case(factor);

	if (failed)
		printf("PROBE-FAIL window-scale: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-scale: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
