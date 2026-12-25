/* main-menu-strip-probe: the menu strip of a window draws its items, follows edits to the menu, and gives its place
 * to the content in full screen. The strip's pixels are compared with the strip of an empty menu, not merely with a
 * uniform colour, so text proves that -drawRect: ran with the item titles. A main menu set after the window, an
 * added, removed, renamed or hidden item, and an item whose label lives in its submenu's title all redraw the strip.
 * Hidden items take no space in hit testing or overflow, and setting an unchanged title or hidden flag posts no item
 * change notification. With NSWindowStyleMaskFullScreen the strip is hidden and outside the content, the content fills the frame the
 * compositor imposed, modal hiding still works and the main menu's key equivalents still fire; leaving full screen
 * restores the strip, the text and the previous sizes. Repeated entries and exits do the same.
 * Needs a Wayland compositor with a full screen (sway as the window gate configures it), WAYLAND_DISPLAY and
 * XDG_RUNTIME_DIR; virtual input comes from virtual-input.h as in the other window probes:
 *   PROBE-ENV: WAYLAND_DEBUG=client
 * The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "MAIN-MENU-STRIP <case> ok|FAIL (...)" and then
 * "PROBE-OK main-menu-strip: N cases" or "PROBE-FAIL main-menu-strip: F of N cases failed"; exit code 0 / 1. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define TITLED 1UL
#define ALL (1UL | 2 | 4 | 8)
#define FULL_SCREEN 0x4000UL
#define COMMAND 1048576UL
#define KEY_DOWN 10UL
#define BAND_W 320
#define BAND_H 32
#define TEXT_PIXELS 30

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

static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static unsigned char *(*bitmap_data)(void *);
static size_t (*bitmap_height)(void *);
static size_t (*bitmap_stride)(void *);

static id app, run_mode, window, font_key;
static int failed, total, did_enter, did_exit, action_hits, item_changes;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL main-menu-strip: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

static Rect rect_of(id object, const char *name)
{
	Rect rect = { 0, 0, 0, 0 };
	if (object)
		((void (*)(Rect *, id, SEL))msg_stret)(&rect, object, S(name));
	return rect;
}

static double top(Rect r) { return r.y + r.h; }
static double menu_height(void) { return SEND(double)(C("NSMainMenuView"), S("menuHeight")); }
static id content(void) { return SEND(id)(window, S("contentView")); }
static unsigned long style(void) { return SEND(unsigned long)(window, S("styleMask")); }
static void set_style(unsigned long mask) { SEND(void, unsigned long)(window, S("setStyleMask:"), mask); }
static unsigned long count_of(id array) { return array ? SEND(unsigned long)(array, S("count")) : 0; }

static id str(const char *text) { return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text); }

static void on_did_enter(id self, SEL cmd, id note) { (void)self; (void)cmd; (void)note; did_enter++; }
static void on_did_exit(id self, SEL cmd, id note) { (void)self; (void)cmd; (void)note; did_exit++; }
static void on_menu_action(id self, SEL cmd, id sender) { (void)self; (void)cmd; (void)sender; action_hits++; }
static void on_item_change(id self, SEL cmd, id note) { (void)self; (void)cmd; (void)note; item_changes++; }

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

static void settle(void)
{
	SEND(void, signed char)(window, S("displayIfNeeded"), 1);
	pump(600, 0);
}

static void res(const char *name, int ok, Rect is)
{
	printf("MAIN-MENU-STRIP %s %s (%.0fx%.0f at %.0f,%.0f)\n", name, ok ? "ok" : "FAIL",
	    is.w, is.h, is.x, is.y);
	fflush(stdout);
	total++;
	failed += !ok;
}

static id open_window(unsigned long mask, double w, double h)
{
	Rect rect = { 100, 100, w, h };
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), rect, mask, 2, 0);
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	return made;
}

/* the NSMenuView of the frame view, whether shown or hidden */
static id strip_view(void)
{
	id frame = SEND(id)(content(), S("superview"));
	unsigned long n = count_of(SEND(id)(frame, S("subviews")));

	for (unsigned long i = 0; i < n; i++) {
		id sub = SEND(id, unsigned long)(SEND(id)(frame, S("subviews")), S("objectAtIndex:"), i);
		if (SEND(signed char, id)(sub, S("isKindOfClass:"), C("NSMenuView")))
			return sub;
	}
	return 0;
}

