/* toolbar-view-probe: the view of a toolbar, as an application that keeps views of its own in the title bar uses it.
 * -[NSToolbar init] makes a visible toolbar. -_toolbarView answers the view that draws it: a subview of the frame view
 * while a window shows the toolbar, in no view otherwise. A toolbar without items takes no row of its own: its view
 * lies in the title bar row, lets a press through, and an application may move it under the other views. A toolbar with
 * items takes a row, which the window gains and gives back with it; in full screen the row comes out of the content.
 * The way an application goes is the one walked: set the toolbar, enter the full screen, hide the toolbar, show it and
 * move its view, take it away, leave. The list of child windows stays as it was read while children come and go.
 * Items set as a whole, as the customization palette sets them, take the row too, and an item that an application
 * keeps after its toolbar is freed names no toolbar.
 * Needs a Wayland compositor with a full screen that floats windows titled "toolbar-view-floating": sway as the window
 * gate configures it. The only link dependency is libSystem; everything else is loaded at run time.
 * The cases named a guard below hold without this behaviour too: they keep it from doing harm.
 * Prints "TOOLBAR-VIEW <case> ok|FAIL (...)" and then "PROBE-OK toolbar-view: N cases" or
 * "PROBE-FAIL toolbar-view: F of N cases failed"; exit code 0 / 1. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define ALL (1UL | 2 | 4 | 8)
#define FULL_SIZE 0x8000UL
/* the accessory views: one below the title bar row, as high as BOTTOM, and one at the trailing end of it */
#define BOTTOM 30.0
#define TABS 40.0
#define BELOW (-1L)
#define ABOVE 1L

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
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
	printf("PROBE-FAIL toolbar-view: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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
	printf("TOOLBAR-VIEW %s %s (%.0fx%.0f at %.0f,%.0f)\n", name, ok ? "ok" : "FAIL", is.w, is.h, is.x, is.y);
	fflush(stdout);
	total++;
	failed += !ok;
}

static id content(void) { return SEND(id)(window, S("contentView")); }
static id frame_view(void) { return SEND(id)(content(), S("superview")); }
static Rect frame(void) { return rect_of(window, "frame"); }
static Rect room(void) { return rect_of(content(), "frame"); }
static id superview_of(id view) { return view ? SEND(id)(view, S("superview")) : 0; }
static int out_of_sight(id view) { return SEND(signed char)(view, S("isHiddenOrHasHiddenAncestor")); }
static int in_sight(id view) { return view && SEND(id)(view, S("window")) == window && !out_of_sight(view); }
static void set_style(unsigned long mask) { SEND(void, unsigned long)(window, S("setStyleMask:"), mask); }
static void set_visible(id toolbar, int shown) { SEND(void, signed char)(toolbar, S("setVisible:"), shown); }
static int is_visible(id toolbar) { return SEND(signed char)(toolbar, S("isVisible")); }
static unsigned long count_of(id array) { return array ? SEND(unsigned long)(array, S("count")) : 0; }

static void set_toolbar(id toolbar)
{
	SEND(void, id)(window, S("setToolbar:"), toolbar);
	pump(500, 0);
}

/* the view as an application gets it: by the private name, after asking for it */
static id view_of(id toolbar)
{
	if (!SEND(signed char, SEL)(toolbar, S("respondsToSelector:"), S("_toolbarView")))
		return 0;
	return SEND(id)(toolbar, S("_toolbarView"));
}

static id first_subview(void)
{
	id all = SEND(id)(frame_view(), S("subviews"));
	return count_of(all) ? SEND(id, unsigned long)(all, S("objectAtIndex:"), 0) : 0;
}

static void move(id view, long where)
{
	id holder = superview_of(view);
	if (holder)
		SEND(void, id, long, id)(holder, S("addSubview:positioned:relativeTo:"), view, where, 0);
}

static id hit(Rect r)
{
	Point middle = { r.x + r.w / 2, r.y + r.h / 2 };
	return SEND(id, Point)(frame_view(), S("hitTest:"), middle);
}

/* the content view has the size that the frame leaves for it */
static int content_fits(void)
{
	Rect left, is = room();
	((void (*)(Rect *, id, SEL, Rect))msg_stret)(&left, window, S("contentRectForFrameRect:"), frame());
	return is.w == left.w && is.h == left.h;
}

static id new_toolbar(void)
{
	return SEND(id)(SEND(id)(C("NSToolbar"), S("alloc")), S("init"));
}

static id new_view(double w, double h)
{
	Rect r = { 0, 0, w, h };
	return SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), r);
}

static id new_accessory(id view, long attribute)
{
	id made = SEND(id)(SEND(id)(C("NSTitlebarAccessoryViewController"), S("alloc")), S("init"));
	SEND(void, id)(made, S("setView:"), view);
	SEND(void, long)(made, S("setLayoutAttribute:"), attribute);
	return made;
}

static id open_window(unsigned long mask, double w, double h, const char *title)
{
	Rect rect = { 100, 100, w, h };
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), rect, mask, 2, 0);
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	if (title)
		SEND(void, id)(made, S("setTitle:"), SEND(id, const char *)(C("NSString"),
		    S("stringWithUTF8String:"), title));
	return made;
}

