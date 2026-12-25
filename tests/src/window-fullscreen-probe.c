/* window-fullscreen-probe: what an application asks of the title bar on the way into the full screen and out of it.
 * A titled window has its three buttons, views of the class _NSThemeWidget in the frame view, hidden while the window
 * system draws the title bar and shown in full screen on the title bar row. The views of its title bar accessory view
 * controllers are in the window: below the title bar row across the whole width, or at an end of the row. A content
 * view of full size lies under them, any other is shortened by them; a visible toolbar keeps the row in full screen.
 * A view tied to its superview by layout anchors has its size, also when the constraints are activated through the
 * class that Foundation exports, which is where applications import it from. -zoom: does nothing in full screen.
 * The full screen bit of the style mask is AppKit's. An application that changes another bit while it hears of the
 * start of a change, and opens a child window there, ends neither a full screen of the compositor's nor one of its own,
 * nor the taking back of a change nobody answered; a mask alone neither begins a full screen nor ends one.
 * Needs a Wayland compositor with a full screen, the virtual input of virtual-input.h and Super+f for the full screen:
 * sway as the window gate configures it. The only link dependency is libSystem; everything else is loaded at run time.
 * The cases named a guard below hold without this behaviour too: they keep it from doing harm.
 * Prints "WINDOW-FULLSCREEN <case> ok|FAIL (...)" and then "PROBE-OK window-fullscreen: N cases" or
 * "PROBE-FAIL window-fullscreen: F of N cases failed"; exit code 0 / 1. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define TITLED 1UL
#define ALL (1UL | 2 | 4 | 8)
#define FULL_SCREEN 0x4000UL
#define FULL_SIZE 0x8000UL
/* the accessory views: one below the row, as high as BOTTOM, and one at the trailing end of it */
#define BOTTOM 30.0
#define TABS 40.0

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { double x, y, w, h; } Rect;

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, run_mode, window;
static int failed, total;
static int did_enter, did_exit;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-fullscreen: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

/* where a view is in its window */
static Rect place_of(id view)
{
	Rect rect = { 0, 0, 0, 0 };
	if (view)
		((void (*)(Rect *, id, SEL, Rect, id))msg_stret)(&rect, view, S("convertRect:toView:"),
		    rect_of(view, "bounds"), 0);
	return rect;
}

static double top(Rect r) { return r.y + r.h; }
static double end(Rect r) { return r.x + r.w; }
static int same(Rect a, Rect b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

static void on_did_enter(id self, SEL cmd, id note) { did_enter++; }
static void on_did_exit(id self, SEL cmd, id note) { did_exit++; }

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

static void res(const char *name, int ok, Rect is)
{
	printf("WINDOW-FULLSCREEN %s %s (%.0fx%.0f at %.0f,%.0f)\n", name, ok ? "ok" : "FAIL", is.w, is.h, is.x, is.y);
	fflush(stdout);
	total++;
	failed += !ok;
}

static id content(void) { return SEND(id)(window, S("contentView")); }
static id frame_view(void) { return SEND(id)(content(), S("superview")); }
static id button(int kind) { return SEND(id, long)(window, S("standardWindowButton:"), kind); }
static int hidden(id view) { return SEND(signed char)(view, S("isHidden")); }
static int out_of_sight(id view) { return SEND(signed char)(view, S("isHiddenOrHasHiddenAncestor")); }
static unsigned long style(void) { return SEND(unsigned long)(window, S("styleMask")); }
static void set_style(unsigned long mask) { SEND(void, unsigned long)(window, S("setStyleMask:"), mask); }
static double layout_height(void) { return rect_of(window, "contentLayoutRect").h; }

/* all three buttons exist and each is shown, or each is hidden */
static int buttons_are(int shown)
{
	for (int i = 0; i < 3; i++) {
		id b = button(i);
		if (!b || (shown ? out_of_sight(b) : !hidden(b)))
			return 0;
	}
	return 1;
}

static id hit(Rect r)
{
	Point middle = { r.x + r.w / 2, r.y + r.h / 2 };
	return SEND(id, Point)(frame_view(), S("hitTest:"), middle);
}

/* all of a view can be seen */
static int in_sight(id view)
{
	return view && SEND(id)(view, S("window")) == window && !out_of_sight(view) &&
	    rect_of(view, "visibleRect").h == rect_of(view, "frame").h;
}

/* the content view has the size that the frame leaves for it */
static int content_fits(void)
{
	Rect frame = rect_of(window, "frame"), room, is = rect_of(content(), "frame");
	((void (*)(Rect *, id, SEL, Rect))msg_stret)(&room, window, S("contentRectForFrameRect:"), frame);
	return is.w == room.w && is.h == room.h;
}

static unsigned long count_of(id array) { return array ? SEND(unsigned long)(array, S("count")) : 0; }

static unsigned long active_of(id constraints)
{
	unsigned long active = 0;
	for (unsigned long i = 0; i < count_of(constraints); i++)
		active += SEND(signed char)(SEND(id, unsigned long)(constraints, S("objectAtIndex:"), i), S("isActive")) != 0;
	return active;
}

static int listed(id controller)
{
	id all = SEND(id)(window, S("titlebarAccessoryViewControllers"));
	return all && SEND(signed char, id)(all, S("containsObject:"), controller);
}

static id new_view(double w, double h)
{
	Rect frame = { 0, 0, w, h };
	return SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), frame);
}

