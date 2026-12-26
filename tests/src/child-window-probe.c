/* child-window-probe: titleless child windows sit where the application puts them. A child added before or
 * after the parent is shown is a wl_subsurface of the parent's surface at the difference of the two frames
 * (cocoa origin flipped); it travels with a move of the parent's origin, stays put when the parent resizes,
 * stacks by NSWindowAbove/NSWindowBelow and by addition order, nests, comes back after removal, hiding,
 * full screen and back, and goes away with the parent without keeping a pointer to it. Pointer input at the
 * child's position reaches the child's window with its own coordinates, while keys go to [NSApp keyWindow];
 * ignoresMouseEvents passes the pointer through. The parent's corner on the output is measured from the
 * answer to two virtual-pointer motions, as the compositor and not the client places a floating window.
 * Needs a Wayland compositor with virtual input, as in the window gate (sway). Link dependency is
 * libSystem only; everything else is loaded at run time.
 * Prints "CHILD-WINDOW <case> ok|FAIL (...)" and then "PROBE-OK child-window-probe: N cases" or
 * "PROBE-FAIL child-window-probe: F of N cases failed"; exit code 0 / 1. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define FIXED (1UL | 2 | 4)
#define ABOVE 1
#define BELOW -1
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

static id app, run_mode, parent, child, child2, topA, topB, grandchild;
static id key_child, below_child, rootP, A, B;
static int failed, total;
static Rect screen, parentFrame;
/* output pixels of the located window's top-left corner, and its frame at that moment */
static long loc_left, loc_top;
static Rect loc_anchor;
struct anchor_state { long left, top; Rect frame; };
static struct anchor_state parent_anchor, root_anchor, child_anchor, active_anchor;
static const char *expect_name = "none";
static double expect_dx = -1000.0, expect_dy = -1000.0;

static const char *window_name(id w)
{
	if (!w)
		return "none";
	if (w == parent)
		return "parent";
	if (w == child)
		return "child";
	if (w == child2)
		return "child2";
	if (w == topA)
		return "topA";
	if (w == topB)
		return "topB";
	if (w == grandchild)
		return "grandchild";
	if (w == key_child)
		return "key_child";
	if (w == below_child)
		return "below_child";
	if (w == rootP)
		return "rootP";
	if (w == A)
		return "A";
	if (w == B)
		return "B";
	return "other";
}

static void save_anchor(struct anchor_state *a)
{
	a->left = loc_left;
	a->top = loc_top;
	a->frame = loc_anchor;
	active_anchor = *a;
}
/* what -sendEvent: of the hit-test window subclass saw */
static id hit_window;
static double hit_x, hit_y;
static int hit_key, hit_mouse;
static id key_window;
static int resized, did_enter, did_exit;

#include "probe-await.h"

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL child-window-probe: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

