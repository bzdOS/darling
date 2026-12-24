/* tracking-area-probe: what the pointer does over a window reaches whoever asked to hear about it.
 * Moves a virtual pointer (zwlr_virtual_pointer_v1) and gives the seat a virtual keyboard through the guest's
 * libwayland-client, then reads what AppKit tells the owners of tracking areas in two windows, which window is
 * key, where the pointer is said to be, which buttons are down, and what the cursor calls tell the compositor.
 * Needs a wlroots compositor that shows two new windows side by side (sway with its default layout),
 * WAYLAND_DISPLAY, XDG_RUNTIME_DIR, and WAYLAND_DEBUG=client for the cursor cases.
 * The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "TRACK <case> ok|FAIL" and then "PROBE-OK tracking-area: N cases" or
 * "PROBE-FAIL tracking-area: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
typedef struct { double x, y, w, h; } Rect;

static int failed, total;
static void res(const char *name, int ok)
{
	printf("TRACK %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL tracking-area: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

/* --- the input devices, spoken to the compositor over a connection of the probe's own -------------------- */

struct wl_message { const char *name; const char *signature; const void **types; };
struct wl_interface {
	const char *name; int version;
	int method_count; const struct wl_message *methods;
	int event_count; const struct wl_message *events;
};
union wl_argument { int32_t i; uint32_t u; const char *s; void *o; uint32_t n; int32_t h; };

static const void *no_types[8];
static struct wl_interface pointer_if, pointer_manager_if, keyboard_if, keyboard_manager_if;
static const void *new_pointer_types[2], *new_keyboard_types[2];
static const struct wl_message pointer_requests[] = {
	{ "motion", "uff", no_types }, { "motion_absolute", "uuuuu", no_types }, { "button", "uuu", no_types },
	{ "axis", "uuf", no_types }, { "frame", "", no_types }, { "axis_source", "u", no_types },
	{ "axis_stop", "uu", no_types }, { "axis_discrete", "uufi", no_types }, { "destroy", "", no_types },
};
static const struct wl_message pointer_manager_requests[] = {
	{ "create_virtual_pointer", "?on", new_pointer_types }, { "destroy", "", no_types },
};
static const struct wl_message keyboard_requests[] = {
	{ "keymap", "uhu", no_types }, { "key", "uuu", no_types }, { "modifiers", "uuuu", no_types },
	{ "destroy", "", no_types },
};
static const struct wl_message keyboard_manager_requests[] = {
	{ "create_virtual_keyboard", "on", new_keyboard_types },
};

static void *(*marshal)(void *proxy, uint32_t opcode, const void *interface, uint32_t version, uint32_t flags,
		union wl_argument *args);
static uint32_t (*proxy_version)(void *proxy);
static int (*roundtrip)(void *display);
static int (*flush)(void *display);
static void *registry_interface, *seat_interface;
static void *wl, *wl_seat, *pointer_manager, *keyboard_manager, *virtual_pointer;

static void *bind_global(void *registry, uint32_t name, const void *interface, const char *interface_name)
{
	union wl_argument args[4];
	args[0].u = name;
	args[1].s = interface_name;
	args[2].u = 1;
	args[3].n = 0;
	return marshal(registry, 0, interface, 1, 0, args);
}

static void on_global(void *data, void *registry, uint32_t name, const char *interface, uint32_t version)
{
	(void)data;
	(void)version;
	if (!strcmp(interface, "wl_seat") && !wl_seat)
		wl_seat = bind_global(registry, name, seat_interface, "wl_seat");
	else if (!strcmp(interface, "zwlr_virtual_pointer_manager_v1"))
		pointer_manager = bind_global(registry, name, &pointer_manager_if, pointer_manager_if.name);
	else if (!strcmp(interface, "zwp_virtual_keyboard_manager_v1"))
		keyboard_manager = bind_global(registry, name, &keyboard_manager_if, keyboard_manager_if.name);
}

static void on_global_remove(void *data, void *registry, uint32_t name)
{
	(void)data;
	(void)registry;
	(void)name;
}

static const struct {
	void (*global)(void *, void *, uint32_t, const char *, uint32_t);
	void (*global_remove)(void *, void *, uint32_t);
} registry_listener = { on_global, on_global_remove };

