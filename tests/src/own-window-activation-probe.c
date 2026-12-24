/* own-window-activation-probe: key transfer between an app's own Wayland windows via
 * xdg_activation_v1 (no pointer click); a window re-shown by the compositor needs no activation,
 * and a target closed before the activation answer must not touch freed memory. Headless
 * wlroots + virtual input; the gate enables focus_on_window_activation focus. libSystem only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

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

static int failed, total;
static id app, run_mode;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL own-window-activation: %s: %s\n", what, why ? why : "");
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

static void res(const char *name, int ok)
{
	printf("OWN-WINDOW-ACTIVATION %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* event-loop turns; activation round trips and compositor enter arrive as events */
static void pump(int tenths)
{
	for (int t = 0; t < tenths; t++) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.1);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
			S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

static id new_window(double x, double y)
{
	Rect frame = { x, y, 200, 150 };
	/* titled styleMask 15: it can become key and main, as in appkit-window-notes-probe */
	return SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
		S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
}

static id key_window(void)
{
	return SEND(id)(app, S("keyWindow"));
}

static void order_front(id w) { SEND(void, id)(w, S("makeKeyAndOrderFront:"), 0); }
static void order_out(id w)   { SEND(void, id)(w, S("orderOut:"), 0); }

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
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	pool_push();

	make_input_devices();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	/* Case 1: two own windows; the last shown has compositor key focus. Activating the first
	   transfers key without a pointer press on it (xdg_activation_v1 token + compositor enter). */
	id parent = new_window(100, 100);
	id second = new_window(140, 140);
	order_front(parent);
	pump(10);
	SEND(void, id)(second, S("orderFront:"), 0);
	pump(15);

	order_front(parent);
	int became = 0;
	for (int i = 0; i < 20; i++) {
		pump(1);
		if (key_window() == parent) { became = 1; break; }
	}
	res("own-window-activation-without-pointer", became && key_window() == parent);

	/* Case 2: both ordered out, parent shown again. A fresh map gets focus/enter from the
	   compositor; makeKey is the becomeKey result with focus already on the surface, so no
	   activation token is requested and the window still becomes key. */
	order_out(second);
	pump(5);
	order_out(parent);
	pump(10);
	order_front(parent);
	int reshown = 0;
	for (int i = 0; i < 20; i++) {
		pump(1);
		if (key_window() == parent) { reshown = 1; break; }
	}
	res("a-window-shown-again-becomes-key", reshown && key_window() == parent);

	/* Case 3: activation requested while another own surface is focused, then the target is
	   closed before the compositor answers. Surface unregister cancels the in-flight token and
	   clears the target; reaching here alive with the closed window off key is the no-UAF pass.
	   Fresh pair gives the focused-other-surface precondition; the closed window is not messaged. */
	id target = new_window(100, 100);
	id other = new_window(140, 140);
	order_front(target);
	pump(8);
	SEND(void, id)(other, S("orderFront:"), 0);
	pump(15); /* other is last shown -> keyboard focus */
	order_front(target);
	SEND(void)(target, S("close")); /* immediately, before the activation done event */
	pump(10);
	res("a-window-closed-before-the-answer", key_window() != target);

	if (failed)
		printf("PROBE-FAIL own-window-activation: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK own-window-activation: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
