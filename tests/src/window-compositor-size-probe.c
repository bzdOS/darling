/* window-compositor-size-probe: the size the compositor gives a window is the size the window has. The frame, the
 * content view and windowDidResize: follow a tile, a tile that another window takes a part of, and a full screen,
 * whether the application or the compositor has begun it; the end of the full screen brings the size from before it
 * back. A change of full screen that is never answered is taken back, and a size that arrives while the window is
 * miniaturized is there when it is restored. A window of a fixed size keeps its own, and so does one to which the
 * application gives another size.
 * Needs a Wayland compositor that tiles, with an output of its own, the virtual input of virtual-input.h and Super+f
 * for the full screen: sway as the window gate configures it. The only link dependency is libSystem; everything else is
 * loaded at run time.
 * The cases named a guard below hold without this behaviour too: they keep it from doing harm.
 * Prints "COMPOSITOR-SIZE <case> ok|FAIL (...)" and then "PROBE-OK window-compositor-size: N cases" or
 * "PROBE-FAIL window-compositor-size: F of N cases failed"; exit code 0 / 1. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define FIXED (1UL | 2 | 4)
#define RESIZABLE (FIXED | 8)
#define FULL_SCREEN 0x4000UL

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, run_mode, window;
static int failed, total;
static Rect screen;
/* what the delegate of the window heard, and the frame the window had when it did */
static int resized, will_enter, did_enter, will_exit, did_exit;
static double resized_at;
static Rect at_resize, at_enter, at_exit;
/* the delegate asks for the way back from the resize that fills the screen */
static int leave_when_filled;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-compositor-size: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

#include "virtual-input.h"

/* a structure of 32 bytes is returned through memory */
static Rect rect_of(id object, const char *name)
{
	Rect rect = { 0, 0, 0, 0 };
	if (object)
		((void (*)(Rect *, id, SEL))msg_stret)(&rect, object, S(name));
	return rect;
}