static void make_input_devices(void)
{
	void *lib = dlopen("/usr/lib/native/libwayland-client.dylib", RTLD_NOW);
	if (!lib)
		die("libwayland-client");
	void *(*display_connect)(const char *) = need(lib, "wl_display_connect");
	int (*add_listener)(void *, const void *, void *) = need(lib, "wl_proxy_add_listener");
	marshal = need(lib, "wl_proxy_marshal_array_flags");
	proxy_version = need(lib, "wl_proxy_get_version");
	roundtrip = need(lib, "wl_display_roundtrip");
	flush = need(lib, "wl_display_flush");
	registry_interface = need(lib, "wl_registry_interface");
	seat_interface = need(lib, "wl_seat_interface");

	pointer_if = (struct wl_interface){ "zwlr_virtual_pointer_v1", 1, 9, pointer_requests, 0, 0 };
	pointer_manager_if = (struct wl_interface){ "zwlr_virtual_pointer_manager_v1", 1, 2,
			pointer_manager_requests, 0, 0 };
	keyboard_if = (struct wl_interface){ "zwp_virtual_keyboard_v1", 1, 4, keyboard_requests, 0, 0 };
	keyboard_manager_if = (struct wl_interface){ "zwp_virtual_keyboard_manager_v1", 1, 1,
			keyboard_manager_requests, 0, 0 };
	new_pointer_types[0] = seat_interface;
	new_pointer_types[1] = &pointer_if;
	new_keyboard_types[0] = seat_interface;
	new_keyboard_types[1] = &keyboard_if;

	wl = display_connect(0);
	if (!wl)
		die("no compositor");
	union wl_argument args[2];
	args[0].n = 0;
	void *registry = marshal(wl, 1, registry_interface, proxy_version(wl), 0, args);
	add_listener(registry, &registry_listener, 0);
	roundtrip(wl);
	if (!wl_seat || !pointer_manager || !keyboard_manager)
		die("compositor without a seat or without virtual input");
	args[0].o = wl_seat;
	args[1].n = 0;
	virtual_pointer = marshal(pointer_manager, 0, &pointer_if, 1, 0, args);
	marshal(keyboard_manager, 0, &keyboard_if, 1, 0, args);
	roundtrip(wl);
}

/* --- AppKit, through the runtime ------------------------------------------------------------------------ */

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static id app, default_mode;

#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)
#define SEND_STRET(...) ((void (*)(Rect *, id, SEL, ##__VA_ARGS__))msg_stret)

static id (*string_create)(void *, const char *, uint32_t);
static id string(const char *text)
{
	return string_create(0, text, 0x08000100 /* kCFStringEncodingUTF8 */);
}

static int responds(id object, const char *name)
{
	return SEND(signed char, SEL)(object, S("respondsToSelector:"), S(name));
}

/* events the owners were told, in order: E entered, X exited, M moved, C cursor update */
static struct { char kind; int owner; Point location; } events[4096];
static int count;

#define MAX_OWNERS 16
static id owners[MAX_OWNERS];
static const char *owner_names[MAX_OWNERS];
static int owner_count;

static void note(char kind, id self, id event)
{
	for (int i = 0; i < owner_count; i++) {
		if (owners[i] == self && count < 4096) {
			events[count].kind = kind;
			events[count].owner = i;
			events[count].location = SEND(Point)(event, S("locationInWindow"));
			count++;
			if (kind != 'M') {
				printf("TRACK info event %c %s\n", kind, owner_names[i]);
				fflush(stdout);
			}
		}
	}
}

static void on_entered(id self, SEL cmd, id event) { note('E', self, event); }
static void on_exited(id self, SEL cmd, id event) { note('X', self, event); }
static void on_moved(id self, SEL cmd, id event) { note('M', self, event); }
static void on_cursor(id self, SEL cmd, id event) { note('C', self, event); }

/* index of the first such event at or after "from", or -1 */
static int find(char kind, int owner, int from)
{
	for (int i = from; i < count; i++)
		if (events[i].kind == kind && events[i].owner == owner)
			return i;
	return -1;
}
static int seen(char kind, int owner, int from) { return find(kind, owner, from) >= 0; }
static int inside(int owner)
{
	int depth = 0;
	for (int i = 0; i < count; i++) {
		if (events[i].owner != owner)
			continue;
		if (events[i].kind == 'E')
			depth++;
		else if (events[i].kind == 'X')
			depth--;
	}
	return depth;
}