static int out_of_sight(id view)
{
	return !view || SEND(signed char)(view, S("isHiddenOrHasHiddenAncestor"));
}

/* the content view has the size that the frame leaves for it */
static int content_fits(void)
{
	Rect frame = rect_of(window, "frame"), room, is = rect_of(content(), "frame");
	((void (*)(Rect *, id, SEL, Rect))msg_stret)(&room, window, S("contentRectForFrameRect:"), frame);
	return is.w == room.w && is.h == room.h;
}

/* the strip's pixels from its bottom edge up to BAND_H, left to right, as one sample */
static void band(unsigned char out[BAND_W * BAND_H * 4])
{
	void *port = SEND(void *)(SEND(id)(window, S("graphicsContext")), S("graphicsPort"));
	size_t height = bitmap_height(port), stride = bitmap_stride(port);
	unsigned char *data = bitmap_data(port);
	double strip_h = menu_height();
	double frame_h = rect_of(window, "frame").h;
	size_t y0 = frame_h > strip_h ? (size_t)(frame_h - strip_h) : 0;

	if (!data || height == 0 || stride == 0)
		die("no window bitmap");
	for (size_t y = 0; y < BAND_H && y0 + y < height; y++) {
		size_t row = height - 1 - (y0 + y);
		for (size_t x = 0; x < BAND_W && x * 4 + 4 <= stride; x++)
			memcpy(out + (y * BAND_W + x) * 4, data + row * stride + x * 4, 4);
	}
}

static int band_diff(const unsigned char a[BAND_W * BAND_H * 4],
                     const unsigned char b[BAND_W * BAND_H * 4])
{
	int different = 0;

	for (size_t i = 0; i < BAND_W * BAND_H * 4; i += 4)
		if (memcmp(a + i, b + i, 4) != 0)
			different++;
	return different;
}

static id make_menu(const char *titles[], int count)
{
	id menu = SEND(id)(SEND(id)(C("NSMenu"), S("alloc")), S("init"));

	for (int i = 0; i < count; i++)
		SEND(id, id, SEL, id)(menu, S("addItemWithTitle:action:keyEquivalent:"),
		    str(titles[i]), (SEL)0, str(""));
	return menu;
}

static Rect title_rect_for(id view, id item, Rect previous)
{
	Rect title = { 0, 0, 0, 0 };
	((void (*)(Rect *, id, SEL, id, Rect))msg_stret)(&title, view,
	    S("titleRectForItem:previousBorderRect:"), item, previous);
	return title;
}

static Rect border_rect_for(id view, id item, Rect previous)
{
	Rect title = title_rect_for(view, item, previous);
	Rect border = { 0, 0, 0, 0 };
	((void (*)(Rect *, id, SEL, Rect))msg_stret)(&border, view,
	    S("borderRectFromTitleRect:"), title);
	return border;
}

static void drawn_rects(id view, Rect out[], int count)
{
	id items = SEND(id)(SEND(id)(view, S("menu")), S("itemArray"));
	Rect previous = { 0, 0, 0, 0 };

	for (int i = 0; i < count; i++) {
		id item = SEND(id, unsigned long)(items, S("objectAtIndex:"), i);
		out[i] = border_rect_for(view, item, previous);
		if (!SEND(signed char)(item, S("isHidden")))
			previous = out[i];
	}
}

static Point center(Rect r) { Point p = { r.x + r.w / 2, r.y + r.h / 2 }; return p; }

static unsigned long item_index_at(id view, Point point)
{
	return SEND(unsigned long, Point)(view, S("itemIndexAtPoint:"), point);
}