static id new_accessory(id view, long attribute)
{
	id made = SEND(id)(SEND(id)(C("NSTitlebarAccessoryViewController"), S("alloc")), S("init"));
	SEND(void, id)(made, S("setView:"), view);
	SEND(void, long)(made, S("setLayoutAttribute:"), attribute);
	return made;
}

static id open_window(unsigned long mask, double w, double h)
{
	Rect rect = { 100, 100, w, h };
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), rect, mask, 2, 0);
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	return made;
}

/* what the delegate does in the two notifications of the start, when asked to: the mask of a content view of full size
 * or not, and a child window, as applications with title bar views of their own do */
static int meddle, child_count;
static id children[4];

static void on_will_change(id self, SEL cmd, id note)
{
	if (!meddle)
		return;
	set_style(cmd == S("windowWillEnterFullScreen:") ? style() | FULL_SIZE : style() & ~FULL_SIZE);
	id child = open_window(0, 100, 50);
	SEND(void, id, long)(window, S("addChildWindow:ordered:"), child, 1);
	children[child_count++ & 3] = child;
}

static void close_children(void)
{
	while (child_count > 0) {
		id child = children[--child_count & 3];
		SEND(void, id)(window, S("removeChildWindow:"), child);
		SEND(void)(child, S("close"));
	}
	pump(500, 0);
}

/* in place of -[WaylandWindow _askForFullScreen]: counts what the window asks the compositor for, and keeps the request
 * to itself when told to */
static void (*ask)(id, SEL);
static id watched;
static long asked_at;
static int asks, swallow;

static void count_asks(id self, SEL cmd)
{
	if (self == watched) {
		asks++;
		if (swallow) {
			*((signed char *)self + asked_at) = 1;
			return;
		}
	}
	ask(self, cmd);
}

static int masked(unsigned long bits) { return (style() & (FULL_SCREEN | FULL_SIZE)) == bits; }

