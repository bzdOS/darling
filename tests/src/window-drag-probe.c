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
#define LOCATE_DX 7
#define LOCATE_DY 3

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

static id app, run_mode, window, display;
#include "probe-await.h"

static int failed, total;
static long screen_w, screen_h;
/* where the floating window is on the output: its top left corner */
static long left, top;
static int downs, ups;

/* A wait whose condition never becomes true fails the case that reports next: the
 * red line carries what was awaited and the state that took its place. */
static int wait_failures;
static char wait_failed[512];

static int await_event(const char *what, int (*ready)(void *), void (*describe)(void *, char *, size_t),
		void *ctx, int milliseconds)
{
	if (probe_await(what, ready, describe, ctx, milliseconds))
		return 1;
	if (wait_failures == 0) {
		char got[200] = "state unknown";
		if (describe)
			describe(ctx, got, sizeof got);
		snprintf(wait_failed, sizeof wait_failed, "%s: %s", what, got);
	}
	wait_failures++;
	return 0;
}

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

#define POS_UNKNOWN (-999999L)

struct wait_state {
	id window;
	id platform;
	Point before;
	Point want;
	Point alt;
	int has_alt;
	int want_ups;
	long want_shape;
	double want_width;
	unsigned long buttons;
	int acts;
	long wl_buttons;
};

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

static unsigned long pressed_buttons(void)
{
	return SEND(unsigned long)(C("NSEvent"), S("pressedMouseButtons"));
}

static int ready_configured(void *ctx)
{
	struct wait_state *w = ctx;
	long state = ivar_signed(w->platform, "WaylandWindow", "_surfaceState", 4);
	return state == 2 || state == -999999;
}

static void describe_configured(void *ctx, char *buf, size_t n)
{
	struct wait_state *w = ctx;
	Rect f = rect_of(w->window, "frame");
	snprintf(buf, n, "_surfaceState=%ld frame=%.0fx%.0f",
		ivar_signed(w->platform, "WaylandWindow", "_surfaceState", 4), f.w, f.h);
}

static int ready_ordered_out(void *ctx)
{
	struct wait_state *w = ctx;
	return ivar_signed(w->platform, "WaylandWindow", "_orderedOut", 1) != 0;
}

static void describe_ordered_out(void *ctx, char *buf, size_t n)
{
	struct wait_state *w = ctx;
	snprintf(buf, n, "_orderedOut=%ld", ivar_signed(w->platform, "WaylandWindow", "_orderedOut", 1));
}

static int ready_pointer_moved(void *ctx)
{
	struct wait_state *w = ctx;
	Point p = pointer_in_window();
	return p.x != w->before.x || p.y != w->before.y;
}

static void describe_pointer_moved(void *ctx, char *buf, size_t n)
{
	struct wait_state *w = ctx;
	Point p = pointer_in_window();
	snprintf(buf, n, "mouseLocationOutsideOfEventStream=%.0f,%.0f (was %.0f,%.0f)",
		p.x, p.y, w->before.x, w->before.y);
}

static int near_point(Point a, Point b)
{
	return a.x >= b.x - 2 && a.x <= b.x + 2 && a.y >= b.y - 2 && a.y <= b.y + 2;
}

static int ready_pointer_at(void *ctx)
{
	struct wait_state *w = ctx;
	Point p = pointer_in_window();
	return near_point(p, w->want) || (w->has_alt && near_point(p, w->alt));
}

static void describe_pointer_at(void *ctx, char *buf, size_t n)
{
	struct wait_state *w = ctx;
	Point p = pointer_in_window();
	snprintf(buf, n, "mouseLocationOutsideOfEventStream=%.0f,%.0f (wanted %.0f,%.0f%s%.0f,%.0f)",
		p.x, p.y, w->want.x, w->want.y,
		w->has_alt ? " or " : "", w->alt.x, w->alt.y);
}

static int ready_released(void *ctx)
{
	struct wait_state *w = ctx;
	return (!w->want_ups || ups >= 1) && pressed_buttons() == 0;
}

static void describe_released(void *ctx, char *buf, size_t n)
{
	struct wait_state *w = ctx;
	snprintf(buf, n, "ups=%d pressedMouseButtons=%lu _pointerButtonMask=%ld (wanted %s)",
		ups, pressed_buttons(), ivar_signed(display, "WaylandDisplay", "_pointerButtonMask", 4),
		w->want_ups ? "ups>=1 and no buttons" : "no buttons held");
}

