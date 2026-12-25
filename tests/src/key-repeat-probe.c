/* key-repeat-probe: keys typed on a Wayland seat reach AppKit as they would on macOS. A held key repeats until it is
 * released, the focus leaves or the keymap changes; a modifier does not repeat; dead keys compose; a code point above
 * U+FFFF keeps both halves; a key without a Carbon code does not read as "A"; every input event is stamped with the
 * time since the startup.
 * Headless wlroots and the virtual input of virtual-input.h, which holds a key for as long as the probe likes; the
 * repeat rate and delay are the compositor's (25 a second after 600 ms by default). libSystem only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <mach/mach_time.h>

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
static id app, window, run_mode;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL key-repeat: %s: %s\n", what, why ? why : "");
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
	printf("KEY-REPEAT %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* the clock of -[NSProcessInfo systemUptime] and of event timestamps, read without either */
static double uptime(void)
{
	mach_timebase_info_data_t base;
	mach_timebase_info(&base);
	return (double)mach_absolute_time() * base.numer / base.denom / 1e9;
}

/* the numbers of the kernel, 8 less than in the keymap */
#define KEY_E 18
#define KEY_A 30
#define KEY_APOSTROPHE 40
#define KEY_LEFTSHIFT 42
#define KEY_Z 44
#define KEY_NEXTSONG 163
#define SHIFT_IS_DOWN 1

#define KEYMAP(letter) \
	"xkb_keymap { xkb_keycodes { minimum = 8; maximum = 255;" \
	" <AD03> = 26; <AC01> = 38; <AC11> = 48; <LFSH> = 50; <AB01> = 52; <I171> = 171; };" \
	" xkb_types { include \"complete\" }; xkb_compatibility { include \"complete\" };" \
	" xkb_symbols { key <AD03> { [ e, E ] }; key <AC01> { [ " letter " ] }; key <AC11> { [ dead_acute ] };" \
	" key <LFSH> { [ Shift_L ] }; key <AB01> { [ U1F600 ] }; key <I171> { [ F20 ] }; modifier_map Shift { <LFSH> }; }; };"

static const char first_keymap[] = KEYMAP("a, A");
static const char other_keymap[] = KEYMAP("b, B");

static void use_keymap(const char *text, size_t size)
{
	char path[] = "/tmp/probe-keymap.XXXXXX";
	int file = mkstemp(path);
	if (file < 0 || write(file, text, size) != (ssize_t)size)
		die("no file for the keymap");
	unlink(path);
	union wl_argument args[3];
	args[0].u = 1; /* a text of xkb version 1 */
	args[1].h = file;
	args[2].u = size;
	marshal(virtual_keyboard, 0, 0, 1, 0, args);
	roundtrip(wl);
	close(file);
}

static void key(uint32_t number, int down)
{
	keyboard_request(1, input_time += 10, number, down, 0);
	flush(wl);
}

static void modifiers(uint32_t depressed)
{
	keyboard_request(2, depressed, 0, 0, 0);
	flush(wl);
}

struct seen {
	unsigned long type, flags;
	int repeat;
	unsigned short code;
	unsigned long length, plain_length;
	unsigned short text[4], plain[4];
	double stamp, taken;
};

static struct seen events[2048];
static int count;

#define LEFT_DOWN 1
#define LEFT_UP 2
#define KEY_DOWN 10
#define KEY_UP 11
#define FLAGS_CHANGED 12
#define SCROLL 22

static void copy_string(id string, unsigned long *length, unsigned short *units)
{
	*length = string ? SEND(unsigned long)(string, S("length")) : 0;
	for (unsigned long i = 0; i < *length && i < 4; i++)
		units[i] = SEND(unsigned short, unsigned long)(string, S("characterAtIndex:"), i);
}