static unsigned long item_index_rect_at(id view, Point point, Rect *rect)
{
	return SEND(unsigned long, Point, Rect *)(view, S("itemIndexAtPoint:rect:"), point, rect);
}

/* START_MENU_WIDTH_CASE */
static void dirty_stack(void)
{
	volatile unsigned char fill[4096];
	for (size_t i = 0; i < sizeof fill; i++)
		fill[i] = 0x7f;
}

static void text_width_case(void)
{
	id font = SEND(id, double)(C("NSFont"), S("menuFontOfSize:"), 0.0);
	id attrs = SEND(id, id, id)(C("NSDictionary"), S("dictionaryWithObject:forKey:"), font, font_key);
	unsigned short chars[8] = { 'C', 'h', 'r', 'o', 'm', 'i', 'u', 'm' };
	unsigned long glyphs[8] = { 0 };
	Size adv[8] = { { 0, 0 } };
	Size has = { 0, 0 };
	double sum = 0;
	Point at = { 0, 0 };
	signed char nominal = 0;
	Rect shown = { 0, 0, 0, 0 };

	if (font == 0 || font_key == 0 || attrs == 0) {
		res("string-width-matches-advances", 0, shown);
		res("glyph-position-is-previous-advance", 0, shown);
		return;
	}
	SEND(unsigned long, unsigned long *, const unsigned short *, unsigned long)(font,
	    S("getGlyphs:forCharacters:length:"), glyphs, chars, 8);
	SEND(void, Size *, const unsigned long *, unsigned long)(font,
	    S("getAdvancements:forGlyphs:count:"), adv, glyphs, 8);
	for (int i = 0; i < 8; i++)
		sum += adv[i].w;

	dirty_stack();
	has = SEND(Size, id)(str("Chromium"), S("sizeWithAttributes:"), attrs);
	shown.w = has.w;
	shown.h = has.h;
	res("string-width-matches-advances", sum > 0 && has.w > 0 && fabs(has.w - sum) <= 1.0, shown);

	at = SEND(Point, unsigned long, unsigned long, signed char *)(font,
	    S("positionOfGlyph:precededByGlyph:isNominal:"), glyphs[1], glyphs[0], &nominal);
	shown.w = at.x;
	shown.h = at.y;
	res("glyph-position-is-previous-advance",
	    adv[0].w > 0 && nominal != 0 && fabs(at.x - adv[0].w) <= 1.0, shown);
}
/* END_MENU_WIDTH_CASE */

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *graphics = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !graphics || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	bitmap_data = need(graphics, "CGBitmapContextGetData");
	bitmap_height = need(graphics, "CGBitmapContextGetHeight");
	bitmap_stride = need(graphics, "CGBitmapContextGetBytesPerRow");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	{
		id *key = dlsym(RTLD_DEFAULT, "NSFontAttributeName");
		font_key = key ? *key : 0;
	}
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	void *pool = pool_push();

	id delegate_class = allocate_class(C("NSObject"), "MenuStripProbeDelegate", 0);
	add_method(delegate_class, S("windowDidEnterFullScreen:"), (void *)on_did_enter, "v24@0:8@16");
	add_method(delegate_class, S("windowDidExitFullScreen:"), (void *)on_did_exit, "v24@0:8@16");
	add_method(delegate_class, S("menuAction:"), (void *)on_menu_action, "v24@0:8@16");
	register_class(delegate_class);
	id observer_class = allocate_class(C("NSObject"), "MenuStripProbeObserver", 0);
	add_method(observer_class, S("onItemChange:"), (void *)on_item_change, "v24@0:8@16");
	register_class(observer_class);
	id observer = SEND(id)(SEND(id)(C("MenuStripProbeObserver"), S("alloc")), S("init"));

	make_input_devices();
	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	text_width_case();
	Rect screen = rect_of(SEND(id)(C("NSScreen"), S("mainScreen")), "frame");
	double strip_h = menu_height();
	id delegate = SEND(id)(SEND(id)(C("MenuStripProbeDelegate"), S("alloc")), S("init"));

	const char *empty_titles[] = { NULL };
	id empty = make_menu(empty_titles, 0);
	const char *first_titles[] = { "Chromium", "File", "Edit" };
	id first = make_menu(first_titles, 3);
	SEND(void, id)(app, S("setMainMenu:"), empty);

	window = open_window(ALL, 400, 300);
	SEND(void, id)(window, S("setDelegate:"), delegate);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	settle();
	unsigned char empty_band[BAND_W * BAND_H * 4], band_a[BAND_W * BAND_H * 4];
	unsigned char band_renamed[BAND_W * BAND_H * 4], band_hidden[BAND_W * BAND_H * 4];
	unsigned char band_shown[BAND_W * BAND_H * 4], band_removed[BAND_W * BAND_H * 4];
	unsigned char band_added[BAND_W * BAND_H * 4], band_sub[BAND_W * BAND_H * 4];
	unsigned char band_before[BAND_W * BAND_H * 4], band_before_empty[BAND_W * BAND_H * 4];
	band(empty_band);

	id items = SEND(id)(first, S("itemArray"));
	id item_file = SEND(id, unsigned long)(items, S("objectAtIndex:"), 1);
	id item_edit = SEND(id, unsigned long)(items, S("objectAtIndex:"), 2);

	/* a menu installed after the window used to leave the strip with its initial empty picture */
	SEND(void, id)(app, S("setMainMenu:"), first);
	settle();
	band(band_a);
	res("menu-set-after-window-shows-text", band_diff(band_a, empty_band) >= TEXT_PIXELS,
	    rect_of(strip_view(), "frame"));

	SEND(void, id)(item_file, S("setTitle:"), str("Document"));
	settle();
	band(band_renamed);
	res("renaming-an-item-redraws-the-strip", band_diff(band_renamed, band_a) >= TEXT_PIXELS,
	    rect_of(strip_view(), "frame"));

	SEND(void, id, SEL, id, id)(SEND(id)(C("NSNotificationCenter"), S("defaultCenter")),
	    S("addObserver:selector:name:object:"), observer, S("onItemChange:"),
	    str("NSMenuDidChangeItemNotification"), first);
	item_changes = 0;
	SEND(void, id)(item_file, S("setTitle:"), str("Document!"));
	int change_posts = item_changes;
	SEND(void, id)(item_file, S("setTitle:"), str("Document"));
	res("changing-an-item-posts-one-item-change",
	    change_posts == 1 && item_changes == 2, rect_of(strip_view(), "frame"));
	item_changes = 0;
	SEND(void, id)(item_file, S("setTitle:"), str("Document"));
	SEND(void, signed char)(item_file, S("setHidden:"), 0);
	res("unchanged-title-and-hidden-post-no-item-change",
	    item_changes == 0, rect_of(strip_view(), "frame"));
	SEND(void, id)(SEND(id)(C("NSNotificationCenter"), S("defaultCenter")),
	    S("removeObserver:"), observer);

	Rect drawn_all[3], drawn_hidden[3];
	drawn_rects(strip_view(), drawn_all, 3);
	Point old_file_pt = center(drawn_all[1]);

	Rect titles[3], prev_border = { 0, 0, 0, 0 };
	int widths_ok = 1, overlap_ok = 1;
	for (int i = 0; i < 3; i++) {
		id item = SEND(id, unsigned long)(items, S("objectAtIndex:"), i);
		titles[i] = title_rect_for(strip_view(), item, prev_border);
		if (!(titles[i].w > 0))
			widths_ok = 0;
		if (i > 0 && titles[i].x < titles[i - 1].x + titles[i - 1].w - 0.5)
			overlap_ok = 0;
		prev_border = border_rect_for(strip_view(), item, titles[i]);
	}
	res("menu-items-have-positive-text-width", widths_ok, titles[0]);
	res("adjacent-menu-labels-do-not-overlap", overlap_ok, titles[1]);

	SEND(void, signed char)(item_file, S("setHidden:"), 1);
	settle();
	band(band_hidden);
	res("hiding-an-item-removes-its-text", band_diff(band_hidden, band_renamed) >= TEXT_PIXELS,
	    rect_of(strip_view(), "frame"));

	drawn_rects(strip_view(), drawn_hidden, 3);
	Point edit_pt = center(drawn_hidden[2]);
	Rect hit_rect = { 0, 0, 0, 0 };
	res("hidden-item-keeps-hit-testing-on-drawn-edit",
	    item_index_at(strip_view(), edit_pt) == 2 &&
	    item_index_rect_at(strip_view(), edit_pt, &hit_rect) == 2 &&
	    hit_rect.x == drawn_hidden[2].x && hit_rect.w == drawn_hidden[2].w,
	    drawn_hidden[2]);
	res("hidden-item-is-not-hit-at-its-old-place",
	    item_index_at(strip_view(), old_file_pt) != 1, drawn_all[1]);

	SEND(void, signed char)(item_file, S("setHidden:"), 0);
	settle();
	band(band_shown);
	res("showing-an-item-restores-its-text", band_diff(band_shown, band_hidden) >= TEXT_PIXELS,
	    rect_of(strip_view(), "frame"));

	SEND(void, id)(first, S("removeItem:"), item_edit);
	settle();
	band(band_removed);
	res("removing-an-item-redraws-the-strip", band_diff(band_removed, band_shown) >= TEXT_PIXELS,
	    rect_of(strip_view(), "frame"));

	SEND(void, id)(first, S("addItem:"), item_edit);
	settle();
	band(band_added);
	res("adding-an-item-redraws-the-strip", band_diff(band_added, band_removed) >= TEXT_PIXELS,
	    rect_of(strip_view(), "frame"));

	/* applications build top-level items with an empty title and put the label on the submenu */
	id sub = SEND(id, id)(SEND(id)(C("NSMenu"), S("alloc")), S("initWithTitle:"), str("File"));
	id sub_item = SEND(id, id, SEL, id)(SEND(id)(C("NSMenuItem"), S("alloc")),
	    S("initWithTitle:action:keyEquivalent:"), str(""), (SEL)0, str(""));
	SEND(void, id)(sub_item, S("setSubmenu:"), sub);
	id submenu_menu = SEND(id)(SEND(id)(C("NSMenu"), S("alloc")), S("init"));
	SEND(void, id)(submenu_menu, S("addItem:"), sub_item);
	SEND(void, id)(app, S("setMainMenu:"), submenu_menu);
	settle();
	band(band_sub);
	res("empty-item-title-uses-submenu-title", band_diff(band_sub, empty_band) >= TEXT_PIXELS,
	    rect_of(strip_view(), "frame"));

	/* a menu present before the window creates a strip that already draws its items */
	SEND(void)(window, S("close"));
	SEND(void, id)(app, S("setMainMenu:"), first);
	window = open_window(ALL, 400, 300);
	SEND(void, id)(window, S("setDelegate:"), delegate);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	settle();
	band(band_before);
	SEND(void, id)(app, S("setMainMenu:"), empty);
	settle();
	band(band_before_empty);
	res("menu-before-window-draws-text", band_diff(band_before, band_before_empty) >= TEXT_PIXELS,
	    rect_of(strip_view(), "frame"));
	SEND(void, id)(app, S("setMainMenu:"), first);
	settle();

	Rect normal_frame = rect_of(window, "frame");
	Rect normal_content = rect_of(content(), "frame");
	Rect strip = rect_of(strip_view(), "frame");
	res("normal-window-has-the-strip-above-its-content",
	    strip_view() && !out_of_sight(strip_view()) && strip.h == strip_h &&
	    strip.y == top(normal_content) && normal_content.h == normal_frame.h - strip_h, strip);

	/* a key equivalent has to fire while the strip is hidden */
	id shortcut_item = SEND(id, id, SEL, id)(first, S("addItemWithTitle:action:keyEquivalent:"),
	    str("Quit"), S("menuAction:"), str("q"));
	SEND(void, unsigned long)(shortcut_item, S("setKeyEquivalentModifierMask:"), COMMAND);
	SEND(void, id)(shortcut_item, S("setTarget:"), delegate);

	did_enter = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_enter);
	pump(800, 0);
	Rect full_frame = rect_of(window, "frame");
	Rect full_content = rect_of(content(), "frame");
	strip = rect_of(strip_view(), "frame");
	res("full-screen-hides-the-strip",
	    did_enter == 1 && out_of_sight(strip_view()) && strip.y >= full_frame.h - 0.5, strip);
	res("full-screen-content-fills-the-frame",
	    full_frame.w == screen.w && full_frame.h == screen.h &&
	    full_content.h == full_frame.h && content_fits(), full_content);

	Point origin = { 0, 0 };
	id event = SEND(id, unsigned long, Point, unsigned long, double, long, id, id, id, signed char, unsigned short)(
	    C("NSEvent"), S("keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:characters:"
	    "charactersIgnoringModifiers:isARepeat:keyCode:"), KEY_DOWN, origin, COMMAND, 0,
	    SEND(long)(window, S("windowNumber")), 0, str("q"), str("q"), 0, 0);
	action_hits = 0;
	SEND(void, id)(app, S("sendEvent:"), event);
	res("key-equivalents-work-in-full-screen", action_hits == 1 && out_of_sight(strip_view()), full_content);

	id sheet = open_window(0, 200, 80);
	id session = SEND(id, id)(app, S("beginModalSessionForWindow:"), sheet);
	pump(500, 0);
	res("modal-in-full-screen-keeps-the-strip-hidden",
	    out_of_sight(strip_view()) && rect_of(content(), "frame").h == rect_of(window, "frame").h,
	    rect_of(content(), "frame"));
	SEND(void, id)(app, S("endModalSession:"), session);
	SEND(void)(sheet, S("close"));
	pump(500, 0);
	res("end-modal-in-full-screen-stays-full-screen",
	    out_of_sight(strip_view()) && rect_of(content(), "frame").h == rect_of(window, "frame").h,
	    rect_of(content(), "frame"));

	did_exit = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_exit);
	pump(800, 0);
	Rect back_frame = rect_of(window, "frame");
	Rect back_content = rect_of(content(), "frame");
	strip = rect_of(strip_view(), "frame");
	res("exit-restores-the-strip-and-previous-size",
	    did_exit == 1 && !out_of_sight(strip_view()) && strip.h == strip_h &&
	    strip.y == top(back_content) && back_content.h == normal_content.h &&
	    back_frame.h == normal_frame.h, back_content);
	settle();
	unsigned char band_back[BAND_W * BAND_H * 4];
	band(band_back);
	res("exit-restores-the-text-pixels", band_diff(band_back, empty_band) >= TEXT_PIXELS, strip);

	did_enter = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_enter);
	pump(800, 0);
	res("second-entry-hides-the-strip",
	    did_enter == 1 && out_of_sight(strip_view()) &&
	    rect_of(content(), "frame").h == rect_of(window, "frame").h, rect_of(content(), "frame"));
	did_exit = 0;
	SEND(void, id)(window, S("toggleFullScreen:"), 0);
	pump(3000, &did_exit);
	pump(800, 0);
	res("second-exit-restores-the-strip-and-previous-size",
	    did_exit == 1 && !out_of_sight(strip_view()) &&
	    rect_of(content(), "frame").h == normal_content.h &&
	    rect_of(window, "frame").h == normal_frame.h, rect_of(content(), "frame"));

	SEND(void)(window, S("close"));
	pool_pop(pool);
	if (failed)
		printf("PROBE-FAIL main-menu-strip: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK main-menu-strip: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
