/* popup-cell-probe: a standalone NSPopUpButtonCell (the Chrome <select> path).
 * attachPopUpWithFrame:/performClickWithFrame: show the list at the anchor view;
 * choosing an item sends that item's own action to its target, Escape or a
 * click outside sends no action and keeps the selection, and
 * cancelTrackingWithoutAnimation from a timer ends the show. The list belongs
 * to the window of the control, so it follows the control on the compositor.
 * Virtual pointer and keyboard drive the probe like the neighboring window
 * probes. Prints "POPUP-CELL <case> ok|FAIL (<detail>)" and then
 * "PROBE-OK popup-cell-probe: N cases" or
 * "PROBE-FAIL popup-cell-probe: F of N cases failed".
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * PROBE-LINK: System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
 * PROBE-LINK: System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
 */
#include <signal.h>
#include <sys/ucontext.h>
#include <pthread.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double x, y; } Point;

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static long screen_w = 1280, screen_h = 800;
static id app, run_mode;
static int willOpen, didClose, actions;
static long lastTag;
static id menuRef;
static id contextMenuRef;
static id viewRef;
static int stayedOpen, aligned;
static id probeWin;
static char probeError[200];

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL popup-cell-probe: %s%s%s\n", what, why ? ": " : "", why ? why : "");
	fflush(stdout);
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *sym = dlsym(lib, name);
	if (!sym)
		die(name);
	return sym;
}

#include "virtual-input.h"
#include "probe-await.h"

#define BUTTON_LEFT 0x110
#define KEY_DOWN 108
#define KEY_RETURN 28
#define POPUP_ITEM_H 22.0
#define POPUP_BORDER 3.0

static void vbutton(int down)
{
	union wl_argument args[3];
	args[0].u = input_time += 10;
	args[1].u = BUTTON_LEFT;
	args[2].u = down;
	marshal(virtual_pointer, 2, 0, 1, 0, args); /* button */
	marshal(virtual_pointer, 4, 0, 1, 0, args); /* frame */
	flush(wl);
}

static void press_key(uint32_t code)
{
	ensure_keymap();
	keyboard_request(1, input_time += 10, code, 1, 0);
	keyboard_request(1, input_time += 10, code, 0, 0);
	flush(wl);
}

static Rect rect_of(id object, const char *name)
{
	Rect rect = { 0, 0, 0, 0 };
	if (object)
		((void (*)(Rect *, id, SEL))msg_stret)(&rect, object, S(name));
	return rect;
}

/* The fake control view lives in the probe window; this is its screen rect. */
static Rect view_screen_rect(id fv)
{
	Rect bounds = rect_of(fv, "bounds");
	Rect inWindow = { 0, 0, 0, 0 };
	id win = SEND(id)(fv, S("window"));
	if (fv && win) {
		((void (*)(Rect *, id, SEL, Rect, id))msg_stret)(&inWindow, fv,
			S("convertRect:toView:"), bounds, (id)0);
		((void (*)(Rect *, id, SEL, Rect))msg_stret)(&bounds, win,
			S("convertRectToScreen:"), inWindow);
	}
	return bounds;
}

static id string(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

/* Hand every event to the application for sec seconds, so that nothing left
 * over from one case reaches the next one. */
static void drain(double sec)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), sec);
	id mode = string("kCFRunLoopDefaultMode"); /* the value of NSDefaultRunLoopMode */
	do {
		id event = SEND(id, unsigned long, id, id, signed char)(
			app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"),
			~0UL, until, mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	} while (SEND(double)(until, S("timeIntervalSinceNow")) > 0);
}

