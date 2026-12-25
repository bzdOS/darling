/* window-drag-probe: a Wayland window is moved and resized by the compositor on the user's drag.
 * -performWindowDragWithEvent: moves a floating window, and the view that had the press gets its mouseUp although the
 * button is still held, as the compositor has taken the pointer. The edges of a resizable window without a frame of the
 * compositor's resize it, say so with the cursor shape, and answer -_resizeDirectionForMouseLocation:, which frame
 * views ask before they drag; elsewhere the answer is -1. A window movable by its background moves on a press on a view
 * that lets it (-mouseDownCanMoveWindow), and a view with a -mouseDown: of its own keeps the press. Nothing is asked
 * without a held button, and a tiled window, whose compositor ignores the request, gets one mouseUp for its press.
 * The empty place of a row of title bar accessory views moves a window that its background does not move, and a window
 * in full screen is moved by neither the window system nor AppKit.
 * Needs a headless wlroots compositor with virtual input that floats windows titled "window-drag-floating" (sway as the
 * window gate configures it). The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "WINDOW-DRAG <case> ok|FAIL (...)" and then "PROBE-OK window-drag: N cases" or
 * "PROBE-FAIL window-drag: F of N cases failed"; exit code 0 / 1. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

#define RESIZABLE 8UL
#define TITLED (1UL | 2 | 4 | 8)
#define BUTTON_LEFT 0x110
#define SHAPE_E_RESIZE 18

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double x, y; } Point;

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*variable_of)(id, const char *);
static long (*offset_of)(void *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, run_mode, window;
static int failed, total;
static long screen_w, screen_h;
/* where the floating window is on the output: its top left corner */
static long left, top;
static int downs, ups;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-drag: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