static void record(id event)
{
	unsigned long type = SEND(unsigned long)(event, S("type"));
	int of_keyboard = type == KEY_DOWN || type == KEY_UP;
	int of_pointer = (type >= LEFT_DOWN && type <= 7) || type == SCROLL;

	if ((of_keyboard || of_pointer || type == FLAGS_CHANGED) && count < 2048) {
		struct seen *s = &events[count++];
		memset(s, 0, sizeof *s);
		s->type = type;
		s->stamp = SEND(double)(event, S("timestamp"));
		s->taken = uptime();
		s->flags = SEND(unsigned long)(event, S("modifierFlags"));
		if (of_keyboard) {
			s->repeat = SEND(signed char)(event, S("isARepeat"));
			s->code = SEND(unsigned short)(event, S("keyCode"));
			copy_string(SEND(id)(event, S("characters")), &s->length, s->text);
			copy_string(SEND(id)(event, S("charactersIgnoringModifiers")), &s->plain_length, s->plain);
		}
	}
	/* keys are only recorded: no responder of the window takes them */
	if (!of_keyboard)
		SEND(void, id)(app, S("sendEvent:"), event);
}

static void pump(double seconds)
{
	double end = uptime() + seconds;
	do {
		double left = end - uptime();
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"),
			left > 0.05 ? 0.05 : left > 0 ? left : 0);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
			S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
		if (event)
			record(event);
	} while (uptime() < end);
}

/* the index of the next key down at or after `from`, or -1 */
static int down_after(int from)
{
	for (int i = from; i < count; i++)
		if (events[i].type == KEY_DOWN)
			return i;
	return -1;
}

static int downs_after(int from)
{
	int n = 0;
	for (int i = down_after(from); i >= 0; i = down_after(i + 1))
		n++;
	return n;
}

/* every key down from `from` on is a repeat which types `unit` */
static int only_repeats_of(int from, unsigned short unit)
{
	for (int i = down_after(from); i >= 0; i = down_after(i + 1))
		if (!events[i].repeat || events[i].length != 1 || events[i].text[0] != unit)
			return 0;
	return 1;
}

/* a press which is not a repeat and types `unit` */
static int first_is(int from, unsigned short unit)
{
	int i = down_after(from);
	return i >= 0 && !events[i].repeat && events[i].length == 1 && events[i].text[0] == unit;
}

static void dump(const char *of, int from)
{
	for (int i = from; i < count && i < from + 12; i++)
		printf("KEY-REPEAT saw %s: type=%lu repeat=%d code=%u flags=0x%lx length=%lu text=%04x plain=%lu:%04x at=%.3f\n",
			of, events[i].type, events[i].repeat, events[i].code, events[i].flags, events[i].length,
			events[i].text[0], events[i].plain_length, events[i].plain[0], events[i].stamp);
}

static void check(const char *name, int ok, int from)
{
	if (!ok)
		dump(name, from);
	res(name, ok);
}

