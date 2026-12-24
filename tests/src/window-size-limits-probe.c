/* window-size-limits-probe: the limits a program gives the size of a window are those the compositor is told. In
 * xdg-shell 0 is "no limit": a window with a minimum only still grows, a minimum above the maximum wins over it instead
 * of ending the connection, limits of the content take precedence over those of the frame, and a window which is not
 * resizable is held at its own size, also after that size has changed.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "SIZE-LIMITS <case> ok|FAIL (...)" and then "PROBE-OK window-size-limits: N cases" or
 * "PROBE-FAIL window-size-limits: F of N cases failed"; exit code 0 / 1. */
#include <float.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define RESIZABLE 8

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double w, h; } Size;
typedef struct { int32_t min_w, min_h, max_w, max_h; } Limits;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, default_mode, window;
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-size-limits: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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
				S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, default_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

static void set(const char *what, double w, double h)
{
	Size size = { w, h };
	SEND(void, Size)(window, S(what), size);
}

/* the size of the frame around a content of w x h */
static Size frame_of(double w, double h)
{
	Rect content = { 0, 0, w, h };
	Rect frame;
	/* a structure of 32 bytes is returned through memory */
	((void (*)(Rect *, id, SEL, Rect))dlsym(RTLD_DEFAULT, "objc_msgSend_stret"))(&frame, window,
			S("frameRectForContentRect:"), content);
	return (Size){ frame.w, frame.h };
}

static void expect_frame(const char *name, Size wanted)
{
	Rect frame = {0, 0, 0, 0};
	((void (*)(Rect *, id, SEL))dlsym(RTLD_DEFAULT, "objc_msgSend_stret"))(&frame, window, S("frame"));
	int ok = frame.w == wanted.w && frame.h == wanted.h;

	printf("SIZE-LIMITS %s %s (frame %.0fx%.0f, wanted %.0fx%.0f)\n", name, ok ? "ok" : "FAIL", frame.w, frame.h,
			wanted.w, wanted.h);
	fflush(stdout);
	total++;
	failed += !ok;
}

static void expect(const char *name, double min_w, double min_h, double max_w, double max_h)
{
	id platform = SEND(id)(window, S("platformWindow"));
	Limits is = SEND(Limits)(platform, S("_sizeLimits"));
	int ok = is.min_w == (int32_t)min_w && is.min_h == (int32_t)min_h && is.max_w == (int32_t)max_w &&
		is.max_h == (int32_t)max_h;
	printf("SIZE-LIMITS %s %s (min %dx%d max %dx%d)\n", name, ok ? "ok" : "FAIL", is.min_w, is.min_h, is.max_w, is.max_h);
	fflush(stdout);
	total++;
	failed += !ok;
}

static void open_window(unsigned long style)
{
	Rect content = { 100, 100, 400, 300 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
			S("initWithContentRect:styleMask:backing:defer:"), content, style, 2, 0);
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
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
	default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	/* the limits given before the window of the compositor exists are the ones it starts with */
	open_window(1 | 2 | 4 | RESIZABLE);
	Size least = frame_of(250.5, 120), most = frame_of(800.5, 600), small = frame_of(100, 90);
	set("setContentMinSize:", 250.5, 120);
	expect("minimum-only", (int)(least.w + 0.5), least.h, 0, 0);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(500);

	set("setContentMaxSize:", 800.5, 600);
	expect("minimum-and-maximum", (int)(least.w + 0.5), least.h, (int)most.w, most.h);
	set("setMinSize:", 10, 10);
	set("setMaxSize:", 5000, 5000);
	expect("content-before-frame", (int)(least.w + 0.5), least.h, (int)most.w, most.h);
	set("setContentMaxSize:", 100, 90);
	expect("minimum-above-maximum", (int)(least.w + 0.5), least.h, (int)(least.w + 0.5), least.h);
	set("setContentMinSize:", 0, 0);
	expect("frame-minimum-when-no-content-one", 10, 10, small.w, small.h);
	set("setContentMaxSize:", FLT_MAX, FLT_MAX);
	expect("frame-limits", 10, 10, 5000, 5000);
	set("setMaxSize:", FLT_MAX, FLT_MAX);
	set("setMinSize:", 0, 0);
	expect("no-limits", 0, 0, 0, 0);

	/* the compositor may have given the window another size, as one that tiles does */
	set("setContentSize:", 400, 300);
	SEND(void, unsigned long)(window, S("setStyleMask:"), 1 | 2 | 4);
	Size fixed = frame_of(400, 300);
	expect("made-fixed", fixed.w, fixed.h, fixed.w, fixed.h);
	set("setContentSize:", 500, 350);
	fixed = frame_of(500, 350);
	expect("fixed-at-a-new-size", fixed.w, fixed.h, fixed.w, fixed.h);
	set("setContentMinSize:", 20, 20);
	expect("fixed-whatever-the-limits", fixed.w, fixed.h, fixed.w, fixed.h);
	SEND(void, unsigned long)(window, S("setStyleMask:"), 1 | 2 | 4 | RESIZABLE);
	least = frame_of(20, 20);
	expect("resizable-again", least.w, least.h, 0, 0);

	/* the menu strip comes and goes with the title, and the frame with the strip: the content keeps its size */
	const unsigned long titled = 1 | 2 | 4 | RESIZABLE;
	set("setContentSize:", 400, 300);
	SEND(void, unsigned long)(window, S("setStyleMask:"), 0);
	Size without = frame_of(400, 300);
	expect_frame("titled-to-borderless-shrinks", without);
	SEND(void, id)(window, S("setMenu:"), SEND(id)(app, S("mainMenu")));
	expect_frame("a-menu-set-without-a-strip-keeps-the-frame", without);
	SEND(void, unsigned long)(window, S("setStyleMask:"), titled);
	Size with = frame_of(400, 300);
	expect_frame("borderless-to-titled-grows", with);

	/* a modal session takes the strip away for as long as it runs, whatever the style does meanwhile */
	void *session = SEND(void *, id)(app, S("beginModalSessionForWindow:"), window);
	expect_frame("modal-session-hides-the-strip", without);
	SEND(void, unsigned long)(window, S("setStyleMask:"), 0);
	SEND(void, unsigned long)(window, S("setStyleMask:"), titled);
	expect_frame("a-style-change-does-not-bring-it-back", without);
	SEND(void, void *)(app, S("endModalSession:"), session);
	expect_frame("the-end-of-the-session-does", with);

	/* a compositor that was told something illegal has ended the connection by now */
	pump(500);
	SEND(void)(window, S("close"));

	if (failed)
		printf("PROBE-FAIL window-size-limits: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-size-limits: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
