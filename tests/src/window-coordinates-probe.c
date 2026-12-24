/* window-coordinates-probe: a rectangle goes from a view to the window, the screen and the pixels and comes back the
 * same; it is aligned to whole pixels on the side which was asked for; a responder keeps the touch bar it was given.
 * Chromium asks for all of it, and an AppKit without these methods answers with zeroes. libSystem only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double x, y; } Pair;

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-coordinates: %s: %s\n", what, why ? why : "");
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
	printf("WINDOW-COORDINATES %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static int answers(id object, const char *name)
{
	int yes = SEND(signed char, SEL)(object, S("respondsToSelector:"), S(name));
	if (!yes)
		printf("WINDOW-COORDINATES no method %s\n", name);
	return yes;
}

/* a method which is not there leaves the answer at -1, not at a zero some case could take for a right one */
static Rect rect_of(id object, const char *name, Rect in)
{
	Rect out = { -1, -1, -1, -1 };
	if (answers(object, name))
		((void (*)(Rect *, id, SEL, Rect))msg_stret)(&out, object, S(name), in);
	return out;
}

static Rect aligned(id object, Rect in, unsigned long long options)
{
	Rect out = { -1, -1, -1, -1 };
	if (answers(object, "backingAlignedRect:options:"))
		((void (*)(Rect *, id, SEL, Rect, unsigned long long))msg_stret)(&out, object,
			S("backingAlignedRect:options:"), in, options);
	return out;
}

static Pair pair_of(id object, const char *name, Pair in)
{
	Pair out = { -1, -1 };
	if (answers(object, name))
		out = SEND(Pair, Pair)(object, S(name), in);
	return out;
}

static double scale_of(id object)
{
	return answers(object, "backingScaleFactor") ? SEND(double)(object, S("backingScaleFactor")) : -1;
}

static int near(double a, double b) { return a - b < 1e-6 && b - a < 1e-6; }
static int same(Rect a, Rect b)
{
	int ok = near(a.x, b.x) && near(a.y, b.y) && near(a.w, b.w) && near(a.h, b.h);
	if (!ok)
		printf("WINDOW-COORDINATES got %g %g %g %g, wanted %g %g %g %g\n", a.x, a.y, a.w, a.h, b.x, b.y, b.w, b.h);
	return ok;
}

static signed char yes(id self, SEL cmd) { return 1; }