static int take_key_focus(void)
{
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	for (int i = 0; i < 30; i++) {
		pump(0.1);
		if (SEND(id)(app, S("keyWindow")) == window)
			return 1;
	}
	return 0;
}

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
	use_keymap(first_keymap, sizeof first_keymap);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	double began = uptime();
	Rect frame = { 100, 100, 300, 200 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
		S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
	SEND(void, signed char)(window, S("setAcceptsMouseMovedEvents:"), 1);
	if (!take_key_focus())
		die("the window never got the keyboard");
	pump(0.3);

	/* a held key */
	int from = count;
	key(KEY_A, 1);
	pump(1.2);
	key(KEY_A, 0);
	pump(0.1);
	int first = down_after(from), second = first < 0 ? -1 : down_after(first + 1);
	check("a-held-key-repeats", first_is(from, 'a') && events[first].code == 0 && downs_after(from) >= 4 &&
		only_repeats_of(first + 1, 'a'), from);
	check("the-first-repeat-waits", second >= 0 && events[second].stamp - events[first].stamp >= 0.15, from);
	pump(0.7);
	/* counted from the key up itself: a slow machine may read the release late */
	int released = from;
	while (released < count && events[released].type != KEY_UP)
		released++;
	check("no-repeat-after-release", released < count && downs_after(released) == 0, from);

	/* a modifier alone */
	from = count;
	key(KEY_LEFTSHIFT, 1);
	modifiers(SHIFT_IS_DOWN);
	pump(1.2);
	key(KEY_LEFTSHIFT, 0);
	modifiers(0);
	pump(0.2);
	int changes = 0;
	for (int i = from; i < count; i++)
		changes += events[i].type == FLAGS_CHANGED;
	/* its press and its release change the flags, and it types no key */
	check("a-modifier-does-not-repeat", changes == 2 && downs_after(from) == 0, from);

	/* a modifier pressed while another key repeats */
	from = count;
	key(KEY_A, 1);
	pump(0.9);
	key(KEY_LEFTSHIFT, 1);
	modifiers(SHIFT_IS_DOWN);
	pump(0.1);
	int shifted = count;
	pump(0.4);
	check("a-modifier-changes-what-repeats", downs_after(shifted) >= 3 && only_repeats_of(shifted, 'A') &&
		(events[down_after(shifted)].flags & (1UL << 17)), shifted);
	key(KEY_A, 0);
	key(KEY_LEFTSHIFT, 0);
	modifiers(0);
	pump(0.3);

	/* another key takes over, and only its own release ends it */
	key(KEY_A, 1);
	pump(0.9);
	from = count;
	key(KEY_E, 1);
	pump(0.9);
	first = down_after(from);
	check("another-key-takes-over", first_is(from, 'e') && downs_after(from) >= 3 &&
		only_repeats_of(first + 1, 'e'), from);
	key(KEY_A, 0);
	pump(0.1);
	int other_gone = count;
	pump(0.4);
	check("the-release-of-another-key-changes-nothing", downs_after(other_gone) >= 3 &&
		only_repeats_of(other_gone, 'e'), other_gone);
	key(KEY_E, 0);
	pump(0.3);

	/* the focus leaves with a key and a modifier held: the releases go to nobody */
	key(KEY_A, 1);
	modifiers(SHIFT_IS_DOWN);
	pump(0.9);
	SEND(void, id)(window, S("orderOut:"), 0);
	pump(0.2);
	from = count;
	pump(0.7);
	check("leaving-ends-the-repeat", downs_after(from) == 0, from);
	/* no leave has come, so the keyboard is still on the surface: what is held down stays held */
	check("hiding-keeps-a-held-modifier",
		(SEND(unsigned long)(C("NSEvent"), S("modifierFlags")) & (1UL << 17)) != 0, from);
	/* on macOS an application stays active without a window, and what is typed then is for its menus */
	res("the-application-stays-active", SEND(signed char)(app, S("isActive")) != 0);
	from = count;
	key(KEY_E, 1);
	pump(0.9);
	key(KEY_E, 0);
	pump(0.1);
	check("a-key-does-not-repeat-with-no-window", downs_after(from) <= 1, from);
	key(KEY_A, 0);
	modifiers(0);
	pump(0.2);
	if (!take_key_focus())
		die("the window did not get the keyboard back");
	pump(0.3);
	from = count;
	key(KEY_A, 1);
	pump(0.1);
	key(KEY_A, 0);
	pump(0.2);
	check("the-same-key-after-leaving-is-new", first_is(from, 'a'), from);

	/* a new keymap under a held key */
	key(KEY_A, 1);
	pump(0.9);
	use_keymap(other_keymap, sizeof other_keymap);
	pump(0.2);
	from = count;
	pump(0.7);
	check("a-new-keymap-ends-the-repeat", downs_after(from) == 0, from);
	key(KEY_A, 0);
	pump(0.2);
	use_keymap(first_keymap, sizeof first_keymap);
	pump(0.3);

	/* a key the Carbon table does not name */
	from = count;
	key(KEY_NEXTSONG, 1);
	pump(0.1);
	key(KEY_NEXTSONG, 0);
	pump(0.2);
	first = down_after(from);
	check("an-unnamed-key-is-not-the-a-key", first >= 0 && events[first].code == 0xff, from);

	/* a dead key, alone and with Shift in the middle */
	from = count;
	key(KEY_APOSTROPHE, 1);
	pump(0.9);
	key(KEY_APOSTROPHE, 0);
	pump(0.2);
	first = down_after(from);
	check("a-dead-key-types-nothing", first >= 0 && events[first].length == 0 && downs_after(from) == 1, from);
	from = count;
	key(KEY_E, 1);
	pump(0.1);
	key(KEY_E, 0);
	pump(0.2);
	check("a-dead-key-composes", first_is(from, 0xe9), from);
	key(KEY_APOSTROPHE, 1);
	key(KEY_APOSTROPHE, 0);
	key(KEY_LEFTSHIFT, 1);
	modifiers(SHIFT_IS_DOWN);
	pump(0.2);
	from = count;
	key(KEY_E, 1);
	pump(0.1);
	key(KEY_E, 0);
	key(KEY_LEFTSHIFT, 0);
	modifiers(0);
	pump(0.2);
	check("a-modifier-keeps-the-dead-key", first_is(from, 0xc9), from);
	key(KEY_APOSTROPHE, 1);
	key(KEY_APOSTROPHE, 0);
	pump(0.2);
	SEND(void, id)(window, S("orderOut:"), 0);
	pump(0.3);
	if (!take_key_focus())
		die("the window did not get the keyboard back");
	pump(0.3);
	from = count;
	key(KEY_E, 1);
	pump(0.1);
	key(KEY_E, 0);
	pump(0.2);
	check("leaving-forgets-the-dead-key", first_is(from, 'e'), from);

	/* U+1F600 is two UTF-16 units */
	from = count;
	key(KEY_Z, 1);
	pump(0.1);
	key(KEY_Z, 0);
	pump(0.2);
	first = down_after(from);
	check("a-code-point-above-ffff-types-whole", first >= 0 && events[first].length == 2 &&
		events[first].text[0] == 0xd83d && events[first].text[1] == 0xde00, from);
	check("a-code-point-above-ffff-ignoring-modifiers", first >= 0 && events[first].plain_length == 2 &&
		events[first].plain[0] == 0xd83d && events[first].plain[1] == 0xde00, from);

	/* the pointer: the only window fills the output, so its middle is inside */
	from = count;
	move_pointer(400, 400);
	pump(0.2);
	move_pointer(500, 500);
	pump(0.2);
	union wl_argument args[3];
	for (int down = 1; down >= 0; down--) {
		args[0].u = input_time += 10;
		args[1].u = 0x110; /* the left button */
		args[2].u = down;
		marshal(virtual_pointer, 2, 0, 1, 0, args);
		marshal(virtual_pointer, 4, 0, 1, 0, args);
		flush(wl);
		pump(0.2);
	}
	args[0].u = input_time += 10;
	args[1].u = 0; /* the vertical axis */
	args[2].i = 10 * 256;
	marshal(virtual_pointer, 3, 0, 1, 0, args);
	marshal(virtual_pointer, 4, 0, 1, 0, args);
	flush(wl);
	pump(0.3);
	int pressed = 0, lifted = 0, scrolled = 0;
	for (int i = from; i < count; i++) {
		pressed += events[i].type == LEFT_DOWN;
		lifted += events[i].type == LEFT_UP;
		scrolled += events[i].type == SCROLL;
	}
	check("the-pointer-was-heard", pressed && lifted && scrolled, from);

	/* every event so far: the time since the startup, no earlier than the probe's window and no later than its reading,
	 * and never backwards */
	int wrong = -1;
	double last = 0;
	for (int i = 0; i < count && wrong < 0; i++) {
		if (events[i].stamp < began - 0.5 || events[i].stamp > events[i].taken + 0.5 || events[i].stamp < last)
			wrong = i;
		last = events[i].stamp;
	}
	if (wrong >= 0)
		printf("KEY-REPEAT time: probe began at %.3f, event %d is stamped %.3f and was taken at %.3f\n", began, wrong,
			events[wrong].stamp, events[wrong].taken);
	res("events-are-stamped-with-the-uptime", count > 0 && wrong < 0);
	id info = SEND(id)(C("NSProcessInfo"), S("processInfo"));
	double before = uptime(), answer = SEND(double)(info, S("systemUptime")), after = uptime();
	if (answer < before - 0.5 || answer > after + 0.5)
		printf("KEY-REPEAT time: systemUptime says %.3f, the clock says %.3f\n", answer, before);
	res("system-uptime-is-the-time-since-startup", answer >= before - 0.5 && answer <= after + 0.5);

	/* last: the window goes away under a held key */
	if (!take_key_focus())
		die("the window lost the keyboard");
	key(KEY_A, 1);
	pump(0.9);
	SEND(void)(window, S("close"));
	pump(0.2);
	from = count;
	pump(0.7);
	check("closing-the-window-ends-the-repeat", downs_after(from) == 0, from);
	key(KEY_A, 0);
	pump(0.2);

	if (failed)
		printf("PROBE-FAIL key-repeat: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK key-repeat: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
