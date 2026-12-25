/* window-decoration-probe: a Wayland window asks the compositor for a titlebar and border through
 * xdg-decoration instead of relying on the compositor's default of no decoration. A titled window
 * asks for server-side decoration, a borderless one for client-side, and a style mask change updates
 * the mode of a live window. The compositor has the last word (a tiling one decorates every tiled
 * window), so the cases check the request, and that the window reports what was configured. Destroying
 * a window does not break the connection for the next one. -zoom: maximizes through the compositor
 * when that lists maximize among its capabilities, and the frame is then the configured one; otherwise
 * AppKit sets its standard frame itself. Asking -isZoomed creates no platform window.
 * Needs a Wayland compositor that offers xdg-decoration (headless sway as the window gate configures it).
 * The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "WINDOW-DECORATION <case> ok|FAIL (...)" and then "PROBE-OK window-decoration: N cases" or
 * "PROBE-FAIL window-decoration: F of N cases failed"; exit code 0 / 1. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define TITLED (1UL | 2 | 4 | 8)
#define SERVER_SIDE 2
#define CLIENT_SIDE 1

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*variable_of)(id, const char *);
static long (*offset_of)(void *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, run_mode;
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-decoration: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

static Rect rect_of(id object, const char *name)
{
	Rect rect = { 0, 0, 0, 0 };
	if (object)
		((void (*)(Rect *, id, SEL))msg_stret)(&rect, object, S(name));
	return rect;
}

static long ivar_signed(id object, const char *cls, const char *name, int bytes)
{
	void *iv = variable_of(C(cls), name);
	if (!iv)
		return -999999;
	long v = 0;
	memcpy(&v, (char *)object + offset_of(iv), bytes);
	return v;
}

/* WaylandConfigure = { int32_t width, height; BOOL maximized, fullScreen; } */
static signed char configure_field(id platform, const char *ivar, int offset)
{
	void *iv = variable_of(C("WaylandWindow"), ivar);
	if (!iv)
		return -99;
	return *((signed char *)((char *)platform + offset_of(iv) + offset));
}

static int32_t configure_size(id platform, const char *ivar, int offset)
{
	void *iv = variable_of(C("WaylandWindow"), ivar);
	if (!iv)
		return -999999;
	int32_t v;
	memcpy(&v, (char *)platform + offset_of(iv) + offset, sizeof v);
	return v;
}

static id object_ivar(id object, const char *cls, const char *name)
{
	void *iv = object ? variable_of(C(cls), name) : 0;
	id value = 0;
	if (iv)
		memcpy(&value, (char *)object + offset_of(iv), sizeof value);
	return value;
}

static void result(const char *name, int ok, const char *detail)
{
	printf("WINDOW-DECORATION %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	failed += !ok;
}

static id open_window(unsigned long style, double w, double h)
{
	Rect content = { 100, 100, w, h };
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
		S("initWithContentRect:styleMask:backing:defer:"), content, style, 2, 0);
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	return made;
}