struct locate_state {
	Point before;
	Point p1;
};

static int ready_locate_first(void *ctx)
{
	struct locate_state *s = ctx;
	Point p = pointer_in_window();
	return p.x != s->before.x || p.y != s->before.y;
}

static void describe_locate_first(void *ctx, char *buf, size_t n)
{
	struct locate_state *s = ctx;
	Point p = pointer_in_window();
	Rect f = rect_of(window, "frame");
	snprintf(buf, n, "pointer=%.0f,%.0f frame=%.0fx%.0f (was %.0f,%.0f)",
		p.x, p.y, f.w, f.h, s->before.x, s->before.y);
}

static int ready_locate_second(void *ctx)
{
	struct locate_state *s = ctx;
	Point p = pointer_in_window();
	Rect f = rect_of(window, "frame");
	return p.x == s->p1.x - LOCATE_DX && p.y == s->p1.y + LOCATE_DY &&
		p.x > 0 && p.x < f.w && p.y > 0 && p.y < f.h;
}

static void describe_locate_second(void *ctx, char *buf, size_t n)
{
	struct locate_state *s = ctx;
	Point p = pointer_in_window();
	Rect f = rect_of(window, "frame");
	snprintf(buf, n, "pointer=%.0f,%.0f frame=%.0fx%.0f (wanted %.0f,%.0f)",
		p.x, p.y, f.w, f.h, s->p1.x - LOCATE_DX, s->p1.y + LOCATE_DY);
}

static int ready_button(void *ctx)
{
	struct wait_state *w = ctx;
	long wl = ivar_signed(display, "WaylandDisplay", "_pointerButtonMask", 4);
	return pressed_buttons() != w->buttons || downs + ups != w->acts ||
		(wl != -999999 && wl != w->wl_buttons);
}

static void describe_button(void *ctx, char *buf, size_t n)
{
	struct wait_state *w = ctx;
	snprintf(buf, n, "pressedMouseButtons=%lu (was %lu) downs=%d ups=%d _pointerButtonMask=%ld (was %ld)",
		pressed_buttons(), w->buttons, downs, ups,
		ivar_signed(display, "WaylandDisplay", "_pointerButtonMask", 4), w->wl_buttons);
}

static int ready_shape(void *ctx)
{
	struct wait_state *w = ctx;
	return ivar_signed(display, "WaylandDisplay", "_resizeShape", 4) == w->want_shape;
}

static void describe_shape(void *ctx, char *buf, size_t n)
{
	struct wait_state *w = ctx;
	snprintf(buf, n, "_resizeShape=%ld (wanted %ld)",
		ivar_signed(display, "WaylandDisplay", "_resizeShape", 4), w->want_shape);
}

static int ready_width(void *ctx)
{
	struct wait_state *w = ctx;
	return rect_of(w->window, "frame").w >= w->want_width;
}

static void describe_width(void *ctx, char *buf, size_t n)
{
	struct wait_state *w = ctx;
	Rect f = rect_of(w->window, "frame");
	snprintf(buf, n, "frame=%.0f,%.0f->%.0fx%.0f (wanted width >= %.0f)",
		f.x, f.y, f.w, f.h, w->want_width);
}

static int ready_tiled(void *ctx)
{
	(void)ctx;
	Rect f = rect_of(window, "frame");
	return f.w != 400 || f.h != 300;
}

static void describe_tiled(void *ctx, char *buf, size_t n)
{
	(void)ctx;
	Rect f = rect_of(window, "frame");
	snprintf(buf, n, "frame=%.0f,%.0f->%.0fx%.0f (waited for the tile)", f.x, f.y, f.w, f.h);
}

static long strip_seen = -1;
static int strip_same;

static int ready_strip(void *ctx)
{
	(void)ctx;
	Rect under = rect_of(SEND(id)(window, S("contentView")), "frame");
	Rect outer = rect_of(window, "frame");
	long strip = (long)(outer.h - under.y - under.h);
	if (strip > 0 && strip == strip_seen)
		strip_same = 1;
	strip_seen = strip;
	return strip_same;
}