/* runs the application's event loop for a while */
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

static uint32_t stamp = 100;

/* x and y in thousandths of the output, from its top left corner */
static void move_to(uint32_t x, uint32_t y, int milliseconds)
{
	union wl_argument args[5];
	args[0].u = stamp += 10;
	args[1].u = x;
	args[2].u = y;
	args[3].u = 1000;
	args[4].u = 1000;
	marshal(virtual_pointer, 1, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
	pump(milliseconds);
}

static void point_at(uint32_t x, uint32_t y) { move_to(x, y, 700); }

static void button(int down)
{
	union wl_argument args[3];
	args[0].u = stamp += 10;
	args[1].u = 272; /* BTN_LEFT */
	args[2].u = down ? 1 : 0;
	marshal(virtual_pointer, 2, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
	pump(700);
}

static void click(void)
{
	button(1);
	button(0);
}

static id make_window(void)
{
	id window = SEND(id)(C("NSWindow"), S("alloc"));
	Rect frame = { 100, 100, 400, 300 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(window,
			S("initWithContentRect:styleMask:backing:defer:"), frame, 1 | 2 | 8, 2, 0);
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
	return window;
}

/* a new owner watching "rect" of the view with "options"; returns its number */
static int watch(const char *name, id view, Rect rect, unsigned long options)
{
	int number = owner_count++;
	id owner = SEND(id)(SEND(id)(C("TrackOwner"), S("alloc")), S("init"));
	owners[number] = owner;
	owner_names[number] = name;
	id area = SEND(id, Rect, unsigned long, id, id)(SEND(id)(C("NSTrackingArea"), S("alloc")),
			S("initWithRect:options:owner:userInfo:"), rect, options, owner, 0);
	SEND(void, id)(view, S("addTrackingArea:"), area);
	return number;
}

enum {
	ENTERED = 1 << 0, MOVED = 1 << 1, CURSOR = 1 << 2,
	IN_KEY_WINDOW = 1 << 5, ALWAYS = 1 << 7, IN_VISIBLE_RECT = 1 << 9, DURING_DRAG = 1 << 10,
};

static Point pointer_in(id window)
{
	return SEND(Point)(window, S("mouseLocationOutsideOfEventStream"));
}

static int is_key(id window)
{
	return SEND(signed char)(window, S("isKeyWindow"));
}

/* --- where the windows are ------------------------------------------------------------------------------ */

/* what a window's content takes of the output; the compositor tells no client, its area over all of it does */
struct span { uint32_t lo, hi; };
struct place { struct span x, y; uint32_t row; int found; };

static void extend(struct span *span, uint32_t value)
{
	if (value < span->lo)
		span->lo = value;
	if (value > span->hi)
		span->hi = value;
}

static uint32_t at(struct span span, int percent) { return span.lo + (span.hi - span.lo) * percent / 100; }

static void locate(const int *owner, struct place *place)
{
	static const uint32_t rows[] = { 500, 300, 700, 150, 850 };
	for (int w = 0; w < 2; w++)
		place[w] = (struct place){ { 1000, 0 }, { 1000, 0 }, 0, 0 };
	for (int r = 0; r < 5 && !(place[0].found && place[1].found); r++) {
		for (uint32_t x = 10; x < 1000; x += 20) {
			move_to(x, rows[r], 150);
			for (int w = 0; w < 2; w++) {
				if (inside(owner[w]) > 0 && (!place[w].found || place[w].row == rows[r])) {
					place[w].found = 1;
					place[w].row = rows[r];
					extend(&place[w].x, x);
				}
			}
		}
	}
	for (int w = 0; w < 2; w++) {
		if (!place[w].found)
			continue;
		uint32_t column = at(place[w].x, 50);
		for (uint32_t y = 10; y < 1000; y += 20) {
			move_to(column, y, 150);
			if (inside(owner[w]) > 0)
				extend(&place[w].y, y);
		}
	}
	/* nothing was heard of: go on with where sway puts two new windows, for the cases to say what is missing */
	for (int w = 0; w < 2; w++) {
		if (!place[w].found || place[w].y.lo > place[w].y.hi) {
			place[w].found = 0;
			place[w].x = w ? (struct span){ 650, 850 } : (struct span){ 150, 350 };
			place[w].y = (struct span){ 400, 600 };
		}
		printf("TRACK info window %d at x %u..%u y %u..%u of 1000%s\n", w + 1, place[w].x.lo, place[w].x.hi,
				place[w].y.lo, place[w].y.hi, place[w].found ? "" : " (assumed)");
	}
	fflush(stdout);
}

/* --- what the cursor calls send to the compositor ------------------------------------------------------- */

static char wire[65536];
static int saved_stderr = -1, wire_fd = -1;

static void listen_wire(void)
{
	wire_fd = open("/tmp/tracking-area-probe.wire", O_RDWR | O_CREAT | O_TRUNC, 0600);
	saved_stderr = dup(2);
	dup2(wire_fd, 2);
}

/* what went to stderr since listen_wire(); the debug output of libwayland-client goes there */
static const char *heard_wire(void)
{
	pump(400);
	dup2(saved_stderr, 2);
	close(saved_stderr);
	ssize_t length = pread(wire_fd, wire, sizeof(wire) - 1, 0);
	wire[length > 0 ? length : 0] = 0;
	close(wire_fd);
	unlink("/tmp/tracking-area-probe.wire");
	printf("TRACK info wire: %ld bytes\n", (long)(length > 0 ? length : 0));
	return wire;
}

/* a line that has both texts */
static int line_with(const char *text, const char *first, const char *second)
{
	while (*text) {
		const char *end = strchr(text, '\n');
		size_t length = end ? (size_t)(end - text) : strlen(text);
		char line[512];
		if (length >= sizeof(line))
			length = sizeof(line) - 1;
		memcpy(line, text, length);
		line[length] = 0;
		if (strstr(line, first) && strstr(line, second))
			return 1;
		text = end ? end + 1 : text + length;
	}
	return 0;
}

static id image_cursor(void)
{
	id rep = SEND(id)(C("NSBitmapImageRep"), S("alloc"));
	rep = SEND(id, void *, long, long, long, long, signed char, signed char, id, long, long)(rep,
			S("initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:"
			  "colorSpaceName:bytesPerRow:bitsPerPixel:"),
			0, 16, 16, 8, 4, 1, 0, string("NSCalibratedRGBColorSpace"), 64, 32);
	unsigned char *pixels = SEND(unsigned char *)(rep, S("bitmapData"));
	if (pixels)
		memset(pixels, 0xff, 16 * 64);
	Point size = { 16, 16 };
	id image = SEND(id, Point)(SEND(id)(C("NSImage"), S("alloc")), S("initWithSize:"), size);
	SEND(void, id)(image, S("addRepresentation:"), rep);
	Point hot = { 3, 4 };
	return SEND(id, id, Point)(SEND(id)(C("NSCursor"), S("alloc")), S("initWithImage:hotSpot:"), image, hot);
}

int main(void)
{
	make_input_devices();

	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !cf || !foundation || !appkit)
		die("cannot load the frameworks");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	pool_push();
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	string_create = need(cf, "CFStringCreateWithCString");
	default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");

	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	id owner_class = allocate_class(C("NSObject"), "TrackOwner", 0);
	add_method(owner_class, S("mouseEntered:"), (void *)on_entered, "v@:@");
	add_method(owner_class, S("mouseExited:"), (void *)on_exited, "v@:@");
	add_method(owner_class, S("mouseMoved:"), (void *)on_moved, "v@:@");
	add_method(owner_class, S("cursorUpdate:"), (void *)on_cursor, "v@:@");
	register_class(owner_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	id first = make_window(), second = make_window();
	SEND(void, id)(first, S("makeKeyAndOrderFront:"), 0);
	pump(800);
	SEND(void, id)(second, S("makeKeyAndOrderFront:"), 0);
	pump(1500);

	Rect bounds_first, bounds_second;
	SEND_STRET()(&bounds_first, SEND(id)(first, S("contentView")), S("bounds"));
	SEND_STRET()(&bounds_second, SEND(id)(second, S("contentView")), S("bounds"));
	int whole_first = watch("first-whole", SEND(id)(first, S("contentView")), bounds_first, ENTERED | ALWAYS);
	int whole_second = watch("second-whole", SEND(id)(second, S("contentView")), bounds_second, ENTERED | ALWAYS);
	int wholes[2] = { whole_first, whole_second };
	struct place places[2];
	locate(wholes, places);
	int first_is_left = !(places[0].found && places[1].found) || places[0].x.lo < places[1].x.lo;
	id left = first_is_left ? first : second, right = first_is_left ? second : first;
	int whole = first_is_left ? whole_first : whole_second;
	int right_whole = first_is_left ? whole_second : whole_first;
	struct place here = places[first_is_left ? 0 : 1], there = places[first_is_left ? 1 : 0];
	if (!places[0].found || !places[1].found) {
		here = (struct place){ { 150, 350 }, { 400, 600 }, 500, 0 };
		there = (struct place){ { 650, 850 }, { 400, 600 }, 500, 0 };
	}
	/* a quarter and three quarters across the left window, the middle of the right one */
	uint32_t near = at(here.x, 25), far = at(here.x, 75), middle = at(here.y, 50);
	uint32_t away = at(there.x, 50), away_y = at(there.y, 50);
	point_at(away, away_y);
	point_at(at(here.x, 50), middle);
	res("window-entered", places[0].found && places[1].found && inside(whole) == 1);

	id view = SEND(id)(left, S("contentView")), right_view = SEND(id)(right, S("contentView"));
	Rect bounds, right_bounds;
	SEND_STRET()(&bounds, view, S("bounds"));
	SEND_STRET()(&right_bounds, right_view, S("bounds"));
	printf("TRACK info views %.0fx%.0f and %.0fx%.0f, left is the %s window\n", bounds.w, bounds.h,
			right_bounds.w, right_bounds.h, first_is_left ? "first" : "second");

	point_at(away, away_y);
	res("window-left-says-exited", inside(whole) == 0 && seen('X', whole, 0));

	Rect left_half = { 0, 0, bounds.w / 2, bounds.h };
	Rect right_half = { bounds.w / 2, 0, bounds.w / 2, bounds.h };
	Rect empty = { 0, 0, 0, 0 };
	int visible = watch("visible-rect", view, empty, ENTERED | ALWAYS | IN_VISIBLE_RECT);
	int moved = watch("moved", view, bounds, MOVED | ALWAYS);
	int lh = watch("left-half", view, left_half, ENTERED | ALWAYS);
	int rh = watch("right-half", view, right_half, ENTERED | ALWAYS);
	int drag = watch("right-half-drag", view, right_half, ENTERED | ALWAYS | DURING_DRAG);
	int key = watch("key-window", view, bounds, ENTERED | IN_KEY_WINDOW);
	int cursor = watch("cursor-update", view, bounds, CURSOR | IN_KEY_WINDOW);
	int right_key = watch("other-key-window", right_view, right_bounds, ENTERED | IN_KEY_WINDOW);
	pump(400);

	int mark = count;
	point_at(near, middle);
	res("in-visible-rect", seen('E', visible, mark));
	res("sub-rect", seen('E', lh, mark) && !seen('E', rh, mark));
	res("leave-before-enter", seen('X', right_whole, mark) && seen('E', whole, mark) &&
			find('X', right_whole, mark) < find('E', whole, mark));

	mark = count;
	point_at(far, middle);
	res("exit-before-enter", seen('X', lh, mark) && seen('E', rh, mark) && find('X', lh, mark) < find('E', rh, mark));
	res("no-repeated-enter", !seen('E', whole, mark) && inside(whole) == 1);
	res("mouse-moved", seen('M', moved, mark));

	Point before = pointer_in(left);
	mark = count;
	point_at(far, at(here.y, 30));
	Point after = pointer_in(left);
	Point in_view = SEND(Point, Point, id)(view, S("convertPoint:fromView:"), after, 0);
	printf("TRACK info pointer %.0f,%.0f then %.0f,%.0f\n", before.x, before.y, after.x, after.y);
	res("location", in_view.x > bounds.w / 2 && in_view.x <= bounds.w && in_view.y > bounds.h / 2 &&
			in_view.y <= bounds.h && after.y > before.y);
	int last = find('M', moved, mark);
	res("event-location", last >= 0 && events[last].location.x == after.x && events[last].location.y == after.y);
	Rect window_frame;
	SEND_STRET()(&window_frame, left, S("frame"));
	Point screen = SEND(Point)(C("NSEvent"), S("mouseLocation"));
	res("screen-location", screen.x == window_frame.x + after.x && screen.y == window_frame.y + after.y);

	point_at(near, middle);
	click();
	printf("TRACK info key left=%d right=%d active=%d\n", is_key(left), is_key(right),
			SEND(signed char)(app, S("isActive")));
	res("key-window", is_key(left) && !is_key(right));
	res("app-active", SEND(signed char)(app, S("isActive")));
	res("area-in-key-window", inside(key) == 1);
	res("cursor-update", seen('C', cursor, 0));

	point_at(away, away_y);
	click();
	res("key-follows-click", is_key(right) && !is_key(left));
	res("other-area-in-key-window", inside(right_key) == 1 && inside(key) == 0);

	point_at(near, middle);
	click();
	mark = count;
	button(1);
	point_at(far, middle);
	int has_buttons = responds(C("NSEvent"), "pressedMouseButtons");
	res("pressed-buttons", has_buttons && SEND(unsigned long)(C("NSEvent"), S("pressedMouseButtons")) == 1);
	res("drag-enabled-area", seen('E', drag, mark));
	res("drag-other-areas-wait", inside(lh) == 1 && inside(rh) == 0);
	button(0);
	res("drag-release", inside(lh) == 0 && inside(rh) == 1 && find('X', lh, mark) < find('E', rh, mark) &&
			has_buttons && SEND(unsigned long)(C("NSEvent"), S("pressedMouseButtons")) == 0);

	point_at(away, away_y);
	res("all-exited", inside(whole) == 0 && inside(visible) == 0 && inside(lh) == 0 && inside(rh) == 0 &&
			inside(drag) == 0 && seen('E', whole, 0));

	/* cursor: what the compositor is told for the window under the pointer */
	point_at(near, middle);
	listen_wire();
	SEND(void)(SEND(id)(C("NSCursor"), S("IBeamCursor")), S("set"));
	const char *heard = heard_wire();
	res("cursor-shape", line_with(heard, "set_shape", ", 9)"));

	listen_wire();
	SEND(void)(C("NSCursor"), S("hide"));
	heard = heard_wire();
	res("cursor-hide", line_with(heard, "set_cursor", ", nil, "));

	listen_wire();
	SEND(void)(C("NSCursor"), S("unhide"));
	heard = heard_wire();
	res("cursor-unhide", line_with(heard, "set_shape", ", 9)"));

	listen_wire();
	SEND(void, signed char)(C("NSCursor"), S("setHiddenUntilMouseMoves:"), 1);
	heard = heard_wire();
	int hidden = line_with(heard, "set_cursor", ", nil, ");
	listen_wire();
	point_at(near + 5, middle);
	heard = heard_wire();
	res("cursor-hidden-until-moved", hidden && line_with(heard, "set_shape", ", 9)"));

	listen_wire();
	int has_vertical = responds(C("NSCursor"), "IBeamCursorForVerticalLayout");
	if (has_vertical)
		SEND(void)(SEND(id)(C("NSCursor"), S("IBeamCursorForVerticalLayout")), S("set"));
	heard = heard_wire();
	res("cursor-vertical-text", has_vertical && line_with(heard, "set_shape", ", 10)"));

	id display = SEND(id)(C("NSDisplay"), S("currentDisplay"));
	int has_image = responds(display, "cursorWithImage:hotSpot:");
	listen_wire();
	if (has_image)
		SEND(void)(image_cursor(), S("set"));
	heard = heard_wire();
	res("cursor-image", has_image && line_with(heard, "set_cursor", ", 3, 4)") &&
			!line_with(heard, "set_cursor", ", nil, "));

	if (failed)
		printf("PROBE-FAIL tracking-area: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK tracking-area: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