static signed char responds(id object, const char *name)
{
	return object ? SEND(signed char, SEL)(object, S("respondsToSelector:"), S(name)) : 0;
}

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
	variable_of = need(objc, "class_getInstanceVariable");
	offset_of = need(objc, "ivar_getOffset");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	/* a titled window asks the compositor for server-side decorations */
	id titled = open_window(TITLED, 400, 300);
	SEND(void, id)(titled, S("makeKeyAndOrderFront:"), 0);
	pump(1500);
	id p = SEND(id)(titled, S("platformWindow"));
	id decoration = object_ivar(p, "WaylandWindow", "_decoration");
	char detail[200];
	long asked, mode;
	signed char draws;
	if (decoration) {
		asked = ivar_signed(decoration, "WaylandDecoration", "_requestedMode", 4);
		mode = ivar_signed(decoration, "WaylandDecoration", "_configuredMode", 4);
		draws = responds(p, "compositorDrawsDecoration") ?
			SEND(signed char)(p, S("compositorDrawsDecoration")) : -1;
		snprintf(detail, sizeof detail, "asked=%ld configured=%ld draws=%d", asked, mode, (int)draws);
		result("titled-gets-server-side", asked == SERVER_SIDE && mode == SERVER_SIDE && draws == 1, detail);
	} else {
		result("titled-gets-server-side", 0, "no decoration object");
	}

	/* a borderless window asks for client-side decorations and reports what it was given */
	id plain = open_window(0, 300, 200);
	SEND(void, id)(plain, S("orderFront:"), 0);
	pump(1000);
	id pp = SEND(id)(plain, S("platformWindow"));
	id plain_decoration = object_ivar(pp, "WaylandWindow", "_decoration");
	if (plain_decoration) {
		asked = ivar_signed(plain_decoration, "WaylandDecoration", "_requestedMode", 4);
		mode = ivar_signed(plain_decoration, "WaylandDecoration", "_configuredMode", 4);
		draws = responds(pp, "compositorDrawsDecoration") ?
			SEND(signed char)(pp, S("compositorDrawsDecoration")) : -1;
		snprintf(detail, sizeof detail, "asked=%ld configured=%ld draws=%d", asked, mode, (int)draws);
		result("borderless-asks-client-side", asked == CLIENT_SIDE &&
		    (mode == CLIENT_SIDE || mode == SERVER_SIDE) && draws == (mode == SERVER_SIDE), detail);
	} else {
		result("borderless-asks-client-side", 0, "no decoration object");
	}

	/* a live style mask change switches the requested mode both ways */
	if (plain_decoration) {
		SEND(void, unsigned long)(plain, S("setStyleMask:"), TITLED);
		pump(800);
		asked = ivar_signed(plain_decoration, "WaylandDecoration", "_requestedMode", 4);
		mode = ivar_signed(plain_decoration, "WaylandDecoration", "_configuredMode", 4);
		long to_server = asked == SERVER_SIDE && mode == SERVER_SIDE;
		SEND(void, unsigned long)(plain, S("setStyleMask:"), 0);
		pump(800);
		asked = ivar_signed(plain_decoration, "WaylandDecoration", "_requestedMode", 4);
		mode = ivar_signed(plain_decoration, "WaylandDecoration", "_configuredMode", 4);
		draws = SEND(signed char)(pp, S("compositorDrawsDecoration"));
		snprintf(detail, sizeof detail, "to-server=%d back-asked=%ld back-configured=%ld draws=%d",
		    (int)to_server, asked, mode, (int)draws);
		result("style-mask-change-switches-mode", to_server && asked == CLIENT_SIDE &&
		    draws == (mode == SERVER_SIDE), detail);
	} else {
		result("style-mask-change-switches-mode", 0, "no decoration object");
	}

	/* destroying a window with its decoration object does not break the connection */
	SEND(void)(plain, S("close"));
	pump(500);
	id second = open_window(TITLED, 350, 250);
	SEND(void, id)(second, S("makeKeyAndOrderFront:"), 0);
	pump(1500);
	id sp = SEND(id)(second, S("platformWindow"));
	id second_decoration = object_ivar(sp, "WaylandWindow", "_decoration");
	if (second_decoration) {
		mode = ivar_signed(second_decoration, "WaylandDecoration", "_configuredMode", 4);
		snprintf(detail, sizeof detail, "platform=%p configured=%ld", sp, mode);
		result("second-window-after-close", mode > 0, detail);
	} else {
		result("second-window-after-close", 0, "no decoration object");
	}

	/* -zoom: from a frame of the window's own, which differs from the standard frame: a zoom that does
	 * nothing cannot pass */
	Rect own = { 40, 40, 500, 320 };
	SEND(void, Rect, signed char)(second, S("setFrame:display:"), own, 1);
	pump(800);
	Rect before = rect_of(second, "frame");
	Rect standard = rect_of(second, "zoomedFrame");
	signed char maximizes = responds(sp, "maximizes") ? SEND(signed char)(sp, S("maximizes")) : -1;
	SEND(void, id)(second, S("zoom:"), 0);
	pump(1500);
	Rect frame = rect_of(second, "frame"), pframe = rect_of(sp, "frame");
	int32_t cw = configure_size(sp, "_configure", 0), ch = configure_size(sp, "_configure", 4);
	signed char cfg_max = configure_field(sp, "_configure", 8);
	signed char win_zoomed = SEND(signed char)(second, S("isZoomed"));
	snprintf(detail, sizeof detail,
	    "maximizes=%d before=%.0fx%.0f standard=%.0fx%.0f frame=%.0fx%.0f pframe=%.0fx%.0f configure=%dx%d max=%d",
	    (int)maximizes, before.w, before.h, standard.w, standard.h, frame.w, frame.h, pframe.w, pframe.h,
	    cw, ch, (int)cfg_max);
	int from_configure = cw > 0 && ch > 0 && frame.w == (double)cw && frame.h == (double)ch;
	int is_standard = frame.w == standard.w && frame.h == standard.h;
	result("zoom-takes-the-frame",
	    maximizes >= 0 && (before.w != standard.w || before.h != standard.h) &&
	    (maximizes ? from_configure : is_standard) &&
	    frame.w == pframe.w && frame.h == pframe.h, detail);
	snprintf(detail, sizeof detail, "maximizes=%d max=%d zoomed=%d", (int)maximizes, (int)cfg_max, (int)win_zoomed);
	result("is-zoomed-answers", maximizes >= 0 && win_zoomed == (maximizes ? cfg_max : 1), detail);

	/* the second -zoom: comes back */
	SEND(void, id)(second, S("zoom:"), 0);
	pump(1500);
	frame = rect_of(second, "frame");
	cw = configure_size(sp, "_configure", 0);
	ch = configure_size(sp, "_configure", 4);
	cfg_max = configure_field(sp, "_configure", 8);
	win_zoomed = SEND(signed char)(second, S("isZoomed"));
	snprintf(detail, sizeof detail, "maximizes=%d frame=%.0fx%.0f configure=%dx%d max=%d zoomed=%d",
	    (int)maximizes, frame.w, frame.h, cw, ch, (int)cfg_max, (int)win_zoomed);
	result("zoom-back",
	    maximizes >= 0 && (maximizes ?
	        !cfg_max && !win_zoomed && (cw <= 0 || frame.w == (double)cw) && (ch <= 0 || frame.h == (double)ch) :
	        !win_zoomed && frame.w == before.w && frame.h == before.h), detail);

	/* asking a window that was never shown creates no platform window */
	Rect content = { 100, 100, 200, 100 };
	id unshown = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
		S("initWithContentRect:styleMask:backing:defer:"), content, TITLED, 2, 1);
	SEND(void, signed char)(unshown, S("setReleasedWhenClosed:"), 0);
	id had = object_ivar(unshown, "NSWindow", "_platformWindow");
	win_zoomed = SEND(signed char)(unshown, S("isZoomed"));
	id has = object_ivar(unshown, "NSWindow", "_platformWindow");
	snprintf(detail, sizeof detail, "before=%p after=%p zoomed=%d", had, has, (int)win_zoomed);
	result("is-zoomed-creates-no-platform-window", !had && !has, detail);

	SEND(void)(second, S("close"));
	SEND(void)(titled, S("close"));
	pump(300);

	if (failed)
		printf("PROBE-FAIL window-decoration: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-decoration: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