#define ALL_INWARD 0xfULL
#define ALL_OUTWARD 0xf00ULL
#define ALL_NEAREST 0xf0000ULL
#define MIN_X_NEAREST (1ULL << 16)
#define MIN_Y_NEAREST (1ULL << 17)
#define MAX_Y_INWARD (1ULL << 3)
#define MIN_Y_OUTWARD (1ULL << 9)
#define MAX_Y_OUTWARD (1ULL << 11)
#define SIZE_NEAREST (3ULL << 20)
#define FLIPPED (1ULL << 63)

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	id (*class_pair)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	void (*class_done)(id) = need(objc, "objc_registerClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	pool_push();

	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(void)(app, S("finishLaunching"));

	/* the window is not at the corner of the screen: a conversion which does nothing is seen */
	Rect content = { 130, 70, 300, 200 }, r = { 10.25, 20.5, 40, 30 }, frame, got;
	id window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
		S("initWithContentRect:styleMask:backing:defer:"), content, 0UL, 2UL, 0);
	((void (*)(Rect *, id, SEL))msg_stret)(&frame, window, S("frame"));
	Rect on_screen = { r.x + frame.x, r.y + frame.y, r.w, r.h };
	res("the-window-is-away-from-the-corner", frame.x != 0 && frame.y != 0);
	got = rect_of(window, "convertRectToScreen:", r);
	res("window-to-screen", same(got, on_screen));
	res("screen-to-window", same(rect_of(window, "convertRectFromScreen:", on_screen), r));
	Pair p = { r.x, r.y }, q = pair_of(window, "convertPointToScreen:", p);
	res("a-point-to-the-screen", near(q.x, on_screen.x) && near(q.y, on_screen.y));
	q = pair_of(window, "convertPointFromScreen:", q);
	res("a-point-from-the-screen", near(q.x, p.x) && near(q.y, p.y));

	double scale = scale_of(window);
	id screen = SEND(id)(window, S("screen"));
	res("the-scale-is-that-of-the-screen", scale >= 1 && screen && near(scale, scale_of(screen)));
	Rect pixels = { r.x * scale, r.y * scale, r.w * scale, r.h * scale };
	res("window-to-pixels", same(rect_of(window, "convertRectToBacking:", r), pixels));
	res("pixels-to-window", same(rect_of(window, "convertRectFromBacking:", pixels), r));
	res("screen-to-pixels", same(rect_of(screen, "convertRectToBacking:", r), pixels));
	res("pixels-to-screen", same(rect_of(screen, "convertRectFromBacking:", pixels), r));

	/* whole pixels: written for one pixel in a point, so the numbers are given in pixels */
	Rect odd = { 10.25 / scale, 20.75 / scale, 5.25 / scale, 6 / scale };	/* ends at 15.5 and 26.75 */
	Rect out = { 10 / scale, 20 / scale, 6 / scale, 7 / scale }, in = { 11 / scale, 21 / scale, 4 / scale, 5 / scale };
	Rect nearest = { 10 / scale, 21 / scale, 6 / scale, 6 / scale }, sized = { 10 / scale, 21 / scale, 5 / scale, 6 / scale };
	res("aligned-outward", same(aligned(window, odd, ALL_OUTWARD), out));
	res("aligned-inward", same(aligned(window, odd, ALL_INWARD), in));
	res("aligned-to-the-nearest", same(aligned(window, odd, ALL_NEAREST), nearest));
	res("aligned-by-the-corner-and-the-size",
	    same(aligned(window, odd, MIN_X_NEAREST | MIN_Y_NEAREST | SIZE_NEAREST), sized));
	res("the-screen-aligns-as-the-window", same(aligned(screen, odd, ALL_OUTWARD), out));

	/* a half goes up on the screen in both directions of the axis */
	void *integral = dlsym(foundation, "NSIntegralRectWithOptions");
	Rect half = { 0, 0.5, 2, 2 }, up = { 0, 1, 2, 2 }, down = { 0, 0, 2, 2 }, one = { -1, -1, -1, -1 }, two = one;
	if (integral) {
		unsigned long long corner = MIN_X_NEAREST | MIN_Y_NEAREST | SIZE_NEAREST;
		one = ((Rect (*)(Rect, unsigned long long))integral)(half, corner);
		two = ((Rect (*)(Rect, unsigned long long))integral)(half, corner | FLIPPED);
	}
	res("a-half-of-a-pixel", same(one, up));
	res("a-half-of-a-pixel-upside-down", same(two, down));

	/* a view counts its own bounds, and its answer has no sign of the direction it is drawn in */
	Rect place = { 20, 30, 100, 80 };
	id root = SEND(id)(window, S("contentView"));
	id flipped = class_pair(C("NSView"), "UpsideDownView", 0);
	add_method(flipped, S("isFlipped"), yes, "c16@0:8");
	class_done(flipped);
	id plain = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), place);
	id upside = SEND(id, Rect)(SEND(id)(flipped, S("alloc")), S("initWithFrame:"), place);
	Rect lone = rect_of(plain, "convertRectToBacking:", r);
	res("a-view-without-a-window", same(lone, r));
	SEND(void, id)(root, S("addSubview:"), plain);
	SEND(void, id)(root, S("addSubview:"), upside);
	res("view-to-pixels", same(rect_of(plain, "convertRectToBacking:", r), pixels));
	res("a-flipped-view-to-pixels", same(rect_of(upside, "convertRectToBacking:", r), pixels));
	res("pixels-to-a-flipped-view", same(rect_of(upside, "convertRectFromBacking:", pixels), r));
	Pair size = { 40, 30 }, grown = pair_of(plain, "convertSizeToBacking:", size);
	res("a-size-to-pixels", near(grown.x, 40 * scale) && near(grown.y, 30 * scale));
	Pair half_bounds = { 50, 20 };
	SEND(void, Pair)(plain, S("setBoundsSize:"), half_bounds);
	Rect doubled = { r.x * 2 * scale, r.y * 4 * scale, r.w * 2 * scale, r.h * 4 * scale };
	res("a-view-with-smaller-points", same(rect_of(plain, "convertRectToBacking:", r), doubled));
	res("back-to-smaller-points", same(rect_of(plain, "convertRectFromBacking:", doubled), r));

	/* lower edge out, upper edge in: 80 is whole, so a flipped view gives the same numbers as the window */
	Rect tilted = { 10 / scale, 20 / scale, 6 / scale, 6 / scale };
	res("a-flipped-view-keeps-its-edges",
	    same(aligned(upside, odd, (1ULL << 8) | (1ULL << 10) | MIN_Y_OUTWARD | MAX_Y_INWARD), tilted));
	/* down is up in a flipped view, and so a half of a pixel goes to the other whole one there; the option turns it */
	Rect between = { 0, 10.5 / scale, 2 / scale, 2 / scale };
	Rect below = { 0, 11 / scale, 2 / scale, 2 / scale }, above = { 0, 10 / scale, 2 / scale, 2 / scale };
	res("a-half-of-a-pixel-in-a-flipped-view", same(aligned(upside, between, ALL_NEAREST), below));
	res("a-half-of-a-pixel-turned-back", same(aligned(upside, between, ALL_NEAREST | FLIPPED), above));

	/* the touch bar: any object will do, nobody draws it */
	id bar = SEND(id)(SEND(id)(C("NSObject"), S("alloc")), S("init"));
	id owners[] = { window, plain, app };
	int kept = 1, cleared = 1;
	for (int i = 0; i < 3; i++) {
		if (!answers(owners[i], "setTouchBar:") || !answers(owners[i], "touchBar")) {
			kept = cleared = 0;
			continue;
		}
		SEND(void, id)(owners[i], S("setTouchBar:"), bar);
		kept &= SEND(id)(owners[i], S("touchBar")) == bar;
		SEND(void, id)(owners[i], S("setTouchBar:"), 0);
		cleared &= SEND(id)(owners[i], S("touchBar")) == 0;
	}
	res("a-touch-bar-is-kept", kept);
	res("a-touch-bar-is-taken-away", cleared);

	printf(failed ? "PROBE-FAIL window-coordinates: %d of %d cases failed\n"
		      : "PROBE-OK window-coordinates: %d cases\n", failed ? failed : total, total);
	return failed != 0;
}