static void describe_strip(void *ctx, char *buf, size_t n)
{
	(void)ctx;
	Rect under = rect_of(SEND(id)(window, S("contentView")), "frame");
	Rect outer = rect_of(window, "frame");
	snprintf(buf, n, "strip=%.0f content=%.0f,%.0f->%.0fx%.0f outer=%.0fx%.0f",
		outer.h - under.y - under.h, under.x, under.y, under.w, under.h, outer.w, outer.h);
}

static int ready_fullscreen(void *ctx)
{
	(void)ctx;
	Rect f = rect_of(window, "frame");
	return f.x == 0 && f.y == 0 && f.w == screen_w && f.h == screen_h;
}

static void describe_fullscreen(void *ctx, char *buf, size_t n)
{
	(void)ctx;
	Rect f = rect_of(window, "frame");
	snprintf(buf, n, "frame=%.0f,%.0f->%.0fx%.0f (wanted 0,0->%.0fx%.0f)",
		f.x, f.y, f.w, f.h, (double)screen_w, (double)screen_h);
}

/* to a point of the output, in its pixels from the top left corner */
static void send_point(long x, long y)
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
}

static void send_button(int down)
{
	union wl_argument args[3];
	args[0].u = input_time += 10;
	args[1].u = BUTTON_LEFT;
	args[2].u = down;
	marshal(virtual_pointer, 2, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
}

/* the window-local point an output point produces for a known window position on the output */
static Point local_of(long x, long y, long at_left, long at_top)
{
	Rect f = rect_of(window, "frame");
	Point p = { x - at_left, f.h - (y - at_top) };
	return p;
}

static int pos_known(long at_left, long at_top)
{
	return at_left != POS_UNKNOWN && at_top != POS_UNKNOWN;
}

static void point_at(long x, long y, long at_left, long at_top, long alt_left, long alt_top)
{
	struct wait_state w;
	if (!pos_known(at_left, at_top)) {
		w.before = pointer_in_window();
		send_point(x, y);
		await_event("wl_pointer.enter/motion", ready_pointer_moved, describe_pointer_moved, &w, 300);
		return;
	}
	w.want = local_of(x, y, at_left, at_top);
	w.has_alt = pos_known(alt_left, alt_top);
	if (w.has_alt)
		w.alt = local_of(x, y, alt_left, alt_top);
	send_point(x, y);
	await_event("wl_pointer.enter/motion", ready_pointer_at, describe_pointer_at, &w, 300);
}

/* a point outside the window (an edge, full screen, a closed window) gives no enter */
static void point_outside(long x, long y)
{
	send_point(x, y);
	probe_drain();
}

static void button(int down)
{
	struct wait_state w;
	w.buttons = pressed_buttons();
	w.acts = downs + ups;
	w.wl_buttons = ivar_signed(display, "WaylandDisplay", "_pointerButtonMask", 4);
	send_button(down);
	await_event(down ? "wl_pointer.button press" : "wl_pointer.button release",
		ready_button, describe_button, &w, 500);
}

/* -999 for a window that does not answer: an unimplemented selector answers 0 here */
static long direction(id asked, double x, double y)
{
	Point p = { x, y };
	if (!SEND(signed char, SEL)(asked, S("respondsToSelector:"), S("_resizeDirectionForMouseLocation:")))
		return -999;
	return ((long (*)(id, SEL, Point))msg)(asked, S("_resizeDirectionForMouseLocation:"), p);
}

static void result(const char *name, int ok, const char *detail)
{
	int passed = ok && wait_failures == 0;
	printf("WINDOW-DRAG %s %s (%s%s%s)\n", name, passed ? "ok" : "FAIL", detail,
		wait_failures ? "; waited " : "", wait_failures ? wait_failed : "");
	fflush(stdout);
	total++;
	failed += !passed;
	wait_failures = 0;
	wait_failed[0] = '\0';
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
	struct wait_state wait = { made, SEND(id)(made, S("platformWindow")) };
	await_event("xdg_toplevel.configure", ready_configured, describe_configured, &wait, 1200);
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

/* finds the window under the middle of the output from the answer to two own motions;
 * the first point is offset so that the pointer cannot already be there, and the second
 * waits for the exact delta back to the middle (the window's y axis is upside down) */
static int locate(void)
{
	double end = probe_now() + 0.9;
	struct locate_state s;
	int answered = 0;
	while (probe_now() < end) {
		double span = (end - probe_now()) * 1000.0;
		int ms = span > 300 ? 300 : (int)span;
		s.before = pointer_in_window();
		send_point(screen_w / 2 + LOCATE_DX, screen_h / 2 + LOCATE_DY);
		if (!probe_await("wl_pointer.enter/motion to the offset point",
				ready_locate_first, describe_locate_first, &s, ms))
			continue;
		s.p1 = pointer_in_window();
		send_point(screen_w / 2, screen_h / 2);
		span = (end - probe_now()) * 1000.0;
		if (span <= 0)
			break;
		ms = span > 300 ? 300 : (int)span;
		if (probe_await("wl_pointer.motion back to the middle inside the floating window",
				ready_locate_second, describe_locate_second, &s, ms)) {
			answered = 1;
			break;
		}
	}
	Point p = pointer_in_window();
	Rect frame = rect_of(window, "frame");
	left = screen_w / 2 - (long)p.x;
	top = screen_h / 2 - (long)(frame.h - p.y);
	if (!answered) {
		printf("PROBE-WAIT locating the floating window with two motions timed out "
			"(pointer=%.0f,%.0f frame=%.0fx%.0f)\n", p.x, p.y, frame.w, frame.h);
		fflush(stdout);
	}
	return answered;
}

/* whether the window is where at_left, at_top say: the pointer over its middle reads as its middle;
 * alt_left, alt_top is the position a negative check would see if the window had moved */
static int is_at(long at_left, long at_top, long alt_left, long alt_top, Point *seen)
{
	Rect frame = rect_of(window, "frame");
	long x = at_left + (long)frame.w / 2, y = at_top + (long)frame.h / 2;
	point_at(x + 1, y, at_left, at_top, alt_left, alt_top);
	point_at(x, y, at_left, at_top, alt_left, alt_top);
	*seen = pointer_in_window();
	return near_point(*seen, local_of(x, y, at_left, at_top));
}

/* press in the middle of the window, drag by (dx, dy) on the output, release */
enum drag_expect {
	DRAG_TAKEN,
	DRAG_TAKEN_SYSTEM,
	DRAG_EDGE,
	DRAG_KEPT
};

struct drag {
	int downs, ups_held, ups;
	unsigned long held, after;
};

static struct drag drag_from(long x, long y, long dx, long dy, enum drag_expect expect,
		long at_left, long at_top)
{
	struct drag d;
	if (pos_known(at_left, at_top))
		point_at(x, y, at_left, at_top, POS_UNKNOWN, POS_UNKNOWN);
	else
		point_outside(x, y);
	downs = ups = 0;
	button(1);
	struct wait_state w;
	w.window = window;
	if (expect == DRAG_TAKEN || expect == DRAG_TAKEN_SYSTEM) {
		w.want_ups = expect == DRAG_TAKEN;
		await_event("wl_pointer.leave gives the view its mouseUp", ready_released, describe_released, &w, 800);
	} else if (expect == DRAG_EDGE) {
		w.want_shape = 0;
		await_event("wl_pointer.leave clears the resize cursor after the edge press",
			ready_shape, describe_shape, &w, 800);
	} else {
		probe_drain();
	}
	d.downs = downs;
	d.ups_held = ups;
	d.held = pressed_buttons();
	if (expect == DRAG_KEPT && pos_known(at_left, at_top))
		point_at(x + dx, y + dy, at_left, at_top, POS_UNKNOWN, POS_UNKNOWN);
	else
		send_point(x + dx, y + dy);
	if (expect == DRAG_KEPT)
		button(0);
	else
		send_button(0);
	d.ups = ups;
	d.after = pressed_buttons();
	return d;
}

static struct drag drag_window(long dx, long dy, enum drag_expect expect)
{
	Rect frame = rect_of(window, "frame");
	return drag_from(left + (long)frame.w / 2, top + (long)frame.h / 2, dx, dy, expect, left, top);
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
	struct wait_state w = { 0, SEND(id)(fixed, S("platformWindow")) };
	SEND(void)(fixed, S("close"));
	SEND(void)(titled, S("close"));
	await_event("_orderedOut after closing fixed and titled", ready_ordered_out, describe_ordered_out, &w, 800);
	found = locate();

	display = SEND(id)(C("NSDisplay"), S("currentDisplay"));
	point_outside(left + 398, top + 150);
	w.want_shape = SHAPE_E_RESIZE;
	await_event("wl_pointer.motion sets the resize cursor", ready_shape, describe_shape, &w, 300);
	long at_edge = ivar_signed(display, "WaylandDisplay", "_resizeShape", 4);
	point_at(left + 200, top + 150, left, top, POS_UNKNOWN, POS_UNKNOWN);
	w.want_shape = 0;
	await_event("wl_pointer.motion clears the resize cursor", ready_shape, describe_shape, &w, 300);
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
	struct drag d = drag_window(100, 60, DRAG_TAKEN);
	int moved = is_at(left + 100, top + 60, POS_UNKNOWN, POS_UNKNOWN, &seen);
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
	d = drag_from(left + (long)frame.w - 2, top + (long)frame.h / 2, 80, 0, DRAG_EDGE,
		POS_UNKNOWN, POS_UNKNOWN);
	w.window = window;
	w.want_width = frame.w + 78;
	await_event("xdg_toplevel.configure after the edge resize", ready_width, describe_width, &w, 700);
	Rect grown = rect_of(window, "frame");
	snprintf(detail, sizeof detail, "width=%.0f->%.0f downs=%d ups=%d pressed-after=%lu",
	    frame.w, grown.w, d.downs, d.ups, d.after);
	result("edge-press-resizes",
	    grown.w >= frame.w + 78 && grown.w <= frame.w + 82 && d.downs == 0 && d.ups == 0 && d.after == 0, detail);

	/* movable by the background: a view that lets the press move the window */
	SEND(void, signed char)(window, S("setMovableByWindowBackground:"), 1);
	use_content_view("NSView");
	d = drag_window(-100, -60, DRAG_TAKEN_SYSTEM);
	moved = is_at(left - 100, top - 60, POS_UNKNOWN, POS_UNKNOWN, &seen);
	snprintf(detail, sizeof detail,
	    "moved=%d read=%.0f,%.0f downs=%d ups-held=%d ups=%d held=%lu pressed-after=%lu",
	    moved, seen.x, seen.y, d.downs, d.ups_held, d.ups, d.held, d.after);
	result("background-press-moves-the-window",
	    moved && d.downs == 0 && d.ups_held == 0 && d.ups == 0 && d.held == 0 && d.after == 0, detail);
	if (moved) {
		left -= 100;
		top -= 60;
	}

	/* and one with a -mouseDown: of its own, which keeps it */
	use_content_view("DragProbePressView");
	d = drag_window(100, 60, DRAG_KEPT);
	int stayed = is_at(left, top, left + 100, top + 60, &seen);
	snprintf(detail, sizeof detail, "downs=%d ups-held=%d ups=%d stayed=%d", d.downs, d.ups_held, d.ups, stayed);
	result("own-mouse-down-keeps-the-press", d.downs == 1 && d.ups_held == 0 && d.ups == 1 && stayed, detail);

	/* the row of a trailing accessory view, 30 points high: empty to the left of the view */
	w.platform = SEND(id)(window, S("platformWindow"));
	SEND(void)(window, S("close"));
	await_event("_orderedOut after closing the undecorated window", ready_ordered_out, describe_ordered_out, &w, 500);
	window = open_window(TITLED, 400, 300, "window-drag-floating");
	Rect tab = { 0, 0, 100, 30 };
	id tabs = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), tab);
	id accessory = SEND(id)(SEND(id)(C("NSTitlebarAccessoryViewController"), S("alloc")), S("init"));
	SEND(void, id)(accessory, S("setView:"), tabs);
	SEND(void, long)(accessory, S("setLayoutAttribute:"), 6);
	SEND(void, id)(window, S("addTitlebarAccessoryViewController:"), accessory);
	await_event("title-bar strip layout", ready_strip, describe_strip, 0, 500);
	found = locate();
	/* the row is what lies above the content view */
	Rect under = rect_of(SEND(id)(window, S("contentView")), "frame"), outer = rect_of(window, "frame");
	struct drag d_taken = drag_from(left + 100, top + (long)(outer.h - under.y - under.h) - 15, 80, 50,
		DRAG_TAKEN_SYSTEM, left, top);
	moved = is_at(left + 80, top + 50, POS_UNKNOWN, POS_UNKNOWN, &seen);
	if (moved) {
		left += 80;
		top += 50;
	}
	struct drag d_kept = drag_from(left + 100, top + 150, -80, -50, DRAG_KEPT, left, top);
	stayed = is_at(left, top, left - 80, top - 50, &seen);
	snprintf(detail, sizeof detail,
	    "found=%d moved=%d content-press-stayed=%d"
	    " taken downs=%d ups-held=%d ups=%d held=%lu after=%lu"
	    " kept downs=%d ups-held=%d ups=%d held=%lu after=%lu",
	    found, moved, stayed,
	    d_taken.downs, d_taken.ups_held, d_taken.ups, d_taken.held, d_taken.after,
	    d_kept.downs, d_kept.ups_held, d_kept.ups, d_kept.held, d_kept.after);
	result("title-bar-strip-moves-the-window",
	    found && moved && stayed &&
	    d_taken.downs == 0 && d_taken.ups_held == 0 && d_taken.ups == 0 &&
	    d_taken.held == 0 && d_taken.after == 0 &&
	    d_kept.downs == 0 && d_kept.ups_held == 0 && d_kept.ups == 0 &&
	    d_kept.held == 1 && d_kept.after == 0, detail);

	/* a tiled window: the compositor ignores the request, and the release is the only one */
	w.platform = SEND(id)(window, S("platformWindow"));
	SEND(void)(window, S("close"));
	await_event("_orderedOut after closing the titled window", ready_ordered_out, describe_ordered_out, &w, 500);
	window = open_window(RESIZABLE, 400, 300, "window-drag-tiled");
	await_event("compositor tile of the new window", ready_tiled, describe_tiled, 0, 800);
	use_content_view("DragProbeDragView");
	point_outside(screen_w / 2 + 1, screen_h / 2);
	d = drag_from(screen_w / 2, screen_h / 2, 60, 40, DRAG_KEPT, POS_UNKNOWN, POS_UNKNOWN);
	snprintf(detail, sizeof detail, "downs=%d ups-held=%d ups=%d pressed-after=%lu", d.downs, d.ups_held, d.ups, d.after);
	result("ignored-request-leaves-one-mouse-up", d.downs == 1 && d.ups_held == 0 && d.ups == 1 && d.after == 0,
	    detail);

	/* in full screen: a held press asks the window system for nothing, and a press on the background of a window
	 * movable by it starts no drag of AppKit's own, which would take the event loop until the release */
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	await_event("xdg_toplevel.configure full screen", ready_fullscreen, describe_fullscreen, 0, 3000);
	use_content_view("DragProbePressView");
	point_outside(screen_w / 2 + 1, screen_h / 2);
	point_outside(screen_w / 2, screen_h / 2);
	downs = ups = 0;
	button(1);
	unsigned long holding = pressed_buttons();
	signed char taken = SEND(signed char)(window, S("_beginWindowDrag"));
	button(0);
	Rect filled = rect_of(window, "frame");
	SEND(void, signed char)(window, S("setMovableByWindowBackground:"), 1);
	use_content_view("NSView");
	struct drag d_full = drag_from(screen_w / 2, screen_h / 2, 60, 40, DRAG_KEPT, POS_UNKNOWN, POS_UNKNOWN);
	Rect kept = rect_of(window, "frame");
	w.platform = SEND(id)(window, S("platformWindow"));
	SEND(void)(window, S("close"));
	int closed = await_event("_orderedOut after the last close", ready_ordered_out, describe_ordered_out, &w, 300);
	snprintf(detail, sizeof detail,
	    "width=%.0f held=%lu taken=%d frame=%.0f,%.0f->%.0f,%.0f"
	    " closed=%d downs=%d ups-held=%d ups=%d pressed-held=%lu pressed-after=%lu",
	    filled.w, holding, (int)taken, filled.x, filled.y, kept.x, kept.y,
	    closed, d_full.downs, d_full.ups_held, d_full.ups, d_full.held, d_full.after);
	result("a-window-in-full-screen-is-not-dragged",
	    filled.w == screen_w && holding == 1 && taken == 0 && kept.x == filled.x && kept.y == filled.y &&
	    closed && d_full.downs == 0 && d_full.ups_held == 0 && d_full.ups == 0 &&
	    d_full.held == 1 && d_full.after == 0, detail);

	if (failed)
		printf("PROBE-FAIL window-drag: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-drag: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