static int sized(Rect like)
{
	Rect is = rect_of(window, "frame");
	return is.w == like.w && is.h == like.h;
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
	signed char (*class_responds)(id, SEL) = need(objc, "class_respondsToSelector");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	SEND(id)(C("NSObject"), S("class"));
	id delegate_class = allocate_class(C("NSObject"), "FullScreenProbeDelegate", 0);
	add_method(delegate_class, S("windowDidEnterFullScreen:"), (void *)on_did_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowDidExitFullScreen:"), (void *)on_did_exit, "v24@0:8@16");
	add_method(delegate_class, S("windowWillEnterFullScreen:"), (void *)on_will_change, "v24@0:8@16");
	add_method(delegate_class, S("windowWillExitFullScreen:"), (void *)on_will_change, "v24@0:8@16");
	register_class(delegate_class);

	make_input_devices();
	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	Rect screen = rect_of(SEND(id)(C("NSScreen"), S("mainScreen")), "frame");

	window = open_window(0, 200, 100);
	/* guard */
	res("a-window-without-a-title-bar-has-no-buttons", !button(0) && !button(1) && !button(2), rect_of(window, "frame"));
	SEND(void)(window, S("close"));

	window = open_window(TITLED, 400, 300);
	res("buttons-of-a-bare-title-bar-are-disabled", button(0) && button(1) && button(2) &&
	    !SEND(signed char)(button(0), S("isEnabled")) && !SEND(signed char)(button(1), S("isEnabled")) &&
	    !SEND(signed char)(button(2), S("isEnabled")), place_of(button(0)));
	set_style(ALL);
	res("buttons-follow-the-style-mask", button(0) && SEND(signed char)(button(0), S("isEnabled")) &&
	    SEND(signed char)(button(1), S("isEnabled")) && SEND(signed char)(button(2), S("isEnabled")),
	    place_of(button(0)));

	id delegate = SEND(id)(SEND(id)(C("FullScreenProbeDelegate"), S("alloc")), S("init"));
	SEND(void, id)(window, S("setDelegate:"), delegate);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1500, 0);
	Rect outside = rect_of(window, "frame");
	Rect whole = rect_of(content(), "frame");

	res("a-titled-window-has-three-buttons", button(0) && button(1) && button(2) && button(0) != button(1) &&
	    button(1) != button(2) && button(0) != button(2) && button(0) == button(0), outside);
	int widgets = 1, wired = 1;
	const char *actions[] = { "performClose:", "performMiniaturize:", "performZoom:" };
	for (int i = 0; i < 3; i++) {
		id b = button(i);
		widgets = widgets && b && SEND(signed char, id)(b, S("isKindOfClass:"), C("_NSThemeWidget")) &&
		    SEND(signed char, id)(b, S("isKindOfClass:"), C("NSButton")) &&
		    SEND(id)(b, S("superview")) == frame_view();
		wired = wired && b && SEND(id)(b, S("target")) == window && SEND(SEL)(b, S("action")) == S(actions[i]);
	}
	res("buttons-are-theme-widgets-of-the-frame-view", widgets, place_of(button(0)));
	res("buttons-act-on-the-window", wired, place_of(button(2)));
	res("no-buttons-of-its-own-outside-the-full-screen", buttons_are(0), place_of(button(0)));
	id made = SEND(id, long, unsigned long)(C("NSWindow"), S("standardWindowButton:forStyleMask:"), 0, ALL);
	res("a-button-can-be-had-for-a-style-mask", made &&
	    !SEND(id, long, unsigned long)(C("NSWindow"), S("standardWindowButton:forStyleMask:"), 0, 0), place_of(made));

	/* a key that types no character, as some keys are */
	id nothing = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "");
	Point origin = { 0, 0 };
	id key = SEND(id, unsigned long, Point, unsigned long, double, long, id, id, id, signed char, unsigned short)(
	    C("NSEvent"), S("keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:characters:"
	    "charactersIgnoringModifiers:isARepeat:keyCode:"), 10, origin, 0, 0, SEND(long)(window, S("windowNumber")),
	    0, nothing, nothing, 0, 0);
	res("a-key-without-a-character-presses-no-button", key && button(1) &&
	    !SEND(signed char, id)(button(1), S("performKeyEquivalent:"), key), place_of(button(1)));

	SEND(void, signed char)(button(2), S("setEnabled:"), 0);
	set_style(ALL | FULL_SIZE);
	res("a-button-the-application-disabled-stays-so", button(2) && !SEND(signed char)(button(2), S("isEnabled")),
	    place_of(button(2)));
	SEND(void, signed char)(button(2), S("setEnabled:"), 1);
	set_style(ALL);

	/* a toolbar without items, as applications set up only to keep the title bar row in full screen */
	id toolbar = SEND(id)(SEND(id)(C("NSToolbar"), S("alloc")), S("init"));
	SEND(void, id)(window, S("setToolbar:"), toolbar);
	SEND(void, signed char)(toolbar, S("setVisible:"), 1);
	SEND(void, long)(window, S("setToolbarStyle:"), 4);
	SEND(void, long)(window, S("setTitleVisibility:"), 1);
	SEND(void, signed char)(window, S("setTitlebarAppearsTransparent:"), 1);
	SEND(void, long)(window, S("setTitlebarSeparatorStyle:"), 1);
	res("what-is-said-about-the-title-bar-is-kept", SEND(long)(window, S("toolbarStyle")) == 4 &&
	    SEND(long)(window, S("titleVisibility")) == 1 && SEND(signed char)(window, S("titlebarAppearsTransparent")) &&
	    SEND(long)(window, S("titlebarSeparatorStyle")) == 1, outside);

	id below = new_view(100, BOTTOM), tabs = new_view(300, TABS);
	id below_of = new_accessory(below, 4), tabs_of = new_accessory(tabs, 6);
	SEND(void, id)(window, S("addTitlebarAccessoryViewController:"), below_of);
	SEND(void, id)(window, S("addTitlebarAccessoryViewController:"), tabs_of);
	res("the-window-has-its-accessory-controllers",
	    count_of(SEND(id)(window, S("titlebarAccessoryViewControllers"))) == 2 && listed(below_of) && listed(tabs_of),
	    outside);
	res("their-views-can-be-seen", in_sight(below) && in_sight(tabs), place_of(below));
	Rect room = rect_of(content(), "frame");
	res("the-content-view-gives-them-room", room.h == whole.h - BOTTOM - TABS && same(rect_of(window, "frame"), outside) &&
	    content_fits(), room);
	Rect lower = place_of(below), upper = place_of(tabs);
	res("the-bottom-view-spans-the-window-above-the-content", lower.y == top(place_of(content())) && lower.h == BOTTOM &&
	    lower.x == room.x && lower.w == room.w, lower);
	res("the-trailing-view-ends-the-row-above-it", upper.y == top(lower) && upper.h == TABS && upper.w == 300 &&
	    end(upper) == room.x + room.w, upper);
	res("a-click-finds-an-accessory-view", hit(lower) == below && hit(upper) == tabs, lower);

	set_style(ALL | FULL_SIZE);
	res("a-content-view-of-full-size-lies-under-them", rect_of(content(), "frame").h == whole.h &&
	    layout_height() == whole.h - BOTTOM - TABS, rect_of(window, "contentLayoutRect"));
	res("they-stay-above-it", in_sight(below) && hit(place_of(below)) == below && hit(place_of(tabs)) == tabs,
	    place_of(below));

	SEND(void, double)(below_of, S("setFullScreenMinHeight:"), BOTTOM);
	did_enter = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_enter);
	pump(500, 0);
	Rect full = rect_of(content(), "frame");
	/* guard */
	res("a-full-screen-fills-the-screen", did_enter == 1 && rect_of(window, "frame").w == screen.w &&
	    rect_of(window, "frame").h == screen.h, rect_of(window, "frame"));
	lower = place_of(below);
	upper = place_of(tabs);
	res("the-views-follow-the-width-of-the-screen", in_sight(below) && in_sight(tabs) && lower.w == full.w &&
	    end(upper) == full.x + full.w && upper.y == top(lower), lower);
	Size wide = { full.w, TABS };
	SEND(void, Size)(tabs, S("setFrameSize:"), wide);
	upper = place_of(tabs);
	res("a-view-as-wide-as-the-window-fills-the-row", upper.x == full.x && upper.w == full.w && in_sight(tabs), upper);

	/* the frame of a window in full screen is the screen's */
	Rect filled = rect_of(window, "frame");
	SEND(void, id)(window, S("zoom:"), 0);
	pump(800, 0);
	res("zoom-does-nothing-in-full-screen", same(rect_of(window, "frame"), filled) && (style() & FULL_SCREEN),
	    rect_of(window, "frame"));

	/* what an application does with each button before it shows the title bar row */
	for (int i = 0; i < 3; i++)
		SEND(void, double)(button(i), S("setAlphaValue:"), 1.0);
	res("the-buttons-show-in-full-screen", buttons_are(1) && SEND(id)(button(0), S("superview")) == frame_view(),
	    place_of(button(0)));
	Rect close = place_of(button(0)), mini = place_of(button(1)), zoom = place_of(button(2));
	/* applications leave 66 points for them */
	res("and-fit-where-applications-leave-room", close.w > 0 && close.x >= full.x && end(close) <= mini.x &&
	    end(mini) <= zoom.x && end(zoom) <= full.x + 66 && close.y >= upper.y && top(close) <= top(upper), zoom);
	res("a-click-finds-a-button-over-the-row", button(0) && hit(close) == button(0) && hit(zoom) == button(2), close);
	res("the-green-one-is-the-way-out", button(2) && SEND(SEL)(button(2), S("action")) == S("toggleFullScreen:") &&
	    SEND(signed char)(button(2), S("isEnabled")), zoom);
	SEND(void, double)(button(0), S("setAlphaValue:"), 0.0);
	int gone = button(0) && out_of_sight(button(0));
	SEND(void, double)(button(0), S("setAlphaValue:"), 1.0);
	res("a-button-without-alpha-is-not-there", gone && !out_of_sight(button(0)), close);

	SEND(void, signed char)(button(0), S("setHidden:"), 1);
	SEND(void, signed char)(toolbar, S("setVisible:"), 0);
	res("an-invisible-toolbar-takes-the-row-away", layout_height() == full.h - BOTTOM && out_of_sight(tabs) &&
	    in_sight(below) && buttons_are(0), rect_of(window, "contentLayoutRect"));
	SEND(void, signed char)(toolbar, S("setVisible:"), 1);
	res("and-a-visible-one-brings-it-back", layout_height() == full.h - BOTTOM - TABS && in_sight(tabs) &&
	    button(1) && !out_of_sight(button(1)), rect_of(window, "contentLayoutRect"));
	res("a-button-the-application-hid-stays-hidden", button(0) && hidden(button(0)), close);
	SEND(void, signed char)(button(0), S("setHidden:"), 0);

	/* a view that is to fill the accessory view, with the mask such views have */
	id filler = new_view(1, 1);
	SEND(void, unsigned long)(filler, S("setAutoresizingMask:"), 2 | 16);
	SEND(void, id)(below, S("addSubview:"), filler);
	SEND(void, signed char)(filler, S("setTranslatesAutoresizingMaskIntoConstraints:"), 0);
	const char *anchors[] = { "heightAnchor", "widthAnchor", "centerXAnchor", "centerYAnchor" };
	for (int i = 0; i < 4; i++) {
		id mine = SEND(id)(filler, S(anchors[i])), theirs = SEND(id)(below, S(anchors[i]));
		id constraint = SEND(id, id)(mine, S("constraintEqualToAnchor:"), theirs);
		SEND(void, signed char)(constraint, S("setActive:"), 1);
	}
	res("a-view-tied-to-its-superview-fills-it", same(rect_of(filler, "frame"), rect_of(below, "bounds")),
	    rect_of(filler, "frame"));
	Size higher = { full.w, 50 };
	SEND(void, Size)(below, S("setFrameSize:"), higher);
	res("and-follows-its-size", rect_of(below, "bounds").h == 50 &&
	    same(rect_of(filler, "frame"), rect_of(below, "bounds")), rect_of(filler, "frame"));

	/* the class as an application binds it, by its symbol in Foundation */
	id constraint_class = (id)need(foundation, "OBJC_CLASS_$_NSLayoutConstraint");
	id second = new_view(1, 1);
	SEND(void, id)(below, S("addSubview:"), second);
	id list = SEND(id)(C("NSMutableArray"), S("array"));
	int of_that_class = 1;
	for (int i = 0; i < 4; i++) {
		id mine = SEND(id)(second, S(anchors[i])), theirs = SEND(id)(below, S(anchors[i]));
		id constraint = SEND(id, id)(mine, S("constraintEqualToAnchor:"), theirs);
		of_that_class = of_that_class && constraint &&
		    SEND(signed char, id)(constraint, S("isKindOfClass:"), constraint_class);
		if (constraint)
			SEND(void, id)(list, S("addObject:"), constraint);
	}
	SEND(void, id)(constraint_class, S("activateConstraints:"), list);
	res("the-class-of-foundation-activates-constraints", of_that_class && active_of(list) == 4 &&
	    same(rect_of(second, "frame"), rect_of(below, "bounds")), rect_of(second, "frame"));
	SEND(void, id)(constraint_class, S("deactivateConstraints:"), list);
	Size taller = { full.w, 60 };
	SEND(void, Size)(below, S("setFrameSize:"), taller);
	res("and-deactivates-them", count_of(list) == 4 && active_of(list) == 0 && rect_of(second, "frame").h == 50,
	    rect_of(second, "frame"));
	SEND(void, Size)(below, S("setFrameSize:"), higher);
	SEND(void)(second, S("removeFromSuperview"));

	res("the-least-height-is-what-shows-in-full-screen", rect_of(below, "visibleRect").h == BOTTOM &&
	    layout_height() == full.h - BOTTOM - TABS, rect_of(below, "visibleRect"));
	SEND(void, double)(below_of, S("setRevealAmount:"), 0.5);
	int half = rect_of(below, "visibleRect").h == 40 && layout_height() == full.h - 40 - TABS;
	SEND(void, double)(below_of, S("setRevealAmount:"), 1.0);
	res("revealing-shows-the-rest", half && rect_of(below, "visibleRect").h == 50 &&
	    layout_height() == full.h - 50 - TABS, rect_of(below, "visibleRect"));
	SEND(void, double)(below_of, S("setRevealAmount:"), 0.0);
	SEND(void, double)(below_of, S("setFullScreenMinHeight:"), 0.0);
	res("nothing-of-it-shows-with-a-least-height-of-zero", out_of_sight(below) && layout_height() == full.h - TABS,
	    rect_of(window, "contentLayoutRect"));
	SEND(void, double)(below_of, S("setFullScreenMinHeight:"), 50.0);
	SEND(void, signed char)(below_of, S("setHidden:"), 1);
	int freed = out_of_sight(below) && layout_height() == full.h - TABS;
	SEND(void, signed char)(below_of, S("setHidden:"), 0);
	res("a-hidden-accessory-gives-its-room-up", freed && in_sight(below) && layout_height() == full.h - 50 - TABS,
	    rect_of(window, "contentLayoutRect"));

	SEND(void)(tabs_of, S("removeFromParentViewController"));
	res("a-removed-accessory-leaves-the-window", !listed(tabs_of) && listed(below_of) && !SEND(id)(tabs, S("window")) &&
	    layout_height() == full.h - 50 && buttons_are(0), rect_of(window, "contentLayoutRect"));
	SEND(void, id)(window, S("addTitlebarAccessoryViewController:"), tabs_of);
	res("and-comes-back", listed(tabs_of) && in_sight(tabs) && buttons_are(1), place_of(tabs));

	set_style(style() & ~FULL_SIZE);
	res("a-content-view-not-of-full-size-is-shortened", rect_of(content(), "frame").h == full.h - 50 - TABS &&
	    content_fits() && in_sight(below), rect_of(content(), "frame"));
	set_style(style() | FULL_SIZE);

	did_exit = 0;
	SEND(void, id)(button(2), S("performClick:"), 0);
	pump(3000, &did_exit);
	pump(500, 0);
	res("the-green-button-leaves-the-full-screen", did_exit == 1 && !(style() & FULL_SCREEN) &&
	    rect_of(window, "frame").w == outside.w && rect_of(window, "frame").h == outside.h, rect_of(window, "frame"));
	res("and-the-buttons-go-with-it", buttons_are(0) && in_sight(below) && in_sight(tabs), place_of(button(0)));

	SEND(void)(below_of, S("removeFromParentViewController"));
	SEND(void)(tabs_of, S("removeFromParentViewController"));
	set_style(ALL);
	/* guard */
	res("without-accessories-the-content-view-is-whole-again", same(rect_of(content(), "frame"), whole),
	    rect_of(content(), "frame"));

	void *(*variable_of)(id, const char *) = need(objc, "class_getInstanceVariable");
	long (*offset_of)(void *) = need(objc, "ivar_getOffset");
	void *(*replace_method)(id, SEL, void *, const char *) = need(objc, "class_replaceMethod");
	id backend = C("WaylandWindow");
	void *asked_variable = variable_of(backend, "_fullScreenAsked");
	watched = SEND(id)(window, S("platformWindow"));
	if (asked_variable) {
		asked_at = offset_of(asked_variable);
		ask = (void (*)(id, SEL))replace_method(backend, S("_askForFullScreen"), (void *)count_asks, "v16@0:8");
	}
	if (!ask)
		die("the backend has no full screen request");
	Rect tiled = rect_of(window, "frame");

	/* the compositor begins: the request counted by the next cases would be one against it */
	meddle = 1;
	move_pointer(500, 500);
	pump(500, 0);
	did_enter = did_exit = asks = 0;
	press_super_f();
	pump(3000, &did_enter);
	pump(800, 0);
	res("a-mask-changed-on-the-way-in-leaves-the-compositor-s-full-screen", did_enter == 1 && !did_exit && !asks &&
	    masked(FULL_SCREEN | FULL_SIZE) && sized(screen), rect_of(window, "frame"));
	close_children();
	set_style(style() & ~FULL_SCREEN);
	pump(800, 0);
	res("a-mask-without-the-bit-does-not-end-it", !did_exit && !asks && (style() & FULL_SCREEN) && sized(screen),
	    rect_of(window, "frame"));
	did_enter = did_exit = 0;
	press_super_f();
	pump(3000, &did_exit);
	pump(500, 0);
	close_children();
	res("and-on-the-way-out-it-does-not-come-back", did_exit == 1 && !did_enter && !asks && masked(0) && sized(tiled),
	    rect_of(window, "frame"));
	set_style(style() | FULL_SCREEN);
	pump(800, 0);
	res("nor-does-a-mask-with-the-bit-begin-one", !asks && masked(0) && sized(tiled), rect_of(window, "frame"));

	/* the application begins */
	did_enter = did_exit = asks = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_enter);
	pump(800, 0);
	/* guard */
	res("a-mask-changed-on-the-way-in-leaves-the-application-s-full-screen", did_enter == 1 && !did_exit && asks == 1 &&
	    masked(FULL_SCREEN | FULL_SIZE) && sized(screen), rect_of(window, "frame"));
	close_children();
	did_enter = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_exit);
	pump(500, 0);
	close_children();
	/* guard */
	res("and-is-left-with-one-request", did_exit == 1 && !did_enter && asks == 2 && masked(0) && sized(tiled),
	    rect_of(window, "frame"));

	/* one the compositor never answers is taken back after a while */
	swallow = 1;
	did_enter = did_exit = asks = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_exit);
	pump(500, 0);
	swallow = 0;
	close_children();
	res("taking-an-unanswered-change-back-asks-nothing", did_enter == 1 && did_exit == 1 && asks == 1 && masked(0) &&
	    sized(tiled), rect_of(window, "frame"));
	meddle = 0;
	replace_method(backend, S("_askForFullScreen"), (void *)ask, "v16@0:8");

	id popover = C("_NSPopoverWindow");
	res("popover-windows-have-a-class-of-their-own", popover &&
	    SEND(signed char, id)(popover, S("isSubclassOfClass:"), C("NSWindow")) &&
	    !SEND(signed char, id)(window, S("isKindOfClass:"), popover), outside);
	id menu = SEND(id)(SEND(id)(C("NSMenu"), S("alloc")), S("init"));
	res("the-menu-bar-of-the-screen-has-no-height", class_responds(C("NSMenu"), S("menuBarHeight")) &&
	    SEND(double)(menu, S("menuBarHeight")) == 0, screen);

	SEND(void)(window, S("close"));
	pump(300, 0);
	if (failed)
		printf("PROBE-FAIL window-fullscreen: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-fullscreen: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