static int same_size(Rect a, Rect b) { return a.w == b.w && a.h == b.h; }
static int same_rect(Rect a, Rect b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

static double seconds(void)
{
	return SEND(double)(SEND(id)(C("NSProcessInfo"), S("processInfo")), S("systemUptime"));
}

static void on_resize(id self, SEL cmd, id note)
{
	if (!resized++)
		resized_at = seconds();
	at_resize = rect_of(window, "frame");
	if (leave_when_filled && same_size(at_resize, screen)) {
		leave_when_filled = 0;
		SEND(void, id)(window, S("toggleFullScreen:"), 0);
	}
}
static void on_will_enter(id self, SEL cmd, id note) { will_enter++; }
static void on_did_enter(id self, SEL cmd, id note) { did_enter++; at_enter = rect_of(window, "frame"); }
static void on_will_exit(id self, SEL cmd, id note) { will_exit++; }
static void on_did_exit(id self, SEL cmd, id note) { did_exit++; at_exit = rect_of(window, "frame"); }

static void forget(void) { resized = will_enter = did_enter = will_exit = did_exit = 0; }

/* runs the event loop until *count is not 0, at most for the given time */
static void pump(int milliseconds, const int *count)
{
	for (int i = 0; i < milliseconds / 50 && !(count && *count); i++) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.05);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
		    S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

/* in place of methods of the backend: a request that is never sent, an acknowledgement that is not */
static long asked_at, held_at;
static void ask_nothing(id self, SEL cmd) { *((signed char *)self + asked_at) = 1; }
static void acknowledge_nothing(id self, SEL cmd, uint32_t serial) { *((signed char *)self + held_at) = 0; }

static void res(const char *name, int ok, Rect is)
{
	printf("COMPOSITOR-SIZE %s %s (%.0fx%.0f at %.0f,%.0f; resized %d, full screen will %d did %d, back will %d did %d)\n",
	    name, ok ? "ok" : "FAIL", is.w, is.h, is.x, is.y, resized, will_enter, did_enter, will_exit, did_exit);
	fflush(stdout);
	total++;
	failed += !ok;
}

/* the content view has the size that the frame leaves for it */
static int content_fits(void)
{
	Rect frame = rect_of(window, "frame"), room;
	((void (*)(Rect *, id, SEL, Rect))msg_stret)(&room, window, S("contentRectForFrameRect:"), frame);
	return same_size(rect_of(SEND(id)(window, S("contentView")), "frame"), room);
}

/* A change of full screen taken back before the compositor has answered it may bring the size of the change before
 * that of the tile: the tile is waited for, at most for the given time, and then has to stay. */
static void pump_to_size(int milliseconds, Rect size)
{
	for (int i = 0; i < milliseconds / 50 && !same_size(rect_of(window, "frame"), size); i++)
		pump(50, 0);
	pump(500, 0);
}

static id open_window(unsigned long style, double w, double h)
{
	Rect content = { 100, 100, w, h };
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), content, style, 2, 0);
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	return made;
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
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	SEND(id)(C("NSObject"), S("class"));
	id delegate_class = allocate_class(C("NSObject"), "SizeProbeDelegate", 0);
	add_method(delegate_class, S("windowDidResize:"), (void *)on_resize, "v24@0:8@16");
	add_method(delegate_class, S("windowWillEnterFullScreen:"), (void *)on_will_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowDidEnterFullScreen:"), (void *)on_did_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowWillExitFullScreen:"), (void *)on_will_exit, "v24@0:8@16");
	add_method(delegate_class, S("windowDidExitFullScreen:"), (void *)on_did_exit, "v24@0:8@16");
	register_class(delegate_class);

	make_input_devices();
	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	screen = rect_of(SEND(id)(C("NSScreen"), S("mainScreen")), "frame");

	/* alone on the output a window that tiles has nearly all of it */
	window = open_window(RESIZABLE, 400, 300);
	Rect asked = rect_of(window, "frame");
	id delegate = SEND(id)(SEND(id)(C("SizeProbeDelegate"), S("alloc")), S("init"));
	SEND(void, id)(window, S("setDelegate:"), delegate);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(3000, &resized);
	pump(500, 0);
	Rect alone = rect_of(window, "frame");
	res("a-tile-is-the-size-of-the-window", !same_size(alone, asked) && alone.w > screen.w * 0.8 && alone.w <= screen.w &&
	    alone.h > screen.h * 0.8 && alone.h <= screen.h, alone);
	res("windowDidResize-finds-the-new-frame", resized > 0 && same_size(at_resize, alone), at_resize);
	res("the-content-view-fills-it", !same_size(alone, asked) && content_fits(),
	    rect_of(SEND(id)(window, S("contentView")), "frame"));

	forget();
	id other = open_window(RESIZABLE, 200, 150);
	SEND(void, id)(other, S("makeKeyAndOrderFront:"), 0);
	pump(3000, &resized);
	pump(500, 0);
	Rect part = rect_of(window, "frame"), rest = rect_of(other, "frame");
	res("a-second-window-takes-a-part-of-it", resized > 0 && part.w < alone.w * 0.7 && part.w + rest.w <= screen.w &&
	    content_fits(), part);
	res("and-has-that-part", rest.w > screen.w * 0.3 && rest.h == part.h, rest);
	forget();
	SEND(void)(other, S("close"));
	pump(3000, &resized);
	pump(500, 0);
	res("and-gives-it-back", resized > 0 && !same_size(part, alone) && same_size(rect_of(window, "frame"), alone) &&
	    content_fits(), rect_of(window, "frame"));

	id fixed = open_window(FIXED, 300, 200);
	asked = rect_of(fixed, "frame");
	SEND(void, id)(fixed, S("orderFront:"), 0);
	pump(700, 0);
	/* guard */
	res("a-window-of-a-fixed-size-keeps-it", same_size(rect_of(fixed, "frame"), asked), rect_of(fixed, "frame"));
	SEND(void)(fixed, S("close"));
	pump(300, 0);

	/* the application begins */
	forget();
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	/* guard */
	res("a-full-screen-is-announced-before-it-is-there", will_enter == 1 && !did_enter, rect_of(window, "frame"));
	pump(3000, &did_enter);
	Rect full = rect_of(window, "frame");
	res("a-full-screen-fills-the-screen", did_enter == 1 && same_size(full, screen) && content_fits(), full);
	res("windowDidEnterFullScreen-finds-it-full", did_enter == 1 && same_size(at_enter, screen), at_enter);
	Rect small = { 50, 50, 300, 200 };
	SEND(void, Rect, signed char)(window, S("setFrame:display:"), small, 1);
	res("another-frame-is-not-to-be-had-meanwhile", same_size(rect_of(window, "frame"), screen), rect_of(window, "frame"));
	forget();
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_exit);
	res("the-end-of-it-brings-the-size-back", will_exit == 1 && did_exit == 1 && same_rect(at_exit, alone) &&
	    same_rect(rect_of(window, "frame"), alone) && content_fits(), rect_of(window, "frame"));

	/* the compositor begins */
	pump(300, 0);
	forget();
	press_super_f();
	pump(3000, &did_enter);
	unsigned long style = SEND(unsigned long)(window, S("styleMask"));
	res("the-compositor-takes-a-window-full-screen", will_enter == 1 && did_enter == 1 && (style & FULL_SCREEN) &&
	    same_size(at_enter, screen) && content_fits(), rect_of(window, "frame"));
	forget();
	press_super_f();
	pump(3000, &did_exit);
	style = SEND(unsigned long)(window, S("styleMask"));
	res("and-back", will_exit == 1 && did_exit == 1 && !(style & FULL_SCREEN) && same_size(at_exit, alone) &&
	    content_fits(), rect_of(window, "frame"));

	/* guard: the answer to the first request arrives after the second one was made and ends nothing */
	pump(500, 0);
	forget();
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_exit);
	pump_to_size(3000, alone);
	style = SEND(unsigned long)(window, S("styleMask"));
	res("a-full-screen-taken-back-before-the-answer-ends-outside", will_enter == 1 && did_enter == 1 && will_exit == 1 &&
	    did_exit == 1 && !(style & FULL_SCREEN) && same_rect(rect_of(window, "frame"), alone) && content_fits(),
	    rect_of(window, "frame"));

	forget();
	leave_when_filled = 1;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_exit);
	pump_to_size(3000, alone);
	style = SEND(unsigned long)(window, S("styleMask"));
	res("a-change-asked-for-from-a-resize-ends-with-its-own-frame", did_enter == 1 && will_exit == 1 && did_exit == 1 &&
	    !(style & FULL_SCREEN) && same_size(rect_of(window, "frame"), alone) && content_fits(), rect_of(window, "frame"));
	leave_when_filled = 0;
	pump(500, 0);

	/* the cases that reach into the backend fail where it has nothing to reach for */
	void *(*variable_of)(id, const char *) = need(objc, "class_getInstanceVariable");
	long (*offset_of)(void *) = need(objc, "ivar_getOffset");
	void *(*replace_method)(id, SEL, void *, const char *) = need(objc, "class_replaceMethod");
	id backend = C("WaylandWindow");
	id platform = SEND(id)(window, S("platformWindow"));
	void *asked_variable = variable_of(backend, "_fullScreenAsked");
	void *held_variable = variable_of(backend, "_configureHeld");
	void *toplevel_variable = variable_of(backend, "_xdgToplevel");

	/* a compositor that says nothing: the change ends, and as nothing came of it the window goes back */
	forget();
	if (asked_variable) {
		asked_at = offset_of(asked_variable);
		void *ask = replace_method(backend, S("_askForFullScreen"), (void *)ask_nothing, "v16@0:8");
		SEND(void, id)(window, S("toggleFullScreen:"), 0);
		pump(3000, &did_exit);
		if (ask)
			replace_method(backend, S("_askForFullScreen"), ask, "v16@0:8");
	}
	style = SEND(unsigned long)(window, S("styleMask"));
	res("a-full-screen-never-answered-is-taken-back", will_enter == 1 && did_enter == 1 && will_exit == 1 &&
	    did_exit == 1 && !(style & FULL_SCREEN) && same_rect(rect_of(window, "frame"), alone), rect_of(window, "frame"));
	if (style & FULL_SCREEN) {
		SEND(void, id)(window, S("toggleFullScreen:"), 0);
		pump(1500, 0);
	}

	/* an xdg_toplevel.configure whose xdg_surface.configure has not come, while an earlier one waits for delivery */
	pump(500, 0);
	forget();
	int delivered = 0;
	if (held_variable && toplevel_variable) {
		void *wayland = dlopen("/usr/lib/native/libwayland-client.dylib", RTLD_NOW);
		if (!wayland)
			die("libwayland-client");
		const void *(*listener_of)(void *) = need(wayland, "wl_proxy_get_listener");
		void *(*data_of)(void *) = need(wayland, "wl_proxy_get_user_data");
		void *toplevel = *(void **)((char *)platform + offset_of(toplevel_variable));
		const struct {
			void (*configure)(void *, void *, int32_t, int32_t, void *);
		} *listener = listener_of(toplevel);
		struct { size_t size, alloc; void *data; } no_states = { 0, 0, 0 };
		held_at = offset_of(held_variable);
		void *acknowledge = replace_method(backend, S("_acknowledge:"), (void *)acknowledge_nothing,
		    "v20@0:8I16");
		listener->configure(data_of(toplevel), toplevel, 333, 222, &no_states);
		*((signed char *)platform + held_at) = 1;
		pump(300, 0);
		delivered = !*((signed char *)platform + held_at);
		if (acknowledge)
			replace_method(backend, S("_acknowledge:"), acknowledge, "v20@0:8I16");
	}
	res("a-size-counts-only-with-its-configure", delivered && same_size(rect_of(window, "frame"), alone),
	    rect_of(window, "frame"));

	/* sway does not minimize: the backend is told otherwise, and that the window was active all along, as only a
	 * change to that restores it. The restore comes from a timer, and what it does ends no wait for an event: what
	 * counts is when the size arrived */
	SEND(void, signed char)(platform, S("_setActivated:"), 1);
	SEND(void, signed char)(platform, S("_setCompositorMinimizes:"), 1);
	SEND(void, id)(window, S("miniaturize:"), 0);
	other = open_window(RESIZABLE, 200, 150);
	SEND(void, id)(other, S("orderFront:"), 0);
	forget();
	pump(700, 0);
	Rect held = rect_of(window, "frame");
	SEND(void, SEL, id, double)(window, S("performSelector:withObject:afterDelay:"), S("deminiaturize:"), 0, 0.2);
	double since = seconds();
	while (!resized && seconds() - since < 5) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 3.0);
		SEND(id, unsigned long, id, id, signed char)(app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL,
		    until, run_mode, 1);
	}
	double took = resized_at - since;
	printf("COMPOSITOR-SIZE miniaturized it was %.0fx%.0f, the restore took %.2f s\n", held.w, held.h, took);
	res("a-size-held-while-miniaturized-arrives-with-the-restore", same_size(held, alone) && resized > 0 &&
	    rect_of(window, "frame").w < alone.w * 0.7 && took < 2, rect_of(window, "frame"));
	SEND(void, signed char)(platform, S("_setCompositorMinimizes:"), 0);
	SEND(void)(other, S("close"));
	pump(700, 0);

	/* guard: the compositor repeats the size of the tile with every change of state, as when the focus goes to another
	 * window and back: that is no new size */
	SEND(void, Rect, signed char)(window, S("setFrame:display:"), small, 1);
	pump(300, 0);
	fixed = open_window(FIXED, 300, 200);
	SEND(void, id)(fixed, S("makeKeyAndOrderFront:"), 0);
	pump(700, 0);
	SEND(void)(fixed, S("close"));
	pump(700, 0);
	res("a-size-from-the-application-stays", same_size(rect_of(window, "frame"), small), rect_of(window, "frame"));

	SEND(void)(window, S("close"));
	pump(300, 0);
	if (failed)
		printf("PROBE-FAIL window-compositor-size: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-compositor-size: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