static id str(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static Rect rect_of(id object, const char *name)
{
	Rect rect = { 0, 0, 0, 0 };
	if (object)
		((void (*)(Rect *, id, SEL))msg_stret)(&rect, object, S(name));
	return rect;
}

static Point pointer_in_window(id window)
{
	return ((Point (*)(id, SEL))msg)(window, S("mouseLocationOutsideOfEventStream"));
}

static void on_send_event(id self, SEL cmd, id event)
{
	(void)cmd;
	long type = SEND(long)(event, S("type"));
	Point loc = ((Point (*)(id, SEL))msg)(event, S("locationInWindow"));
	hit_window = self;
	hit_x = loc.x;
	hit_y = loc.y;
	if (type == 10)
		hit_key++;
	else
		hit_mouse++;
}

static signed char on_can_become_key(id self, SEL cmd) { (void)self; (void)cmd; return 1; }
static void on_resize(id self, SEL cmd, id note) { (void)self; (void)cmd; (void)note; resized++; }
static void on_did_enter(id self, SEL cmd, id note) { (void)self; (void)cmd; (void)note; did_enter++; }
static void on_did_exit(id self, SEL cmd, id note) { (void)self; (void)cmd; (void)note; did_exit++; }

struct hit_state {
	int min_mouse;
	int min_key;
};

static int ready_hit_mouse(void *ctx)
{
	struct hit_state *w = ctx;
	return hit_mouse >= w->min_mouse;
}

static void describe_hit_mouse(void *ctx, char *buf, size_t n)
{
	struct hit_state *w = ctx;
	snprintf(buf, n, "hit_window=%p hit_mouse=%d hit_key=%d (wanted %d mouse events)",
	    (void *)hit_window, hit_mouse, hit_key, w->min_mouse);
}

static int ready_hit_key(void *ctx)
{
	struct hit_state *w = ctx;
	return hit_key >= w->min_key;
}

static void describe_hit_key(void *ctx, char *buf, size_t n)
{
	struct hit_state *w = ctx;
	snprintf(buf, n, "hit_window=%p hit_key=%d hit_mouse=%d (wanted %d key events)",
	    (void *)hit_window, hit_key, hit_mouse, w->min_key);
}

struct frame_state {
	id window;
	Rect before;
};

static int ready_frame_changed(void *ctx)
{
	struct frame_state *w = ctx;
	Rect f = rect_of(w->window, "frame");
	return f.x != w->before.x || f.y != w->before.y || f.w != w->before.w || f.h != w->before.h;
}

static void describe_frame_changed(void *ctx, char *buf, size_t n)
{
	struct frame_state *w = ctx;
	Rect f = rect_of(w->window, "frame");
	snprintf(buf, n, "frame=%.0f,%.0f->%.0fx%.0f (was %.0f,%.0f->%.0fx%.0f)",
	    f.x, f.y, f.w, f.h, w->before.x, w->before.y, w->before.w, w->before.h);
}

static void wait_frame_change(const char *what, id window, int ms)
{
	struct frame_state w = { window, rect_of(window, "frame") };
	probe_await(what, ready_frame_changed, describe_frame_changed, &w, ms);
}

struct flag_state {
	int *flag;
	int before;
};

static int ready_flag_changed(void *ctx)
{
	struct flag_state *w = ctx;
	return *w->flag != w->before;
}

static void describe_flag_changed(void *ctx, char *buf, size_t n)
{
	struct flag_state *w = ctx;
	snprintf(buf, n, "flag=%d (was %d)", *w->flag, w->before);
}

static void wait_flag(const char *what, int *flag, int ms)
{
	struct flag_state w = { flag, *flag };
	probe_await(what, ready_flag_changed, describe_flag_changed, &w, ms);
}

/* START_HIT_DIAGNOSTICS */
static void res(const char *name, int ok, Rect is)
{
	printf("CHILD-WINDOW %s %s (%.0fx%.0f at %.0f,%.0f) hit=%s hit_x=%.0f hit_y=%.0f "
	    "want=%s dx=%.0f dy=%.0f want_xy=%.0f,%.0f\n", name, ok ? "ok" : "FAIL",
	    is.w, is.h, is.x, is.y, window_name(hit_window), hit_x, hit_y,
	    expect_name, expect_dx, expect_dy,
	    expect_dx > -999.0 ? expect_dx : -1000.0,
	    expect_dy > -999.0 ? expect_dy : -1000.0);
	fflush(stdout);
	total++;
	failed += !ok;
}

/* START_WAYLAND_PROBE_ROLE_DIAGNOSTICS */
static void res_state(const char *name, int ok, const char *fmt, ...)
{
	char detail[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(detail, sizeof detail, fmt, ap);
	va_end(ap);
	printf("CHILD-WINDOW %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	failed += !ok;
}

static void *wayland_ivar(id window, const char *name)
{
	id platform = window ? SEND(id)(window, S("platformWindow")) : 0;
	void *ivar;
	if (!platform || !variable_of || !offset_of)
		return NULL;
	ivar = variable_of(C("WaylandWindow"), name);
	if (!ivar)
		return NULL;
	return (char *)platform + offset_of(ivar);
}

static void *wayland_pointer(id window, const char *name)
{
	void *slot = wayland_ivar(window, name);
	return slot ? *(void **)slot : NULL;
}

static int wayland_int(id window, const char *name)
{
	void *slot = wayland_ivar(window, name);
	return slot ? *(int *)slot : -1;
}

static int wayland_bool(id window, const char *name)
{
	void *slot = wayland_ivar(window, name);
	return slot ? *(signed char *)slot : -1;
}

struct role_state {
	id window;
	int subsurface;
};

static int ready_role(void *ctx)
{
	struct role_state *w = ctx;
	if (wayland_int(w->window, "_surfaceState") != 2)
		return 0;
	void *sub = wayland_pointer(w->window, "_subsurface");
	void *top = wayland_pointer(w->window, "_xdgToplevel");
	return w->subsurface ? (sub != NULL && top == NULL) : (top != NULL && sub == NULL);
}

static void describe_role(void *ctx, char *buf, size_t n)
{
	struct role_state *w = ctx;
	snprintf(buf, n, "state=%d mapped=%d subsurface=%p toplevel=%p (wanted %s)",
	    wayland_int(w->window, "_surfaceState"), wayland_bool(w->window, "_mapped"),
	    wayland_pointer(w->window, "_subsurface"), wayland_pointer(w->window, "_xdgToplevel"),
	    w->subsurface ? "subsurface" : "toplevel");
}

static int wait_role(const char *what, id window, int subsurface, int ms)
{
	struct role_state w = { window, subsurface };
	return probe_await(what, ready_role, describe_role, &w, ms);
}
/* END_WAYLAND_PROBE_ROLE_DIAGNOSTICS */

static void want_hit(const char *name, id expected, double dx, double dy)
{
	expect_name = name;
	expect_dx = dx;
	expect_dy = dy;
}

static int near(double a, double b) { return (a - b < 2.0) && (b - a < 2.0); }

/* Coordinates of a click at dx right and dy down from frame's top-left, expressed in of's own space. */
static int hit_in_of(id expected, Rect frame, double dx, double dy, Rect of)
{
	return hit_window == expected && hit_mouse > 0 &&
	    near(hit_x, (frame.x + dx) - of.x) &&
	    near(hit_y, (frame.y + frame.h - dy) - of.y);
}
/* END_HIT_DIAGNOSTICS */

static id open_hit_window(id cls, unsigned long style, double x, double y, double w, double h)
{
	Rect content = { x, y, w, h };
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(cls, S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), content, style, 2, 0);
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	return made;
}

static Rect shifted(Rect r, double dx, double dy)
{
	Rect moved = r;
	moved.x += dx;
	moved.y += dy;
	return moved;
}

/* output point in pixels from the top left corner */
static void send_point(long x, long y)
{
	union wl_argument args[5];
	args[0].u = input_time += 10;
	args[1].u = (uint32_t)x;
	args[2].u = (uint32_t)y;
	args[3].u = (uint32_t)screen.w;
	args[4].u = (uint32_t)screen.h;
	marshal(virtual_pointer, 1, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
}

static void click_pointer(void)
{
	union wl_argument args[4];
	args[0].u = input_time += 10;
	args[1].u = 0x110; /* BTN_LEFT */
	args[2].u = 1;
	marshal(virtual_pointer, 2, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	args[0].u = input_time += 10;
	args[2].u = 0;
	marshal(virtual_pointer, 2, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
}

static const char probe_keymap[] =
	"xkb_keymap { xkb_keycodes { minimum = 8; maximum = 255; <AC01> = 38; };"
	" xkb_types { include \"complete\" }; xkb_compatibility { include \"complete\" };"
	" xkb_symbols { key <AC01> { [ a ] }; }; };";

static void press_key_a(void)
{
	static int has_keymap;
	if (!has_keymap) {
		char path[] = "/tmp/probe-child-keymap.XXXXXX";
		int file = mkstemp(path);
		if (file < 0 || write(file, probe_keymap, sizeof probe_keymap) != (ssize_t)sizeof probe_keymap)
			die("no file for the keymap");
		unlink(path);
		union wl_argument args[3];
		args[0].u = 1;
		args[1].h = file;
		args[2].u = sizeof probe_keymap;
		marshal(virtual_keyboard, 0, 0, 1, 0, args);
		roundtrip(wl);
		close(file);
		has_keymap = 1;
	}
	keyboard_request(2, 0, 0, 0, 0);
	keyboard_request(1, input_time += 10, 38, 1, 0);
	keyboard_request(1, input_time += 10, 38, 0, 0);
	flush(wl);
}

/* The client does not choose where sway puts a floating window: measure its top-left output corner from
 * the answer to two own motions around a point known to be inside that window (window-drag-probe.c). */
struct locate_state {
	id window;
	Point before;
	Point p1;
	long at_x, at_y;
};

static int ready_locate_first(void *ctx)
{
	struct locate_state *s = ctx;
	Point p = pointer_in_window(s->window);
	return p.x != s->before.x || p.y != s->before.y;
}

static void describe_locate_first(void *ctx, char *buf, size_t n)
{
	struct locate_state *s = ctx;
	Point p = pointer_in_window(s->window);
	Rect f = rect_of(s->window, "frame");
	snprintf(buf, n, "pointer=%.0f,%.0f frame=%.0fx%.0f at %ld,%ld (was %.0f,%.0f)",
	    p.x, p.y, f.w, f.h, s->at_x, s->at_y, s->before.x, s->before.y);
}

static int ready_locate_second(void *ctx)
{
	struct locate_state *s = ctx;
	Point p = pointer_in_window(s->window);
	Rect f = rect_of(s->window, "frame");
	return p.x == s->p1.x - LOCATE_DX && p.y == s->p1.y + LOCATE_DY &&
	    p.x > 0 && p.x < f.w && p.y > 0 && p.y < f.h;
}

static void describe_locate_second(void *ctx, char *buf, size_t n)
{
	struct locate_state *s = ctx;
	Point p = pointer_in_window(s->window);
	Rect f = rect_of(s->window, "frame");
	snprintf(buf, n, "pointer=%.0f,%.0f frame=%.0fx%.0f (wanted %.0f,%.0f)",
	    p.x, p.y, f.w, f.h, s->p1.x - LOCATE_DX, s->p1.y + LOCATE_DY);
}

static int locate(id window, long at_x, long at_y)
{
	double end = probe_now() + 1.2;
	struct locate_state s = { window, { 0, 0 }, { 0, 0 }, at_x, at_y };
	int answered = 0;
	while (probe_now() < end) {
		double span = (end - probe_now()) * 1000.0;
		int ms = span > 300 ? 300 : (int)span;
		s.before = pointer_in_window(window);
		send_point(at_x + LOCATE_DX, at_y + LOCATE_DY);
		if (!probe_await("wl_pointer.enter/motion to the locate offset",
				ready_locate_first, describe_locate_first, &s, ms))
			continue;
		s.p1 = pointer_in_window(window);
		send_point(at_x, at_y);
		span = (end - probe_now()) * 1000.0;
		if (span <= 0)
			break;
		ms = span > 300 ? 300 : (int)span;
		if (probe_await("wl_pointer.motion back to the locate point",
				ready_locate_second, describe_locate_second, &s, ms)) {
			answered = 1;
			break;
		}
	}
	Point p = pointer_in_window(window);
	Rect f = rect_of(window, "frame");
	loc_left = at_x - (long)p.x;
	loc_top = at_y - (long)(f.h - p.y);
	loc_anchor = f;
	if (!answered) {
		printf("PROBE-WAIT locating the window with two motions timed out "
		    "(pointer=%.0f,%.0f frame=%.0fx%.0f)\n", p.x, p.y, f.w, f.h);
		fflush(stdout);
	}
	return answered;
}

/* a floating 400x300 parent is placed near the middle of the output; its bottom-left is clear of children */
static void locate_floating_parent(void)
{
	long x = (long)(screen.w / 2) - 150, y = (long)(screen.h / 2) + 100;
	if (!locate(parent, x, y))
		locate(parent, (long)(screen.w / 2), (long)(screen.h / 2));
}

static void relocate_parent(void)
{
	long x = loc_left + 20, y = loc_top + loc_anchor.h - 20;
	if (!locate(parent, x, y))
		locate_floating_parent();
}

/* Cocoa frame (bottom-left origin) point dx,dy -> output pixels from top-left through the located anchor.
 * The parent's own output corner and its frame at the moment of location determine every descendant. */
static void click_in(Rect frame, double dx, double dy)
{
	long px = (long)(active_anchor.left + (frame.x - active_anchor.frame.x) + dx);
	long py = (long)(active_anchor.top + (active_anchor.frame.h - frame.h) -
	    (frame.y - active_anchor.frame.y) + dy);
	hit_window = 0;
	hit_x = hit_y = -1000.0;
	expect_name = "none";
	expect_dx = expect_dy = -1000.0;
	hit_key = hit_mouse = 0;
	struct hit_state w = { 1, 0 };
	send_point(px, py);
	click_pointer();
	probe_await("wl_pointer.button at the expected point", ready_hit_mouse, describe_hit_mouse, &w, 600);
}

/* An event at dx,dy of frame must reach that window with coordinates in its own space. */
static int check_hit(const char *name, id expected, Rect frame, double dx, double dy)
{
	click_in(frame, dx, dy);
	want_hit(window_name(expected), expected, dx, frame.h - dy);
	int ok = hit_in_of(expected, frame, dx, dy, frame);
	res(name, ok, frame);
	return ok;
}

/* START_WAYLAND_PROBE_HIT_SPACE */
/* When the expected window is not the one whose frame the click was aimed at, express the expected
 * coordinates in the expected window's own space, not in the clicked frame's space. */
static int check_hit_in(const char *name, id expected, Rect frame, double dx, double dy, Rect of)
{
	click_in(frame, dx, dy);
	want_hit(window_name(expected), expected,
	    (frame.x + dx) - of.x, (frame.y + frame.h - dy) - of.y);
	int ok = hit_in_of(expected, frame, dx, dy, of);
	res(name, ok, frame);
	return ok;
}
/* END_WAYLAND_PROBE_HIT_SPACE */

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
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	SEND(id)(C("NSObject"), S("class"));
	id delegate_class = allocate_class(C("NSObject"), "ChildWindowDelegate", 0);
	add_method(delegate_class, S("windowDidResize:"), (void *)on_resize, "v24@0:8@16");
	add_method(delegate_class, S("windowDidEnterFullScreen:"), (void *)on_did_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowDidExitFullScreen:"), (void *)on_did_exit, "v24@0:8@16");
	register_class(delegate_class);
	id hit_class = allocate_class(C("NSWindow"), "ChildHitWindow", 0);
	add_method(hit_class, S("sendEvent:"), (void *)on_send_event, "v24@0:8@16");
	register_class(hit_class);
	id key_class = allocate_class(hit_class, "ChildKeyWindow", 0);
	add_method(key_class, S("canBecomeKeyWindow"), (void *)on_can_become_key, "c16@0:8");
	register_class(key_class);

	make_input_devices();
	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	screen = rect_of(SEND(id)(C("NSScreen"), S("mainScreen")), "frame");
	id delegate = SEND(id)(SEND(id)(C("ChildWindowDelegate"), S("alloc")), S("init"));

	parent = open_hit_window(hit_class, FIXED, 80, 80, 400, 300);
	SEND(void, id)(parent, S("setTitle:"), str("child-window-floating"));
	SEND(void, id)(parent, S("setDelegate:"), delegate);
	SEND(void, id)(parent, S("makeKeyAndOrderFront:"), 0);
	wait_frame_change("xdg_toplevel.configure after showing the parent", parent, 3000);
	probe_drain();
	parentFrame = rect_of(parent, "frame");
	res("parent-output-corner-located",
	    locate(parent, (long)(screen.w / 2), (long)(screen.h / 2)), parentFrame);
	save_anchor(&parent_anchor);

	/* child added before its own first show: no configure can be waited for */
	Rect childAsked = { parentFrame.x + 20, parentFrame.y + parentFrame.h - 60, 100, 40 };
	child = open_hit_window(hit_class, 0, childAsked.x, childAsked.y, childAsked.w, childAsked.h);
	SEND(void, id)(child, S("setTitle:"), str("child-window-floating"));
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), child, ABOVE);
	SEND(void, id)(child, S("orderFront:"), 0);
	probe_drain();
	Rect childFrame = rect_of(child, "frame");
	res("child-before-show-has-its-frame", near(childFrame.x, childAsked.x) &&
	    near(childFrame.y, childAsked.y) && near(childFrame.w, 100) && near(childFrame.h, 40), childFrame);
	check_hit("child-before-show-is-hit-at-its-point", child, childFrame, 10, 10);
	check_hit("beside-the-child-is-the-parent", parent, parentFrame, 10, 10);

	/* child added after the parent is shown: the shown window changes its surface role */
	Rect child2Asked = { parentFrame.x + 20, parentFrame.y + 40, 80, 30 };
	child2 = open_hit_window(hit_class, 0, child2Asked.x, child2Asked.y, child2Asked.w, child2Asked.h);
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), child2, ABOVE);
	SEND(void, id)(child2, S("orderFront:"), 0);
	probe_drain();
	Rect child2Frame = rect_of(child2, "frame");
	check_hit("child-after-show-is-hit-at-its-point", child2, child2Frame, 10, 10);

	/* moving the child's own frame moves the hit point */
	Rect childMoved = childFrame;
	childMoved.x += 40;
	childMoved.y += 12;
	SEND(void, Rect, signed char)(child, S("setFrame:display:"), childMoved, 1);
	probe_drain();
	childFrame = rect_of(child, "frame");
	check_hit("child-frame-move-moves-the-hit-point", child, childFrame, 20, 20);

	/* an application move of the parent carries the child by the same origin delta; sway keeps the
	 * floating parent where it is, so the measured output corner keeps its place and only the anchor moves */
	Point delta = { 30, 20 };
	Point origin = { parentFrame.x + delta.x, parentFrame.y + delta.y };
	SEND(void, Point)(parent, S("setFrameOrigin:"), origin);
	probe_drain();
	parentFrame = rect_of(parent, "frame");
	/* START_WAYLAND_PROBE_PARENT_MOVE_ANCHOR */
	/* Sway keeps the floating parent's output corner while its Cocoa frame moves: refresh only the
	 * anchor's frame so child clicks are converted from the parent's new origin. */
	active_anchor.frame = parentFrame;
	parent_anchor.frame = parentFrame;
	/* END_WAYLAND_PROBE_PARENT_MOVE_ANCHOR */
	childFrame = shifted(childFrame, delta.x, delta.y);
	child2Frame = shifted(child2Frame, delta.x, delta.y);
	check_hit("parent-move-carries-the-child", child, childFrame, 20, 20);

	/* a resize of the parent does not move the child: the anchor is its bottom-left corner */
	Rect resizedParent = parentFrame;
	resizedParent.w += 60;
	resizedParent.h += 40;
	SEND(void, Rect, signed char)(parent, S("setFrame:display:"), resizedParent, 1);
	probe_drain();
	parentFrame = rect_of(parent, "frame");
	relocate_parent();
	save_anchor(&parent_anchor);
	check_hit("parent-resize-keeps-the-child-at-bottom-left", child, childFrame, 10, 10);

	/* order: two overlapping children, above then below */
	Rect overlap = { parentFrame.x + 150, parentFrame.y + 150, 120, 50 };
	topA = open_hit_window(hit_class, 0, overlap.x, overlap.y, overlap.w, overlap.h);
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), topA, ABOVE);
	SEND(void, id)(topA, S("orderFront:"), 0);
	probe_drain();
	topB = open_hit_window(hit_class, 0, overlap.x, overlap.y, overlap.w, overlap.h);
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), topB, ABOVE);
	SEND(void, id)(topB, S("orderFront:"), 0);
	probe_drain();
	check_hit("second-child-above-first", topB, overlap, 60, 20);
	SEND(void, id)(parent, S("removeChildWindow:"), topB);
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), topB, BELOW);
	SEND(void, id)(topB, S("orderFront:"), 0);
	probe_drain();
	check_hit("child-ordered-below-goes-under-sibling", topA, overlap, 60, 20);

	/* a sibling is closed and freed: showing its neighbour must not touch the stale sibling pointer */
	SEND(void)(topB, S("close"));
	SEND(void)(topB, S("release"));
	probe_drain();
	SEND(void, id)(topA, S("orderOut:"), 0);
	probe_drain();
	SEND(void, id)(topA, S("orderFront:"), 0);
	probe_drain();
	check_hit("closed-sibling-does-not-break-order", topA, overlap, 60, 20);

	/* child of a child */
	Rect grandAsked = { overlap.x + 10, overlap.y + overlap.h - 25, 60, 20 };
	grandchild = open_hit_window(hit_class, 0, grandAsked.x, grandAsked.y, grandAsked.w, grandAsked.h);
	SEND(void, id, long)(topA, S("addChildWindow:ordered:"), grandchild, ABOVE);
	SEND(void, id)(grandchild, S("orderFront:"), 0);
	probe_drain();
	Rect grandFrame = rect_of(grandchild, "frame");
	check_hit("child-of-child-is-hit", grandchild, grandFrame, 10, 10);

	/* moving a parent that has a grandchild moves it once, not twice */
	Point gdelta = { 25, 15 };
	Point topAOrigin = { overlap.x + gdelta.x, overlap.y + gdelta.y };
	SEND(void, Point)(topA, S("setFrameOrigin:"), topAOrigin);
	probe_drain();
	check_hit("parent-move-carries-the-grandchild", grandchild,
	    shifted(grandFrame, gdelta.x, gdelta.y), 10, 10);

	/* remove and add again: the role of a shown window is renewed */
	SEND(void, id)(parent, S("removeChildWindow:"), child);
	probe_drain();
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), child, ABOVE);
	SEND(void, id)(child, S("orderFront:"), 0);
	probe_drain();
	check_hit("removed-and-readded-child-is-hit", child, childFrame, 10, 10);

	/* hiding and showing the parent; while it is hidden, move and reorder the child: a commit of the
	 * hidden parent's surface would throw away its configure and leave the window invisible */
	SEND(void, id)(parent, S("orderOut:"), 0);
	probe_drain();
	click_in(childFrame, 10, 10);
	want_hit("child", child, 10, 10);
	res("hidden-parent-hides-the-child", hit_window != child, childFrame);
	Rect childHiddenMoved = shifted(childFrame, 15, 10);
	SEND(void, Rect, signed char)(child, S("setFrame:display:"), childHiddenMoved, 1);
	SEND(void, id)(parent, S("removeChildWindow:"), child);
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), child, ABOVE);
	probe_drain();
	SEND(void, id)(parent, S("orderFront:"), 0);
	wait_frame_change("xdg_toplevel.configure when the parent is shown again", parent, 3000);
	probe_drain();
	parentFrame = rect_of(parent, "frame");
	childFrame = rect_of(child, "frame");
	relocate_parent();
	save_anchor(&parent_anchor);
	check_hit("shown-parent-shows-the-child-again", child, childFrame, 10, 10);
	check_hit("shown-parent-is-hit-too", parent, parentFrame, 10, 10);

	/* full screen and back: the child travels with the parent's origin */
	Rect beforeFull = parentFrame;
	double childOffsetX = childFrame.x - beforeFull.x;
	double childOffsetY = childFrame.y - beforeFull.y;
	resized = did_enter = 0;
	SEND(void, id)(parent, S("toggleFullScreen:"), 0);
	wait_flag("xdg_toplevel.configure full screen", &did_enter, 3000);
	Rect fullFrame = rect_of(parent, "frame");
	/* START_WAYLAND_PROBE_FULLSCREEN_ANCHOR */
	/* Full screen keeps this window's own frame: locate from inside it, not from the output centre. */
	locate(parent, (long)(fullFrame.w / 2), (long)(fullFrame.h / 2));
	/* END_WAYLAND_PROBE_FULLSCREEN_ANCHOR */
	save_anchor(&parent_anchor);
	Rect fullChild = { fullFrame.x + childOffsetX, fullFrame.y + childOffsetY, childFrame.w, childFrame.h };
	check_hit("full-screen-parent-carries-the-child", child, fullChild, 10, 10);
	resized = did_exit = 0;
	SEND(void, id)(parent, S("toggleFullScreen:"), 0);
	wait_flag("xdg_toplevel.configure back from full screen", &did_exit, 3000);
	parentFrame = rect_of(parent, "frame");
	locate_floating_parent();
	save_anchor(&parent_anchor);
	check_hit("back-from-full-screen-brings-the-child", child, childFrame, 10, 10);

	/* input: a key while the pointer is on the child reaches [NSApp keyWindow] */
	if (check_hit("child-focus-before-key", child, childFrame, 10, 10)) {
		key_window = SEND(id)(app, S("keyWindow"));
		hit_key = 0;
		hit_window = 0;
		press_key_a();
		struct hit_state w = { 0, 1 };
		probe_await("wl_keyboard.key at child focus", ready_hit_key, describe_hit_key, &w, 800);
		res("key-at-child-focus-goes-to-key-window", key_window == parent &&
		    hit_key > 0 && hit_window == parent, childFrame);
	} else {
		res("key-at-child-focus-goes-to-key-window", 0, childFrame);
	}

	/* a titleless child that can become key gets the key; the parent gets it back once it is key */
	key_child = open_hit_window(key_class, 0, childFrame.x, childFrame.y, childFrame.w, childFrame.h);
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), key_child, ABOVE);
	SEND(void, id)(key_child, S("orderFront:"), 0);
	probe_drain();
	SEND(void)(key_child, S("makeKeyWindow"));
	probe_drain();
	hit_key = 0;
	hit_window = 0;
	press_key_a();
	struct hit_state kw = { 0, 1 };
	probe_await("wl_keyboard.key at the key child", ready_hit_key, describe_hit_key, &kw, 800);
	res("key-reaches-key-child", hit_key > 0 && hit_window == key_child, childFrame);
	SEND(void)(parent, S("makeKeyWindow"));
	probe_drain();
	hit_key = 0;
	hit_window = 0;
	press_key_a();
	probe_await("wl_keyboard.key after the parent becomes key", ready_hit_key, describe_hit_key, &kw, 800);
	res("key-returns-to-key-parent", hit_key > 0 && hit_window == parent, childFrame);

	/* START_WAYLAND_PROBE_KEY_CHILD_CLEANUP */
	/* key_child was created exactly over child: take it away before the remaining pointer cases. */
	SEND(void, id)(parent, S("removeChildWindow:"), key_child);
	SEND(void, id)(key_child, S("orderOut:"), 0);
	probe_drain();
	check_hit("key-child-removed-reveals-the-child", child, childFrame, 10, 10);
	/* END_WAYLAND_PROBE_KEY_CHILD_CLEANUP */

	/* NSWindowBelow places a child under the opaque parent surface */
	Rect belowRect = { parentFrame.x + 60, parentFrame.y + 60, 60, 30 };
	below_child = open_hit_window(hit_class, 0, belowRect.x, belowRect.y, belowRect.w, belowRect.h);
	SEND(void, id, long)(parent, S("addChildWindow:ordered:"), below_child, BELOW);
	SEND(void, id)(below_child, S("orderFront:"), 0);
	probe_drain();
	check_hit_in("below-child-is-under-parent", parent, belowRect, 20, belowRect.h - 15, parentFrame);

	/* a titleless child of a titleless child whose parent is then attached to a new parent */
	rootP = open_hit_window(hit_class, FIXED, 60, 60, 520, 400);
	SEND(void, id)(rootP, S("setTitle:"), str("child-window-floating"));
	SEND(void, id)(rootP, S("setDelegate:"), delegate);
	SEND(void, id)(rootP, S("makeKeyAndOrderFront:"), 0);
	wait_frame_change("xdg_toplevel.configure for the second floating parent", rootP, 2000);
	locate(rootP, (long)(screen.w / 2), (long)(screen.h / 2));
	save_anchor(&root_anchor);
	Rect rootFrame = rect_of(rootP, "frame");
	Rect AFrame = { rootFrame.x + 30, rootFrame.y + 30, 240, 200 };
	A = open_hit_window(hit_class, 0, AFrame.x, AFrame.y, AFrame.w, AFrame.h);
	SEND(void, id)(A, S("setDelegate:"), delegate);
	SEND(void, id)(A, S("makeKeyAndOrderFront:"), 0);
	probe_drain();
	Rect BFrame = { AFrame.x + 20, AFrame.y + 20, 80, 30 };
	B = open_hit_window(hit_class, 0, BFrame.x, BFrame.y, BFrame.w, BFrame.h);
	SEND(void, id, long)(A, S("addChildWindow:ordered:"), B, ABOVE);
	SEND(void, id)(B, S("orderFront:"), 0);
	probe_drain();
	SEND(void, id, long)(rootP, S("addChildWindow:ordered:"), A, ABOVE);
	SEND(void, id)(A, S("orderFront:"), 0);
	probe_drain();
	check_hit("reparented-child-follows-new-parent-surface", B, BFrame, 10, 10);

	/* the second floating parent sits centred over the first one: hide it before hitting the first one's child */
	SEND(void, id)(rootP, S("orderOut:"), 0);
	probe_drain();
	active_anchor = parent_anchor;
	check_hit("second-parent-out-of-the-way", child, childFrame, 10, 10);

	/* ignoresMouseEvents: empty input region on the child passes the click through to the parent */
	SEND(void, signed char)(child, S("setIgnoresMouseEvents:"), 1);
	probe_drain();
	click_in(childFrame, 10, 10);
	want_hit("parent", parent, (childFrame.x + 10) - parentFrame.x,
	    (childFrame.y + childFrame.h - 10) - parentFrame.y);
	res("ignores-mouse-events-passes-the-click",
	    hit_in_of(parent, childFrame, 10, 10, parentFrame), childFrame);
	SEND(void, signed char)(child, S("setIgnoresMouseEvents:"), 0);
	probe_drain();
	check_hit("mouse-events-return-after-ignores", child, childFrame, 10, 10);

	/* hiding and showing a subsurface child must not ask a NULL xdg_toplevel for a configure */
	SEND(void, id)(child, S("orderOut:"), 0);
	probe_drain();
	click_in(childFrame, 10, 10);
	want_hit("parent", parent, (childFrame.x + 10) - parentFrame.x,
	    (childFrame.y + childFrame.h - 10) - parentFrame.y);
	res("hidden-child-is-not-hit",
	    hit_in_of(parent, childFrame, 10, 10, parentFrame), childFrame);
	SEND(void, id)(child, S("orderFront:"), 0);
	probe_drain();
	check_hit("hidden-child-shown-again-is-hit", child, childFrame, 10, 10);

	/* closing the parent detaches its children before its surface dies */
	SEND(void)(parent, S("close"));
	probe_drain();
	id remainingParent = SEND(id)(child, S("parentWindow"));
	res("closing-parent-leaves-no-parent-pointer", remainingParent == 0, childFrame);
	SEND(void, id)(child, S("orderFront:"), 0);
	wait_frame_change("xdg_toplevel.configure for the orphaned child", child, 2000);
	probe_drain();
	childFrame = rect_of(child, "frame");
	/* START_WAYLAND_PROBE_ORPHAN_ANCHOR */
	/* The promoted child is short: aim above the output centre so both locate motions stay inside it. */
	locate(child, (long)(screen.w / 2), (long)(screen.h / 2) - 20);
	/* END_WAYLAND_PROBE_ORPHAN_ANCHOR */
	save_anchor(&child_anchor);
	check_hit("child-survives-parent-close", child, childFrame, 10, 10);

	/* START_WAYLAND_PROBE_ROLE_CASES */
	/* style changes: a shown borderless child is a subsurface until its style mask asks for a titled toplevel */
	id role_parent = open_hit_window(hit_class, FIXED, 120, 120, 360, 260);
	SEND(void, id)(role_parent, S("setTitle:"), str("child-window-role-parent"));
	SEND(void, id)(role_parent, S("setDelegate:"), delegate);
	SEND(void, id)(role_parent, S("makeKeyAndOrderFront:"), 0);
	wait_frame_change("xdg_toplevel.configure for the role parent", role_parent, 3000);
	probe_drain();
	Rect roleParentFrame = rect_of(role_parent, "frame");
	id role_child = open_hit_window(hit_class, 0, roleParentFrame.x + 30,
	    roleParentFrame.y + 50, 120, 40);
	SEND(void, id)(role_child, S("setTitle:"), str("child-window-role-child"));
	SEND(void, id, long)(role_parent, S("addChildWindow:ordered:"), role_child, ABOVE);
	SEND(void, id)(role_child, S("orderFront:"), 0);
	probe_drain();
	int before_sub = wayland_pointer(role_child, "_subsurface") != NULL &&
	    wayland_pointer(role_child, "_xdgToplevel") == NULL;
	res_state("child-role-before-style-change", before_sub,
	    "state=%d mapped=%d sub=%p top=%p",
	    wayland_int(role_child, "_surfaceState"), wayland_bool(role_child, "_mapped"),
	    wayland_pointer(role_child, "_subsurface"), wayland_pointer(role_child, "_xdgToplevel"));

	SEND(void, unsigned long)(role_child, S("setStyleMask:"), 1UL);
	int titled_configured = wait_role("titled child configure", role_child, 0, 1500);
	void *titled_sub = wayland_pointer(role_child, "_subsurface");
	void *titled_top = wayland_pointer(role_child, "_xdgToplevel");
	void *titled_decoration = wayland_pointer(role_child, "_decoration");
	res_state("child-style-mask-titled-changes-role",
	    titled_configured && titled_sub == NULL && titled_top != NULL && titled_decoration != NULL,
	    "configured=%d state=%d mapped=%d sub=%p top=%p decoration=%p",
	    titled_configured, wayland_int(role_child, "_surfaceState"),
	    wayland_bool(role_child, "_mapped"), titled_sub, titled_top, titled_decoration);

	SEND(void, unsigned long)(role_child, S("setStyleMask:"), 0UL);
	int back_configured = wait_role("borderless child subsurface", role_child, 1, 1500);
	res_state("child-style-mask-borderless-restores-subsurface",
	    back_configured && wayland_pointer(role_child, "_subsurface") != NULL &&
	    wayland_pointer(role_child, "_xdgToplevel") == NULL,
	    "configured=%d state=%d mapped=%d sub=%p top=%p",
	    back_configured, wayland_int(role_child, "_surfaceState"),
	    wayland_bool(role_child, "_mapped"), wayland_pointer(role_child, "_subsurface"),
	    wayland_pointer(role_child, "_xdgToplevel"));

	/* detaching a shown child returns before configure and lets the display event loop bring it */
	SEND(void, id)(role_child, S("setParentWindow:"), 0);
	int detach_state = wayland_int(role_child, "_surfaceState");
	int detach_mapped = wayland_bool(role_child, "_mapped");
	void *detach_sub = wayland_pointer(role_child, "_subsurface");
	void *detach_top = wayland_pointer(role_child, "_xdgToplevel");
	int detach_configured = wait_role("detached child configure", role_child, 0, 1500);
	res_state("detached-child-returns-before-configure",
	    detach_state == 1 && detach_mapped == 0 && detach_sub == NULL && detach_top != NULL &&
	    detach_configured,
	    "after-call state=%d mapped=%d sub=%p top=%p configured=%d",
	    detach_state, detach_mapped, detach_sub, detach_top, detach_configured);

	/* a direct setParentWindow: moves the child between the two parents' child lists */
	id moveA = open_hit_window(hit_class, FIXED, 80, 140, 320, 220);
	SEND(void, id)(moveA, S("setTitle:"), str("child-window-move-a"));
	SEND(void, id)(moveA, S("makeKeyAndOrderFront:"), 0);
	wait_frame_change("xdg_toplevel.configure for the first move parent", moveA, 3000);
	probe_drain();
	id moveB = open_hit_window(hit_class, FIXED, 180, 240, 320, 220);
	SEND(void, id)(moveB, S("setTitle:"), str("child-window-move-b"));
	SEND(void, id)(moveB, S("makeKeyAndOrderFront:"), 0);
	wait_frame_change("xdg_toplevel.configure for the second move parent", moveB, 3000);
	probe_drain();
	Rect moveAFrame = rect_of(moveA, "frame");
	id move_child = open_hit_window(hit_class, 0, moveAFrame.x + 24,
	    moveAFrame.y + 50, 100, 40);
	SEND(void, id, long)(moveA, S("addChildWindow:ordered:"), move_child, ABOVE);
	SEND(void, id)(move_child, S("orderFront:"), 0);
	probe_drain();
	SEND(void, id)(move_child, S("setParentWindow:"), moveB);
	probe_drain();
	unsigned long in_a = SEND(unsigned long, id)(SEND(id)(moveA, S("childWindows")),
	    S("indexOfObjectIdenticalTo:"), move_child);
	unsigned long in_b = SEND(unsigned long, id)(SEND(id)(moveB, S("childWindows")),
	    S("indexOfObjectIdenticalTo:"), move_child);
	id moved_parent = SEND(id)(move_child, S("parentWindow"));
	void *moved_platform_parent = wayland_pointer(move_child, "_parentPlatformWindow");
	id moveB_platform = SEND(id)(moveB, S("platformWindow"));
	res_state("reparent-window-moves-between-child-lists",
	    in_a == (~0UL >> 1) && in_b != (~0UL >> 1) && moved_parent == moveB &&
	    moved_platform_parent == moveB_platform,
	    "in_a=%lu in_b=%lu parent=%p platform_parent=%p parent_platform=%p",
	    in_a, in_b, moved_parent, moved_platform_parent, moveB_platform);

	SEND(void)(moveB, S("close"));
	SEND(void)(moveB, S("release"));
	probe_drain();
	id orphan_parent = SEND(id)(move_child, S("parentWindow"));
	void *orphan_platform_parent = wayland_pointer(move_child, "_parentPlatformWindow");
	res_state("dead-parent-leaves-no-dangling-parent",
	    orphan_parent == 0 && orphan_platform_parent == NULL,
	    "parent=%p platform_parent=%p", orphan_parent, orphan_platform_parent);
	/* END_WAYLAND_PROBE_ROLE_CASES */

	if (failed)
		printf("PROBE-FAIL child-window-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK child-window-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