static void result(const char *name, int ok, const char *detail)
{
	printf("POPUP-CELL %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	failed += !ok;
}

/* NSMenuDelegate, the menu item action and the timer input are C callbacks
 * on one runtime-registered class; the state is file scope like the other probes. */
static void on_menu_will_open(id self, SEL cmd, id menu)
{
	(void)self; (void)cmd; (void)menu;
	willOpen++;
}

static void on_menu_did_close(id self, SEL cmd, id menu)
{
	(void)self; (void)cmd; (void)menu;
	didClose++;
}

static void on_menu_item_selected(id self, SEL cmd, id sender)
{
	(void)self; (void)cmd;
	actions++;
	lastTag = SEND(long)(sender, S("tag"));
}

/* A Wayland client is not told where the compositor put its window, so the
 * place the application believes in may differ from the real one: a tiling
 * compositor puts the window at its own origin. The pointer goes to a known
 * place of the screen, and what the application reads there is the shift.
 * A pointer moved before the window is on the screen meets nothing, and the
 * application keeps reading its old place; so the pointer makes two motions,
 * and the shift is taken only when the reading has followed the second one. */
#define POINTER_LIMIT_MS 15000
#define POINTER_STEP_MS 500
#define POINTER_DX 10 /* thousandths of the screen */
#define POINTER_DY 20
static double shift_x, shift_y;

struct pointer_answer {
	Point before, first;
};

static Point pointer_seen(void)
{
	return SEND(Point)(C("NSEvent"), S("mouseLocation"));
}

static int near(double a, double b)
{
	return a - b < 1.0 && b - a < 1.0;
}

static int ready_first_motion(void *ctx)
{
	struct pointer_answer *a = ctx;
	Point p = pointer_seen();
	return p.x != a->before.x || p.y != a->before.y;
}

static int ready_second_motion(void *ctx)
{
	struct pointer_answer *a = ctx;
	Point p = pointer_seen();
	return near(a->first.x - p.x, screen_w * POINTER_DX / 1000.0) &&
	       near(p.y - a->first.y, screen_h * POINTER_DY / 1000.0);
}

static void describe_pointer(void *ctx, char *buf, size_t n)
{
	struct pointer_answer *a = ctx;
	Point p = pointer_seen();
	snprintf(buf, n, "pointer=%.0f,%.0f before=%.0f,%.0f first=%.0f,%.0f",
		 p.x, p.y, a->before.x, a->before.y, a->first.x, a->first.y);
}

static void find_pointer_shift(void)
{
	double start = probe_now();
	struct pointer_answer a = { pointer_seen(), { 0, 0 } };
	for (;;) {
		if ((probe_now() - start) * 1000.0 > POINTER_LIMIT_MS)
			die("the pointer over the window never reached the application");
		a.before = pointer_seen();
		move_pointer(500 + POINTER_DX, 500 + POINTER_DY);
		if (!probe_await("the first motion over the window", ready_first_motion,
				 describe_pointer, &a, POINTER_STEP_MS))
			continue;
		a.first = pointer_seen();
		move_pointer(500, 500);
		if (probe_await("the second motion over the window", ready_second_motion,
				describe_pointer, &a, POINTER_STEP_MS))
			break;
	}
	Point seen = pointer_seen();
	shift_x = screen_w / 2.0 - seen.x;
	shift_y = screen_h / 2.0 - (screen_h - seen.y);
	printf("POPUP-CELL pointer answered after %.0f ms, shift %.0f,%.0f\n",
	       (probe_now() - start) * 1000.0, shift_x, shift_y);
	fflush(stdout);
}

/* x, y: a point in the screen coordinates of the application, origin at the bottom left */
static void point_at(double x, double y)
{
	move_pointer((uint32_t)((x + shift_x) * 1000.0 / screen_w),
		     (uint32_t)((screen_h - y + shift_y) * 1000.0 / screen_h));
}

static Rect find_popup_window(void)
{
	Rect popup = { 0, 0, 0, 0 };
	id windows = SEND(id)(app, S("windows"));
	long n = SEND(long)(windows, S("count"));
	for (long i = 0; i < n; i++) {
		id w = SEND(id, long)(windows, S("objectAtIndex:"), i);
		id cls = SEND(id)(w, S("className"));
		const char *cn = SEND(const char *)(cls, S("UTF8String"));
		if (cn && strstr(cn, "PopUp")) {
			return rect_of(w, "frame");
		}
	}
	return popup;
}

static int rects_overlap_expanded(Rect a, Rect b, double pad)
{
	return a.x < b.x + b.w + pad && a.x + a.w > b.x - pad &&
	       a.y < b.y + b.h + pad && a.y + a.h > b.y - pad;
}

static pthread_t mainThread;
static void print_place(const char *what, unsigned long pc)
{
	Dl_info i;
	memset(&i, 0, sizeof i);
	dladdr((void *)pc, &i);
	printf("HANG %s %#lx %s %s+%#lx\n", what, pc, i.dli_fname ? strrchr(i.dli_fname, '/') : "?",
		i.dli_sname ? i.dli_sname : "?", i.dli_saddr ? pc - (unsigned long)i.dli_saddr : 0);
}

/* The watchdog says where the main thread stands: the frames of the interrupted code, not of this handler. */
static void on_hang(int sig, siginfo_t *info, void *context)
{
	(void)info;
	if (!pthread_equal(pthread_self(), mainThread)) {
		pthread_kill(mainThread, sig);
		return;
	}
	ucontext_t *uc = context;
	unsigned long rbp = uc->uc_mcontext->__ss.__rbp, low = uc->uc_mcontext->__ss.__rsp;
	print_place("at", uc->uc_mcontext->__ss.__rip);
	for (int n = 0; n < 40 && rbp >= low && rbp < low + (8UL << 20) && !(rbp & 7); n++) {
		unsigned long *frame = (unsigned long *)rbp;
		print_place("from", frame[1]);
		if (frame[0] <= rbp)
			break;
		rbp = frame[0];
	}
	printf("PROBE-FAIL popup-cell-probe: hung, open=%d close=%d actions=%d\n", willOpen, didClose, actions);
	fflush(stdout);
	_exit(1);
}

static void on_select_second_item(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	Rect popup = find_popup_window();
	if (popup.w <= 0.0) {
		snprintf(probeError, sizeof probeError,
			 "popup list window not found at open");
		SEND(void)(menuRef, S("cancelTrackingWithoutAnimation"));
		return;
	}
	Rect anchor = view_screen_rect(viewRef);
	aligned = rects_overlap_expanded(popup, anchor, POPUP_ITEM_H * 3.0);
	double lx = popup.w / 2.0;
	double ly = POPUP_BORDER + POPUP_ITEM_H * 1.5; /* second item, from top */
	point_at(popup.x + lx, popup.y + popup.h - ly);
	vbutton(1);
	vbutton(0);
}

static void on_press_escape(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	press_escape();
}

static void on_click_outside(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	Rect popup = find_popup_window();
	if (popup.w <= 0.0) {
		snprintf(probeError, sizeof probeError,
			 "popup list window not found for outside click");
		SEND(void)(menuRef, S("cancelTrackingWithoutAnimation"));
		return;
	}
	Rect probe = rect_of(probeWin, "frame");
	/* Point to the right of the list window, still inside the probe window. */
	double out_x = popup.x + popup.w + 60.0;
	double out_y = popup.y + popup.h / 2.0;
	if (!(out_x >= probe.x && out_x <= probe.x + probe.w &&
	      out_y >= probe.y && out_y <= probe.y + probe.h)) {
		snprintf(probeError, sizeof probeError,
			 "outside point does not fit the probe window");
		SEND(void)(menuRef, S("cancelTrackingWithoutAnimation"));
		return;
	}
	point_at(out_x, out_y);
	vbutton(1);
	vbutton(0);
}

static void on_cancel_tracking(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	SEND(void)(menuRef, S("cancelTrackingWithoutAnimation"));
}

static void on_press_down(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	press_key(KEY_DOWN);
}

static void on_press_return(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	press_key(KEY_RETURN);
}

static void on_short_click(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	vbutton(1);
	vbutton(0);
}

static void on_check_stayed_open(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	stayedOpen = (find_popup_window().w > 0.0);
	press_escape();
}

static void on_cancel_context_menu(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	SEND(void)(contextMenuRef, S("cancelTrackingWithoutAnimation"));
}

static void on_double_cancel(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	SEND(void)(menuRef, S("cancelTrackingWithoutAnimation"));
	SEND(void)(menuRef, S("cancelTrackingWithoutAnimation"));
}

static void on_check_stayed_open_cancel(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	stayedOpen = (find_popup_window().w > 0.0);
	SEND(void)(menuRef, S("cancelTrackingWithoutAnimation"));
}

static void on_point_second_item(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	Rect popup = find_popup_window();
	if (popup.w <= 0.0) {
		snprintf(probeError, sizeof probeError,
			 "popup list window not found for the pointer");
		return;
	}
	double lx = popup.w / 2.0;
	double ly = POPUP_BORDER + POPUP_ITEM_H * 1.5;
	point_at(popup.x + lx, popup.y + popup.h - ly);
}

static void on_point_outside_list(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd; (void)timer;
	Rect popup = find_popup_window();
	if (popup.w <= 0.0) {
		snprintf(probeError, sizeof probeError,
			 "popup list window not found for the pointer");
		return;
	}
	point_at(popup.x + popup.w + 60.0, popup.y + popup.h / 2.0);
}

static id make_menu(id delegate)
{
	id menu = SEND(id)(C("NSMenu"), S("alloc"));
	menu = SEND(id, id)(menu, S("initWithTitle:"), string(""));
	SEND(void, id)(menu, S("setDelegate:"), delegate);
	const char *titles[3] = { "one", "two", "three" };
	for (long i = 0; i < 3; i++) {
		id item = SEND(id)(C("NSMenuItem"), S("alloc"));
		item = SEND(id, id, SEL, id)(item,
			S("initWithTitle:action:keyEquivalent:"),
			string(titles[i]), S("menuItemSelected:"), string(""));
		SEND(void, id)(item, S("setTarget:"), delegate);
		SEND(void, long)(item, S("setTag:"), i);
		SEND(void, id)(menu, S("addItem:"), item);
	}
	return menu;
}

static void schedule_input(id delegate, const char *action, double delay, id trackingMode)
{
	id timer = SEND(id, double, id, SEL, id, signed char)(C("NSTimer"),
		S("scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:"),
		delay, delegate, S(action), (id)0, 0);
	id runLoop = SEND(id)(C("NSRunLoop"), S("currentRunLoop"));
	SEND(void, id, id)(runLoop, S("addTimer:forMode:"), timer, trackingMode);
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
	getClass = (id (*)(const char *))need(objc, "objc_getClass");
	selector = (SEL (*)(const char *))need(objc, "sel_registerName");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();
	id trackingMode = *(id *)need(appkit, "NSEventTrackingRunLoopMode");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");

	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	id delegate_class = allocate_class(C("NSObject"), "PopupProbeDelegate", 0);
	add_method(delegate_class, S("menuWillOpen:"), (void *)on_menu_will_open, "v24@0:8@16");
	add_method(delegate_class, S("menuDidClose:"), (void *)on_menu_did_close, "v24@0:8@16");
	add_method(delegate_class, S("menuItemSelected:"), (void *)on_menu_item_selected, "v24@0:8@16");
	add_method(delegate_class, S("selectSecondItem:"), (void *)on_select_second_item, "v24@0:8@16");
	add_method(delegate_class, S("pressEscape:"), (void *)on_press_escape, "v24@0:8@16");
	add_method(delegate_class, S("clickOutside:"), (void *)on_click_outside, "v24@0:8@16");
	add_method(delegate_class, S("cancelTracking:"), (void *)on_cancel_tracking, "v24@0:8@16");
	add_method(delegate_class, S("pressDown:"), (void *)on_press_down, "v24@0:8@16");
	add_method(delegate_class, S("pressReturn:"), (void *)on_press_return, "v24@0:8@16");
	add_method(delegate_class, S("shortClick:"), (void *)on_short_click, "v24@0:8@16");
	add_method(delegate_class, S("checkStayedOpen:"), (void *)on_check_stayed_open, "v24@0:8@16");
	add_method(delegate_class, S("cancelContextMenu:"), (void *)on_cancel_context_menu, "v24@0:8@16");
	add_method(delegate_class, S("doubleCancel:"), (void *)on_double_cancel, "v24@0:8@16");
	add_method(delegate_class, S("checkStayedOpenCancel:"), (void *)on_check_stayed_open_cancel, "v24@0:8@16");
	add_method(delegate_class, S("pointSecondItem:"), (void *)on_point_second_item, "v24@0:8@16");
	add_method(delegate_class, S("pointOutsideList:"), (void *)on_point_outside_list, "v24@0:8@16");
	register_class(delegate_class);
	mainThread = pthread_self();
	struct sigaction watch;
	memset(&watch, 0, sizeof watch);
	watch.sa_sigaction = on_hang;
	watch.sa_flags = SA_SIGINFO;
	sigaction(SIGALRM, &watch, 0);
	alarm(60);

	make_input_devices();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	Rect screen = rect_of(SEND(id)(C("NSScreen"), S("mainScreen")), "frame");
	if (screen.w >= 800 && screen.h >= 600) {
		screen_w = (long)screen.w;
		screen_h = (long)screen.h;
	}

	Rect content = { 100, 100, 400, 300 };
	id window = SEND(id)(C("NSWindow"), S("alloc"));
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(window,
		S("initWithContentRect:styleMask:backing:defer:"), content,
		(1UL | 2 | 4 | 8), 2, 0);
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
	SEND(void, id)(window, S("setTitle:"), string("popup-cell-probe"));
	SEND(void, id)(window, S("orderFront:"), (id)0);
	probeWin = window;
	id contentView = SEND(id)(window, S("contentView"));

	/* The view's frame carries its position in the content view; the argument
	 * Chrome passes is the view's bounds, whose origin is zero. Passing the
	 * positioned frame as the argument as well doubles the shift. */
	Rect viewFrame = { 20, 120, 120, 24 };
	Rect argBounds = { 0, 0, 120, 24 };
	id fakeView = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")),
		S("initWithFrame:"), viewFrame);
	SEND(void, id)(contentView, S("addSubview:"), fakeView);
	viewRef = fakeView;

	id delegate = SEND(id)(SEND(id)(C("PopupProbeDelegate"), S("alloc")), S("init"));
	id menu = make_menu(delegate);
	id cell = SEND(id)(C("NSPopUpButtonCell"), S("alloc"));
	cell = SEND(id, id, signed char)(cell, S("initTextCell:pullsDown:"), string(""), 0);
	SEND(void, id)(cell, S("setMenu:"), menu);
	SEND(void, long)(cell, S("selectItemAtIndex:"), -1);
	menuRef = menu;

	char detail[320];

	/* Case 1: mouse picks the second item; the item's own action fires once,
	 * the list opens over the anchor view, and open/close fire once. */
	find_pointer_shift();
	actions = 0; lastTag = -1; willOpen = 0; didClose = 0; aligned = 0;
	probeError[0] = 0;
	schedule_input(delegate, "selectSecondItem:", 0.7, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	long idx1 = SEND(long)(cell, S("indexOfSelectedItem"));
	snprintf(detail, sizeof detail,
		 "actions=%d tag=%ld index=%ld open=%d close=%d aligned=%d%s%s",
		 actions, lastTag, idx1, willOpen, didClose, aligned,
		 probeError[0] ? " err=" : "", probeError);
	result("mouse-select-second",
	       actions == 1 && lastTag == 1 && idx1 == 1 &&
	       willOpen == 1 && didClose == 1 && aligned && probeError[0] == 0, detail);

	/* Case 2: Esc sends no action and keeps the previous selection. */
	drain(0.2);
	actions = 0;
	schedule_input(delegate, "pressEscape:", 0.5, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	long idx2 = SEND(long)(cell, S("indexOfSelectedItem"));
	snprintf(detail, sizeof detail, "actions=%d index=%ld (was 1)", actions, idx2);
	result("escape-keeps-selection", actions == 0 && idx2 == 1, detail);

	/* Case 3: initial -1 opens with no item checked; cancel leaves it -1. */
	drain(0.2);
	SEND(void, long)(cell, S("selectItemAtIndex:"), -1);
	long before = SEND(long)(cell, S("indexOfSelectedItem"));
	actions = 0;
	schedule_input(delegate, "pressEscape:", 0.5, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	long idx3 = SEND(long)(cell, S("indexOfSelectedItem"));
	snprintf(detail, sizeof detail, "before=%ld after=%ld actions=%d", before, idx3, actions);
	result("initial-minus-one", before == -1 && idx3 == -1 && actions == 0, detail);

	/* Case 4: cancelTrackingWithoutAnimation from a timer ends the show. */
	drain(0.2);
	actions = 0; didClose = 0; willOpen = 0;
	schedule_input(delegate, "cancelTracking:", 0.6, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	snprintf(detail, sizeof detail, "returned=1 actions=%d open=%d close=%d",
		 actions, willOpen, didClose);
	result("timer-cancel-tracking", actions == 0 && willOpen == 1 && didClose == 1, detail);

	/* Case 5: a click outside the list dismisses it with no action and the
	 * previous cell selection unchanged. Point is to the right of the list,
	 * still inside the probe window. */
	drain(0.2);
	SEND(void, long)(cell, S("selectItemAtIndex:"), 1);
	actions = 0; lastTag = -1;
	probeError[0] = 0;
	schedule_input(delegate, "clickOutside:", 0.6, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	long idx5 = SEND(long)(cell, S("indexOfSelectedItem"));
	snprintf(detail, sizeof detail, "actions=%d tag=%ld index=%ld (was 1)%s%s",
		 actions, lastTag, idx5, probeError[0] ? " err=" : "", probeError);
	result("click-outside-cancels",
	       actions == 0 && lastTag == -1 && idx5 == 1 && probeError[0] == 0, detail);

	/* Case 6: Down then Enter with the pointer outside the list; periodic
	 * ticks between the two keys must not clear the keyboard selection. */
	drain(0.2);
	SEND(void, long)(cell, S("selectItemAtIndex:"), 0);
	actions = 0; lastTag = -1;
	move_pointer(10, 10);
	drain(0.2);
	schedule_input(delegate, "pressDown:", 0.5, trackingMode);
	schedule_input(delegate, "pressReturn:", 0.7, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	long idx6 = SEND(long)(cell, S("indexOfSelectedItem"));
	snprintf(detail, sizeof detail, "actions=%d tag=%ld index=%ld (want 1)",
		 actions, lastTag, idx6);
	result("arrow-key-select", actions == 1 && lastTag == 1 && idx6 == 1, detail);

	/* Case 7: a short release without movement leaves the list open; the
	 * pointer rests on the control before the list opens so the later motion
	 * does not look like a drag. */
	drain(0.2);
	actions = 0; stayedOpen = 0;
	{
		Rect anchor = view_screen_rect(fakeView);
		point_at(anchor.x + anchor.w / 2.0, anchor.y + anchor.h / 2.0);
		drain(0.3);
	}
	schedule_input(delegate, "shortClick:", 0.12, trackingMode);
	schedule_input(delegate, "checkStayedOpen:", 0.45, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	snprintf(detail, sizeof detail, "stayedOpen=%d actions=%d", stayedOpen, actions);
	result("short-click-stays-open", stayedOpen == 1 && actions == 0, detail);

	/* Case 8: cancelTracking from a timer during popUpContextMenu wakes the
	 * context-menu tracking loop, which has no periodic event in its mask. */
	drain(0.2);
	actions = 0;
	id ctxMenu = make_menu(delegate);
	contextMenuRef = ctxMenu;
	schedule_input(delegate, "cancelContextMenu:", 0.5, trackingMode);
	{
		Point loc = { 40, 40 };
		id ev = SEND(id, unsigned long, Point, unsigned long, id, long, double, double)(
			C("NSEvent"),
			S("mouseEventWithType:location:modifierFlags:window:clickCount:deltaX:deltaY:"),
			1 /*NSLeftMouseDown*/, loc, 0, window, 1, 0.0, 0.0);
		SEND(void, id, id, id)(C("NSMenu"),
			S("popUpContextMenu:withEvent:forView:"), ctxMenu, ev, fakeView);
	}
	contextMenuRef = (id)0;
	snprintf(detail, sizeof detail, "returned=1 actions=%d", actions);
	result("context-menu-timer-cancel", actions == 0, detail);

	/* Case 9: two cancels from one timer end the first show; none of them
	 * may close the second show that follows at once. */
	drain(0.2);
	actions = 0; didClose = 0; willOpen = 0; stayedOpen = 0; probeError[0] = 0;
	schedule_input(delegate, "doubleCancel:", 0.5, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	schedule_input(delegate, "checkStayedOpenCancel:", 0.3, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	drain(0.4);
	snprintf(detail, sizeof detail, "stayedOpen=%d actions=%d open=%d close=%d%s%s",
		 stayedOpen, actions, willOpen, didClose, probeError[0] ? " err=" : "", probeError);
	result("double-timer-cancel-stays-open",
	       stayedOpen == 1 && actions == 0 && willOpen == 2 && didClose == 2 && probeError[0] == 0, detail);

	/* Case 10: the pointer lights the second item and leaves the list, which
	 * leaves no item lit; Down then starts from the first item. */
	drain(0.2);
	SEND(void, long)(cell, S("selectItemAtIndex:"), 0);
	actions = 0; lastTag = -1; probeError[0] = 0;
	schedule_input(delegate, "pointSecondItem:", 0.4, trackingMode);
	schedule_input(delegate, "pointOutsideList:", 0.6, trackingMode);
	schedule_input(delegate, "pressDown:", 0.8, trackingMode);
	schedule_input(delegate, "pressReturn:", 1.1, trackingMode);
	SEND(void, Rect, id)(cell, S("attachPopUpWithFrame:inView:"), argBounds, fakeView);
	SEND(void, Rect, id)(cell, S("performClickWithFrame:inView:"), argBounds, fakeView);
	long idx10 = SEND(long)(cell, S("indexOfSelectedItem"));
	snprintf(detail, sizeof detail, "actions=%d tag=%ld index=%ld (want 0)%s%s",
		 actions, lastTag, idx10, probeError[0] ? " err=" : "", probeError);
	result("arrow-key-after-mouse",
	       actions == 1 && lastTag == 0 && idx10 == 0 && probeError[0] == 0, detail);

	SEND(void)(window, S("close"));

	if (failed)
		printf("PROBE-FAIL popup-cell-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK popup-cell-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