/* to a point of the output, in its pixels from the top left corner */
static void point_at(long x, long y)
{
	union wl_argument args[5];
	args[0].u = input_time += 10;
	args[1].u = x;
	args[2].u = y;
	args[3].u = screen_w;
	args[4].u = screen_h;
	marshal(virtual_pointer, 1, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
	pump(300);
}

static void button(int down)
{
	union wl_argument args[3];
	args[0].u = input_time += 10;
	args[1].u = BUTTON_LEFT;
	args[2].u = down;
	marshal(virtual_pointer, 2, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
	pump(500);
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
	void *iv = object ? variable_of(C(cls), name) : 0;
	if (!iv)
		return -999999;
	long v = 0;
	memcpy(&v, (char *)object + offset_of(iv), bytes);
	return v;
}

static Point pointer_in_window(void)
{
	return ((Point (*)(id, SEL))msg)(window, S("mouseLocationOutsideOfEventStream"));
}

/* -999 for a window that does not answer: an unimplemented selector answers 0 here */
static long direction(id asked, double x, double y)
{
	Point p = { x, y };
	if (!SEND(signed char, SEL)(asked, S("respondsToSelector:"), S("_resizeDirectionForMouseLocation:")))
		return -999;
	return ((long (*)(id, SEL, Point))msg)(asked, S("_resizeDirectionForMouseLocation:"), p);
}

static unsigned long pressed_buttons(void)
{
	return SEND(unsigned long)(C("NSEvent"), S("pressedMouseButtons"));
}

static void result(const char *name, int ok, const char *detail)
{
	printf("WINDOW-DRAG %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	failed += !ok;
}

static id string(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static id open_window(unsigned long style, double w, double h, const char *title)
{
	Rect content = { 100, 100, w, h };
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
		S("initWithContentRect:styleMask:backing:defer:"), content, style, 2, 0);
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	SEND(void, id)(made, S("setTitle:"), string(title));
	SEND(void, id)(made, S("orderFront:"), 0);
	pump(1200);
	return made;
}

/* the views of the cases, classes made here: a press counts, and one of them starts a window drag with it */
static void view_down(id self, SEL _cmd, id event)
{
	(void)self;
	(void)_cmd;
	(void)event;
	downs++;
}

static void view_down_drags(id self, SEL _cmd, id event)
{
	(void)_cmd;
	downs++;
	SEND(void, id)(SEND(id)(self, S("window")), S("performWindowDragWithEvent:"), event);
}

static void view_up(id self, SEL _cmd, id event)
{
	(void)self;
	(void)_cmd;
	(void)event;
	ups++;
}

static void make_view_class(void *objc, const char *name, void (*down)(id, SEL, id))
{
	id (*allocate)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*enter)(id) = need(objc, "objc_registerClassPair");
	id made = allocate(C("NSView"), name, 0);
	if (!made)
		die(name);
	add(made, S("mouseDown:"), (void *)down, "v@:@");
	add(made, S("mouseUp:"), (void *)view_up, "v@:@");
	enter(made);
}

static void use_content_view(const char *cls)
{
	Rect bounds = { 0, 0, 400, 300 };
	id view = SEND(id, Rect)(SEND(id)(C(cls), S("alloc")), S("initWithFrame:"), bounds);
	SEND(void, id)(window, S("setContentView:"), view);
	downs = ups = 0;
}

/* finds the window under the middle of the output */
static int locate(void)
{
	point_at(screen_w / 2 + 1, screen_h / 2);
	point_at(screen_w / 2, screen_h / 2);
	Point p = pointer_in_window();
	Rect frame = rect_of(window, "frame");
	left = screen_w / 2 - (long)p.x;
	top = screen_h / 2 - (long)(frame.h - p.y);
	return p.x > 0 && p.x < frame.w && p.y > 0 && p.y < frame.h;
}

/* whether the window is where left and top say: the pointer over its middle reads as its middle */
static int is_at(long at_left, long at_top, Point *seen)
{
	Rect frame = rect_of(window, "frame");
	long x = at_left + (long)frame.w / 2, y = at_top + (long)frame.h / 2;
	point_at(x + 1, y);
	point_at(x, y);
	*seen = pointer_in_window();
	long dx = (long)seen->x - (long)frame.w / 2, dy = (long)seen->y - (long)frame.h / 2;
	return dx >= -2 && dx <= 2 && dy >= -2 && dy <= 2;
}

/* press in the middle of the window, drag by (dx, dy) on the output, release */
struct drag {
	int downs, ups_held, ups;
	unsigned long held, after;
};

static struct drag drag_from(long x, long y, long dx, long dy)
{
	struct drag d;
	point_at(x, y);
	downs = ups = 0;
	button(1);
	d.downs = downs;
	d.ups_held = ups;
	d.held = pressed_buttons();
	point_at(x + dx, y + dy);
	button(0);
	d.ups = ups;
	d.after = pressed_buttons();
	return d;
}

static struct drag drag_window(long dx, long dy)
{
	Rect frame = rect_of(window, "frame");
	return drag_from(left + (long)frame.w / 2, top + (long)frame.h / 2, dx, dy);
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
	make_input_devices();
	make_view_class(objc, "DragProbeDragView", view_down_drags);
	make_view_class(objc, "DragProbePressView", view_down);

	Rect screen = rect_of(SEND(id)(C("NSScreen"), S("mainScreen")), "frame");
	screen_w = screen.w;
	screen_h = screen.h;
	if (screen_w < 800 || screen_h < 600)
		die("no screen");
	char detail[240];

	window = open_window(RESIZABLE, 400, 300, "window-drag-floating");
	id platform = SEND(id)(window, S("platformWindow"));

	signed char before = SEND(signed char)(window, S("isMovable"));
	SEND(void, signed char)(window, S("setMovable:"), 0);
	signed char unset = SEND(signed char)(window, S("isMovable"));
	SEND(void, signed char)(window, S("setMovable:"), 1);
	signed char again = SEND(signed char)(window, S("isMovable"));
	snprintf(detail, sizeof detail, "new=%d unset=%d set=%d", (int)before, (int)unset, (int)again);
	result("movable-state", before == 1 && unset == 0 && again == 1, detail);

	use_content_view("DragProbeDragView");
	int found = locate();
	snprintf(detail, sizeof detail, "output=%ldx%ld window at %ld,%ld", screen_w, screen_h, left, top);
	result("floating-window-under-pointer", found, detail);

	/* one point inside, four edges and a corner: -1, then xdg_toplevel's resize_edge */
	long inside = direction(window, 200, 150), west = direction(window, 2, 150), east = direction(window, 398, 150);
	long north = direction(window, 200, 299), south = direction(window, 200, 1), corner = direction(window, 2, 298);
	snprintf(detail, sizeof detail, "inside=%ld left=%ld right=%ld top=%ld bottom=%ld top-left=%ld",
	    inside, west, east, north, south, corner);
	result("edges-of-an-undecorated-window",
	    inside == -1 && west == 4 && east == 8 && north == 1 && south == 2 && corner == 5, detail);

	id fixed = open_window(0, 300, 200, "window-drag-fixed");
	id titled = open_window(TITLED, 300, 200, "window-drag-titled");
	long of_fixed = direction(fixed, 2, 100), of_titled = direction(titled, 2, 100);
	snprintf(detail, sizeof detail, "not-resizable=%ld framed-by-compositor=%ld", of_fixed, of_titled);
	result("no-edges-for-fixed-and-framed-windows", of_fixed == -1 && of_titled == -1, detail);
	SEND(void)(fixed, S("close"));
	SEND(void)(titled, S("close"));
	pump(800);
	found = locate();

	id display = SEND(id)(C("NSDisplay"), S("currentDisplay"));
	point_at(left + 398, top + 150);
	long at_edge = ivar_signed(display, "WaylandDisplay", "_resizeShape", 4);
	point_at(left + 200, top + 150);
	long in_middle = ivar_signed(display, "WaylandDisplay", "_resizeShape", 4);
	snprintf(detail, sizeof detail, "edge=%ld middle=%ld", at_edge, in_middle);
	result("edge-shows-resize-cursor", found && at_edge == SHAPE_E_RESIZE && in_middle == 0, detail);

	signed char asked = SEND(signed char, SEL)(window, S("respondsToSelector:"), S("_beginWindowDrag")) ?
		SEND(signed char)(window, S("_beginWindowDrag")) : -1;
	signed char platform_asked = SEND(signed char, SEL)(platform, S("respondsToSelector:"), S("beginMove")) ?
		SEND(signed char)(platform, S("beginMove")) : -1;
	snprintf(detail, sizeof detail, "window=%d platform=%d", (int)asked, (int)platform_asked);
	result("no-request-without-a-button", asked == 0 && platform_asked == 0, detail);

	/* -performWindowDragWithEvent: from a view's mouseDown: */
	Point seen;
	struct drag d = drag_window(100, 60);
	int moved = is_at(left + 100, top + 60, &seen);
	snprintf(detail, sizeof detail, "downs=%d ups-held=%d ups=%d pressed-held=%lu pressed-after=%lu moved=%d read=%.0f,%.0f",
	    d.downs, d.ups_held, d.ups, d.held, d.after, moved, seen.x, seen.y);
	result("perform-drag-moves-the-window", d.downs == 1 && moved, detail);
	result("view-gets-mouse-up-when-the-pointer-is-taken",
	    d.ups_held == 1 && d.ups == 1 && d.held == 0 && d.after == 0, detail);
	if (moved) {
		left += 100;
		top += 60;
	}

	/* a press on the right edge is the compositor's, not the view's */
	Rect frame = rect_of(window, "frame");
	d = drag_from(left + (long)frame.w - 2, top + (long)frame.h / 2, 80, 0);
	pump(700);
	Rect grown = rect_of(window, "frame");
	snprintf(detail, sizeof detail, "width=%.0f->%.0f downs=%d ups=%d pressed-after=%lu",
	    frame.w, grown.w, d.downs, d.ups, d.after);
	result("edge-press-resizes",
	    grown.w >= frame.w + 78 && grown.w <= frame.w + 82 && d.downs == 0 && d.ups == 0 && d.after == 0, detail);

	/* movable by the background: a view that lets the press move the window */
	SEND(void, signed char)(window, S("setMovableByWindowBackground:"), 1);
	use_content_view("NSView");
	d = drag_window(-100, -60);
	moved = is_at(left - 100, top - 60, &seen);
	snprintf(detail, sizeof detail, "moved=%d read=%.0f,%.0f pressed-after=%lu", moved, seen.x, seen.y, d.after);
	result("background-press-moves-the-window", moved && d.after == 0, detail);
	if (moved) {
		left -= 100;
		top -= 60;
	}

	/* and one with a -mouseDown: of its own, which keeps it */
	use_content_view("DragProbePressView");
	d = drag_window(100, 60);
	int stayed = is_at(left, top, &seen);
	snprintf(detail, sizeof detail, "downs=%d ups-held=%d ups=%d stayed=%d", d.downs, d.ups_held, d.ups, stayed);
	result("own-mouse-down-keeps-the-press", d.downs == 1 && d.ups_held == 0 && d.ups == 1 && stayed, detail);

	/* the row of a trailing accessory view, 30 points high: empty to the left of the view */
	SEND(void)(window, S("close"));
	pump(500);
	window = open_window(TITLED, 400, 300, "window-drag-floating");
	Rect tab = { 0, 0, 100, 30 };
	id tabs = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), tab);
	id accessory = SEND(id)(SEND(id)(C("NSTitlebarAccessoryViewController"), S("alloc")), S("init"));
	SEND(void, id)(accessory, S("setView:"), tabs);
	SEND(void, long)(accessory, S("setLayoutAttribute:"), 6);
	SEND(void, id)(window, S("addTitlebarAccessoryViewController:"), accessory);
	pump(500);
	found = locate();
	/* the row is what lies above the content view */
	Rect under = rect_of(SEND(id)(window, S("contentView")), "frame"), outer = rect_of(window, "frame");
	d = drag_from(left + 100, top + (long)(outer.h - under.y - under.h) - 15, 80, 50);
	moved = is_at(left + 80, top + 50, &seen);
	if (moved) {
		left += 80;
		top += 50;
	}
	drag_from(left + 100, top + 150, -80, -50);
	stayed = is_at(left, top, &seen);
	snprintf(detail, sizeof detail, "found=%d moved=%d content-press-stayed=%d pressed-after=%lu",
	    found, moved, stayed, d.after);
	result("title-bar-strip-moves-the-window", found && moved && stayed && d.after == 0, detail);

	/* a tiled window: the compositor ignores the request, and the release is the only one */
	SEND(void)(window, S("close"));
	pump(500);
	window = open_window(RESIZABLE, 400, 300, "window-drag-tiled");
	pump(800);
	use_content_view("DragProbeDragView");
	point_at(screen_w / 2 + 1, screen_h / 2);
	d = drag_from(screen_w / 2, screen_h / 2, 60, 40);
	snprintf(detail, sizeof detail, "downs=%d ups-held=%d ups=%d pressed-after=%lu", d.downs, d.ups_held, d.ups, d.after);
	result("ignored-request-leaves-one-mouse-up", d.downs == 1 && d.ups_held == 0 && d.ups == 1 && d.after == 0,
	    detail);

	/* in full screen: a held press asks the window system for nothing, and a press on the background of a window
	 * movable by it starts no drag of AppKit's own, which would take the event loop until the release */
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000);
	use_content_view("DragProbePressView");
	point_at(screen_w / 2 + 1, screen_h / 2);
	point_at(screen_w / 2, screen_h / 2);
	downs = ups = 0;
	button(1);
	unsigned long holding = pressed_buttons();
	signed char taken = SEND(signed char)(window, S("_beginWindowDrag"));
	button(0);
	Rect filled = rect_of(window, "frame");
	SEND(void, signed char)(window, S("setMovableByWindowBackground:"), 1);
	use_content_view("NSView");
	drag_from(screen_w / 2, screen_h / 2, 60, 40);
	Rect kept = rect_of(window, "frame");
	snprintf(detail, sizeof detail, "width=%.0f held=%lu taken=%d frame=%.0f,%.0f->%.0f,%.0f",
	    filled.w, holding, (int)taken, filled.x, filled.y, kept.x, kept.y);
	result("a-window-in-full-screen-is-not-dragged",
	    filled.w == screen_w && holding == 1 && taken == 0 && kept.x == filled.x && kept.y == filled.y, detail);

	SEND(void)(window, S("close"));
	pump(300);

	if (failed)
		printf("PROBE-FAIL window-drag: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-drag: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