static void toggle(int *arrived)
{
	did_enter = did_exit = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, arrived);
	pump(500, 0);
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
	id space = *(id *)need(appkit, "NSToolbarSpaceItemIdentifier");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	SEND(id)(C("NSObject"), S("class"));
	id delegate_class = allocate_class(C("NSObject"), "ToolbarProbeDelegate", 0);
	add_method(delegate_class, S("windowDidEnterFullScreen:"), (void *)on_did_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowDidExitFullScreen:"), (void *)on_did_exit, "v24@0:8@16");
	register_class(delegate_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	id screen = SEND(id)(C("NSScreen"), S("mainScreen"));
	Rect whole_screen = rect_of(screen, "frame");

	window = open_window(ALL | FULL_SIZE, 400, 300, "toolbar-view-floating");
	id delegate = SEND(id)(SEND(id)(C("ToolbarProbeDelegate"), S("alloc")), S("init"));
	SEND(void, id)(window, S("setDelegate:"), delegate);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1500, 0);
	Rect outside = frame(), whole = room();

	id toolbar = new_toolbar();
	id view = view_of(toolbar);
	res("a-toolbar-made-with-init-is-visible", is_visible(toolbar), outside);
	res("it-has-a-view-under-the-private-name", view && SEND(signed char, id)(view, S("isKindOfClass:"), C("NSView")),
	    place_of(view));
	res("the-view-of-a-toolbar-without-a-window-is-in-no-view", view && !superview_of(view), place_of(view));

	set_toolbar(toolbar);
	SEND(void, long)(window, S("setToolbarStyle:"), 4);
	res("the-frame-view-holds-the-view-of-the-toolbar", view && superview_of(view) == frame_view(), place_of(view));
	/* guard */
	res("an-empty-toolbar-takes-no-room", frame().w == outside.w && frame().h == outside.h && room().h == whole.h &&
	    content_fits(), frame());

	id below = new_view(100, BOTTOM), tabs = new_view(300, TABS);
	id below_of = new_accessory(below, 4), tabs_of = new_accessory(tabs, 6);
	SEND(void, id)(window, S("addTitlebarAccessoryViewController:"), below_of);
	SEND(void, id)(window, S("addTitlebarAccessoryViewController:"), tabs_of);
	SEND(void, double)(below_of, S("setFullScreenMinHeight:"), BOTTOM);
	toggle(&did_enter);
	Rect full = room();
	/* guard */
	res("a-full-screen-fills-the-screen", did_enter == 1 && frame().w == whole_screen.w && frame().h == whole_screen.h,
	    frame());

	set_visible(toolbar, 0);
	res("a-hidden-toolbar-has-its-view-in-no-view", view && !superview_of(view) && !in_sight(tabs), place_of(view));
	set_visible(toolbar, 1);
	res("a-shown-toolbar-has-its-view-back", view && view_of(toolbar) == view && superview_of(view) == frame_view() &&
	    in_sight(tabs), place_of(view));
	Rect row = place_of(view);
	res("the-view-lies-in-the-title-bar-row", row.w == full.w && row.h == TABS && top(row) == top(place_of(content())),
	    row);
	move(view, BELOW);
	res("the-view-can-be-moved-under-the-others", view && first_subview() == view && superview_of(view) == frame_view() &&
	    in_sight(tabs) && in_sight(below), place_of(view));
	SEND(void, long)(toolbar, S("setDisplayMode:"), 2);
	res("it-stays-there-through-a-change-of-appearance", view && first_subview() == view, place_of(view));
	move(view, ABOVE);
	res("a-press-passes-through-an-empty-toolbar", view && superview_of(view) == frame_view() &&
	    hit(place_of(tabs)) == tabs, place_of(tabs));
	move(view, BELOW);

	/* an application takes the toolbar away while the window still fills the screen */
	set_toolbar(0);
	SEND(void, long)(window, S("setToolbarStyle:"), 0);
	res("a-toolbar-taken-away-takes-its-view-along", view && !superview_of(view) && !SEND(id)(window, S("toolbar")),
	    place_of(view));
	SEND(void)(below_of, S("removeFromParentViewController"));
	SEND(void)(tabs_of, S("removeFromParentViewController"));
	toggle(&did_exit);
	/* guard */
	res("leaving-gives-the-window-its-frame-back", did_exit == 1 && frame().w == outside.w && frame().h == outside.h &&
	    room().h == whole.h, frame());

	set_toolbar(toolbar);
	toggle(&did_enter);
	set_visible(toolbar, 0);
	set_visible(toolbar, 1);
	set_toolbar(0);
	toggle(&did_exit);
	/* guard */
	res("a-second-round-changes-nothing", did_exit == 1 && frame().w == outside.w && frame().h == outside.h &&
	    room().h == whole.h, frame());

	set_style(ALL);
	pump(500, 0);
	Rect bare = frame(), plain = room();
	id bar = new_toolbar(), held = view_of(bar);
	set_toolbar(bar);
	SEND(void, id, long)(bar, S("insertItemWithItemIdentifier:atIndex:"), space, 0);
	pump(500, 0);
	double high = rect_of(held, "frame").h;
	res("an-item-gives-the-toolbar-a-row-of-its-own", high > 0 && frame().h == bare.h + high && room().h == plain.h &&
	    content_fits() && superview_of(held) == frame_view(), place_of(held));
	id found = high > 0 ? hit(place_of(held)) : 0;
	res("a-press-finds-a-toolbar-with-items", found && SEND(signed char, id)(found, S("isDescendantOf:"), held),
	    place_of(held));
	set_visible(bar, 0);
	pump(500, 0);
	res("hiding-the-toolbar-frees-the-row", high > 0 && frame().h == bare.h && room().h == plain.h && content_fits() &&
	    !superview_of(held), frame());
	set_visible(bar, 1);
	pump(500, 0);
	res("showing-it-takes-the-row-again", high > 0 && frame().h == bare.h + high && room().h == plain.h &&
	    superview_of(held) == frame_view(), frame());
	id empty = new_toolbar(), spare = view_of(empty);
	set_toolbar(empty);
	res("an-empty-toolbar-in-its-place-frees-the-row", spare && frame().h == bare.h && content_fits() &&
	    !superview_of(held) && superview_of(spare) == frame_view(), frame());
	set_toolbar(bar);
	res("and-the-one-with-items-takes-it-again", high > 0 && frame().h == bare.h + high && !superview_of(spare) &&
	    superview_of(held) == frame_view(), frame());

	toggle(&did_enter);
	Rect shown = room();
	set_visible(bar, 0);
	Rect away = room();
	int kept = frame().w == whole_screen.w && frame().h == whole_screen.h;
	set_visible(bar, 1);
	res("a-row-in-full-screen-comes-out-of-the-content", did_enter == 1 && high > 0 && kept &&
	    away.h == shown.h + high && room().h == shown.h && frame().h == whole_screen.h, away);
	toggle(&did_exit);

	SEND(void, long)(bar, S("removeItemAtIndex:"), 0);
	pump(500, 0);
	res("removing-the-last-item-frees-the-row", high > 0 && did_exit == 1 && frame().h == bare.h && content_fits(),
	    frame());
	set_toolbar(0);

	id loose = new_toolbar(), free_view = view_of(loose);
	set_visible(loose, 0);
	int off = !is_visible(loose);
	set_visible(loose, 1);
	SEND(void, id, long)(loose, S("insertItemWithItemIdentifier:atIndex:"), space, 0);
	SEND(void, long)(loose, S("removeItemAtIndex:"), 0);
	res("a-toolbar-without-a-window-can-be-shown-and-hidden", off && is_visible(loose) && free_view &&
	    !superview_of(free_view), place_of(free_view));

	/* what the customization palette does with a set of items dropped onto the toolbar */
	id chosen = new_toolbar();
	set_toolbar(chosen);
	SEND(void, id)(chosen, S("_setItemsWithIdentifiersFromArray:"),
	    SEND(id, id)(C("NSArray"), S("arrayWithObject:"), space));
	pump(500, 0);
	double taken = rect_of(view_of(chosen), "frame").h;
	res("a-set-of-items-takes-the-row-too", taken > 0 && frame().h == bare.h + taken && content_fits(), frame());
	set_toolbar(0);

	id gone = new_toolbar();
	SEND(void, id, long)(gone, S("insertItemWithItemIdentifier:atIndex:"), space, 0);
	id item = SEND(id, unsigned long)(SEND(id)(gone, S("items")), S("objectAtIndex:"), 0);
	SEND(id)(item, S("retain"));
	SEND(void)(gone, S("release"));
	res("an-item-that-outlives-its-toolbar-names-none", item && !SEND(id)(item, S("toolbar")), frame());
	SEND(void)(item, S("release"));

	id first = open_window(0, 100, 50, 0), second = open_window(0, 100, 50, 0);
	SEND(void, id, long)(window, S("addChildWindow:ordered:"), first, ABOVE);
	SEND(void, id, long)(window, S("addChildWindow:ordered:"), second, ABOVE);
	id list = SEND(id)(window, S("childWindows"));
	unsigned long before = count_of(list);
	SEND(void, id)(window, S("removeChildWindow:"), first);
	res("the-list-of-child-windows-does-not-change-under-its-reader", before == 2 && count_of(list) == 2 &&
	    count_of(SEND(id)(window, S("childWindows"))) == 1, frame());
	SEND(void, id)(window, S("removeChildWindow:"), second);
	SEND(void)(first, S("close"));
	SEND(void)(second, S("close"));

	int asked = SEND(signed char, SEL)(screen, S("respondsToSelector:"), S("safeAreaInsets"));
	Rect insets = asked ? rect_of(screen, "safeAreaInsets") : (Rect){ 1, 1, 1, 1 };
	res("no-part-of-the-screen-is-covered", asked && !insets.x && !insets.y && !insets.w && !insets.h, whole_screen);

	SEND(void)(window, S("close"));
	pump(300, 0);
	if (failed)
		printf("PROBE-FAIL toolbar-view: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK toolbar-view: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
