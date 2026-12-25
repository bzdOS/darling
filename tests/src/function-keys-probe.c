/* function-keys-probe: keys which type no text, and modifier keys, reach AppKit as they do on macOS. Cursor, editing
 * and function keys carry their NS...FunctionKey characters and the function and numeric pad flags; Delete, Enter and
 * Shift+Tab their control characters; each modifier posts NSFlagsChanged with the key code of its side, and
 * +[NSEvent modifierFlags] is the state now; the repeat settings are the compositor's; buttons, menus and text views
 * take what the keys give. A dead key stands for its accent and composes nothing when it is a shortcut; Caps Lock is
 * not in charactersIgnoringModifiers.
 * Headless wlroots and the virtual input of virtual-input.h, with a German layout on an ISO keyboard whose right Alt is
 * AltGr. No key is pressed while the left Alt is down: sway binds chords of it. libSystem only. */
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
	printf("PROBE-FAIL function-keys: %s: %s\n", what, why ? why : "");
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
	printf("FUNCTION-KEYS %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static double uptime(void)
{
	mach_timebase_info_data_t base;
	mach_timebase_info(&base);
	return (double)mach_absolute_time() * base.numer / base.denom / 1e9;
}

/* the modifiers of the keymap, as the compositor is told them */
#define SHIFT 1
#define LOCK 2
#define CONTROL 4
#define ALT 8
#define NUM_LOCK 16
#define SUPER 64
#define LEVEL3 128

static const char keymap[] =
	"xkb_keymap { xkb_keycodes { include \"evdev+aliases(qwerty)\" }; xkb_types { include \"complete\" };"
	" xkb_compatibility { include \"complete\" };"
	" xkb_symbols { include \"pc+de+inet(evdev)+level3(ralt_switch)\" }; };";

static void use_keymap(void)
{
	char path[] = "/tmp/probe-keymap.XXXXXX";
	int file = mkstemp(path);
	if (file < 0 || write(file, keymap, sizeof keymap) != (ssize_t)sizeof keymap)
		die("no file for the keymap");
	unlink(path);
	union wl_argument args[3];
	args[0].u = 1; /* a text of xkb version 1 */
	args[1].h = file;
	args[2].u = sizeof keymap;
	marshal(virtual_keyboard, 0, 0, 1, 0, args);
	roundtrip(wl);
	close(file);
}

/* a key by the number of the kernel */
static void key(uint32_t number, int down)
{
	keyboard_request(1, input_time += 10, number, down, 0);
	flush(wl);
}

static void modifiers(uint32_t depressed, uint32_t locked)
{
	keyboard_request(2, depressed, 0, locked, 0);
	flush(wl);
}

#define EVENT_DOWN 10
#define EVENT_UP 11
#define EVENT_FLAGS 12

#define CAPS_FLAG (1UL << 16)
#define SHIFT_FLAG (1UL << 17)
#define CONTROL_FLAG (1UL << 18)
#define OPTION_FLAG (1UL << 19)
#define COMMAND_FLAG (1UL << 20)
#define PAD_FLAG (1UL << 21)
#define FUNCTION_FLAG (1UL << 23)

struct seen {
	unsigned long type, flags;
	long window;
	int repeat;
	unsigned short code;
	unsigned long length, plain_length;
	unsigned short text, plain;
	id event;
};

static struct seen events[1024];
static int count;

static void copy_string(id string, unsigned long *length, unsigned short *unit)
{
	*length = string ? SEND(unsigned long)(string, S("length")) : 0;
	*unit = *length ? SEND(unsigned short, unsigned long)(string, S("characterAtIndex:"), 0) : 0;
}

static void record(id event)
{
	unsigned long type = SEND(unsigned long)(event, S("type"));
	int of_key = type == EVENT_DOWN || type == EVENT_UP;

	if ((of_key || type == EVENT_FLAGS) && count < 1024) {
		struct seen *s = &events[count++];
		memset(s, 0, sizeof *s);
		s->type = type;
		s->flags = SEND(unsigned long)(event, S("modifierFlags"));
		s->window = SEND(long)(event, S("windowNumber"));
		s->code = SEND(unsigned short)(event, S("keyCode"));
		s->event = SEND(id)(event, S("retain"));
		if (of_key) {
			s->repeat = SEND(signed char)(event, S("isARepeat"));
			copy_string(SEND(id)(event, S("characters")), &s->length, &s->text);
			copy_string(SEND(id)(event, S("charactersIgnoringModifiers")), &s->plain_length, &s->plain);
		}
	}
	/* keys are only recorded: no responder of the window takes them */
	if (!of_key)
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

/* until `want` events are recorded, or 3 seconds pass on a slow machine; then a little more, for one too many */
static void await(int want)
{
	double end = uptime() + 3;
	while (count < want && uptime() < end)
		pump(0.02);
	pump(0.1);
}

static void dump(const char *of, int from)
{
	for (int i = from; i < count && i < from + 8; i++)
		printf("FUNCTION-KEYS saw %s: type=%lu code=0x%02x flags=0x%lx repeat=%d text=%lu:%04x plain=%lu:%04x\n", of,
			events[i].type, events[i].code, events[i].flags, events[i].repeat, events[i].length, events[i].text,
			events[i].plain_length, events[i].plain);
	if (from >= count)
		printf("FUNCTION-KEYS saw %s: nothing\n", of);
}

static void check(const char *name, int ok, int from)
{
	if (!ok)
		dump(name, from);
	res(name, ok);
}

static unsigned long flags_now(void)
{
	return SEND(unsigned long)(C("NSEvent"), S("modifierFlags"));
}

/* until +[NSEvent modifierFlags] is `flags`, or 3 seconds pass */
static int flags_become(unsigned long flags)
{
	double end = uptime() + 3;
	while (flags_now() != flags && uptime() < end)
		pump(0.02);
	return flags_now() == flags;
}

static void tap(uint32_t number)
{
	int from = count;
	key(number, 1);
	key(number, 0);
	await(from + 2);
}

struct special {
	uint32_t number;
	unsigned short unit;
	unsigned long flags;
	unsigned short code;
};

/* a tap of each key gives its character both ways, the function and keypad flags and the Carbon key code */
static void reads_as(const char *name, const struct special *rows, int rows_count)
{
	int ok = 1, start = count;
	for (int i = 0; i < rows_count; i++) {
		int from = count;
		tap(rows[i].number);
		for (int up = 0; up < 2; up++) {
			const struct seen *s = from + up < count ? &events[from + up] : 0;
			if (!s || s->type != (up ? EVENT_UP : EVENT_DOWN) || s->length != 1 || s->text != rows[i].unit ||
				s->plain_length != 1 || s->plain != rows[i].unit ||
				(s->flags & (PAD_FLAG | FUNCTION_FLAG)) != rows[i].flags || s->code != rows[i].code) {
				printf("FUNCTION-KEYS %s: key %u %s: text=%04x plain=%04x flags=0x%lx code=0x%02x\n", name,
					rows[i].number, up ? "up" : "down", s ? s->text : 0, s ? s->plain : 0, s ? s->flags : 0,
					s ? s->code : 0);
				ok = 0;
			}
		}
	}
	check(name, ok, start);
}
#define ROWS(name, ...) do { static const struct special r[] = { __VA_ARGS__ }; \
	reads_as(name, r, sizeof r / sizeof r[0]); } while (0)

#define F FUNCTION_FLAG
#define N PAD_FLAG

struct modifier {
	uint32_t number, mask;
	unsigned long flags; /* the independent flag and the device bit of the side */
	unsigned short code;
};

/* one NSFlagsChanged from `from` on, for this window, with this key code and these flags */
static int one_change(int from, unsigned short code, unsigned long flags)
{
	return count == from + 1 && events[from].type == EVENT_FLAGS && events[from].code == code &&
		events[from].flags == flags && events[from].window == SEND(long)(window, S("windowNumber"));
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

/* the recorded key down of a tap */
static id tapped(uint32_t number)
{
	int from = count;
	tap(number);
	if (from >= count || events[from].type != EVENT_DOWN)
		die("a key for the controls was not heard");
	return events[from].event;
}

static id string(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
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
	use_keymap();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	Rect frame = { 100, 100, 300, 200 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
		S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
	if (!take_key_focus())
		die("the window never got the keyboard");
	modifiers(0, 0);
	pump(0.5);

	double delay = SEND(double)(C("NSEvent"), S("keyRepeatDelay"));
	double interval = SEND(double)(C("NSEvent"), S("keyRepeatInterval"));
	if (delay < 0.599 || delay > 0.601 || interval < 0.0399 || interval > 0.0401)
		printf("FUNCTION-KEYS repeat settings: delay %f interval %f\n", delay, interval);
	/* sway's own: 25 a second after 600 ms */
	res("the-repeat-settings-are-the-compositors",
		delay > 0.599 && delay < 0.601 && interval > 0.0399 && interval < 0.0401);

	ROWS("arrows-are-function-keys-of-the-pad", { 103, 0xF700, F | N, 0x7E }, { 108, 0xF701, F | N, 0x7D },
		{ 105, 0xF702, F | N, 0x7B }, { 106, 0xF703, F | N, 0x7C });
	ROWS("navigation-keys-are-function-keys", { 102, 0xF729, F, 0x73 }, { 107, 0xF72B, F, 0x77 },
		{ 104, 0xF72C, F, 0x74 }, { 109, 0xF72D, F, 0x79 }, { 111, 0xF728, F, 0x75 }, { 110, 0xF727, F, 0x72 });
	ROWS("f-keys", { 59, 0xF704, F, 0x7A }, { 68, 0xF70D, F, 0x6D }, { 87, 0xF70E, F, 0x67 }, { 88, 0xF70F, F, 0x6F });
	ROWS("menu-help-print-and-pause", { 127, 0xF735, F, 0x6E }, { 138, 0xF746, F, 0x72 }, { 99, 0xF72E, F, 0x69 },
		{ 70, 0xF72F, F, 0x6B }, { 119, 0xF730, F, 0x71 });
	ROWS("editing-keys-type-what-macos-types", { 14, 0x7F, 0, 0x33 }, { 15, 0x09, 0, 0x30 }, { 28, 0x0D, 0, 0x24 },
		{ 1, 0x1B, 0, 0x35 });
	ROWS("keypad-keys-say-so", { 96, 0x03, N, 0x4C }, { 69, 0xF739, F | N, 0x47 }, { 71, 0xF729, F | N, 0x59 },
		{ 98, '/', N, 0x4B });
	modifiers(0, NUM_LOCK);
	ROWS("keypad-digits-with-num-lock", { 71, '7', N, 0x59 });
	modifiers(0, 0);
	ROWS("the-iso-key-has-its-own-code", { 86, '<', 0, 0x0A });
	ROWS("a-letter-is-neither", { 30, 'a', 0, 0x00 });

	int from = count;
	key(42, 1);
	modifiers(SHIFT, 0);
	key(15, 1);
	key(15, 0);
	key(42, 0);
	modifiers(0, 0);
	await(from + 4);
	check("shift-tab-is-a-backtab", from + 1 < count && events[from + 1].type == EVENT_DOWN &&
		events[from + 1].text == 0x19 && events[from + 1].plain == 0x19, from);

	from = count;
	key(105, 1);
	pump(1.0);
	await(from + 5); /* the press and at least three repeats */
	key(105, 0);
	pump(0.3);
	int repeats = 0, as_arrows = 1;
	for (int i = from; i < count; i++) {
		if (events[i].type != EVENT_DOWN || !events[i].repeat)
			continue;
		repeats++;
		as_arrows = as_arrows && events[i].text == 0xF702 && (events[i].flags & (F | N)) == (F | N);
	}
	check("a-held-arrow-repeats-as-an-arrow", repeats >= 3 && as_arrows, from);

	static const struct modifier keys[] = {
		{ 42, SHIFT, SHIFT_FLAG | 0x0002, 0x38 }, { 54, SHIFT, SHIFT_FLAG | 0x0004, 0x3C },
		{ 29, CONTROL, CONTROL_FLAG | 0x0001, 0x3B }, { 97, CONTROL, CONTROL_FLAG | 0x2000, 0x3E },
		{ 56, ALT, OPTION_FLAG | 0x0020, 0x3A }, { 100, LEVEL3, OPTION_FLAG | 0x0040, 0x3D },
		{ 125, SUPER, COMMAND_FLAG | 0x0008, 0x37 }, { 126, SUPER, COMMAND_FLAG | 0x0010, 0x36 },
	};
	int presses = 1, releases = 1, state = 1, typed = 0, start = count, wrong = -1;
	for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
		from = count;
		key(keys[i].number, 1);
		modifiers(keys[i].mask, 0);
		await(from + 1);
		if (!one_change(from, keys[i].code, keys[i].flags))
			presses = 0, wrong = wrong < 0 ? from : wrong;
		state = state && flags_now() == keys[i].flags;
		from = count;
		key(keys[i].number, 0);
		modifiers(0, 0);
		await(from + 1);
		if (!one_change(from, keys[i].code, 0))
			releases = 0, wrong = wrong < 0 ? from : wrong;
		state = state && flags_now() == 0;
	}
	for (int i = start; i < count; i++)
		typed += events[i].type != EVENT_FLAGS;
	check("each-modifier-press-is-a-flags-change", presses, wrong < 0 ? start : wrong);
	check("each-modifier-release-is-a-flags-change", releases, wrong < 0 ? start : wrong);
	check("the-modifier-flags-are-the-state-now", state, start);
	check("modifier-keys-type-nothing", !typed, start);

	from = count;
	key(42, 1);
	modifiers(SHIFT, 0);
	key(54, 1);
	await(from + 2);
	from = count;
	key(42, 0);
	await(from + 1);
	check("a-released-shift-leaves-the-other", one_change(from, 0x38, SHIFT_FLAG | 0x0004), from);
	key(54, 0);
	modifiers(0, 0);
	await(from + 2);

	from = count;
	key(58, 1);
	modifiers(0, LOCK);
	key(58, 0);
	await(from + 1);
	int on = one_change(from, 0x39, CAPS_FLAG) && flags_now() == CAPS_FLAG;
	check("caps-lock-on-is-a-flags-change", on, from);
	from = count;
	key(58, 1);
	key(58, 0);
	modifiers(0, 0);
	await(from + 1);
	check("caps-lock-off-is-a-flags-change", one_change(from, 0x39, 0) && flags_now() == 0, from);

	from = count;
	key(100, 1);
	modifiers(LEVEL3, 0);
	key(16, 1);
	key(16, 0);
	key(100, 0);
	modifiers(0, 0);
	await(from + 4);
	int q = from + 1;
	int at = q < count && events[q].type == EVENT_DOWN && events[q].length == 1 && events[q].text == '@' &&
		events[q].flags == (OPTION_FLAG | 0x0040) && events[q].code == 0x0C;
	check("altgr-types-the-third-level", at, from);
	check("altgr-is-not-in-characters-ignoring-modifiers", at && events[q].plain == 'q', from);
	id third = at ? events[q].event : 0;

	/* German dead keys: 41 is the circumflex, 13 the acute */
	from = count;
	tap(41);
	check("a-dead-key-says-its-accent-ignoring-modifiers", from < count && events[from].type == EVENT_DOWN &&
		!events[from].length && events[from].plain_length == 1 && events[from].plain == '^', from);
	tap(30); /* ends the sequence */

	from = count;
	key(125, 1);
	modifiers(SUPER, 0);
	key(41, 1);
	key(41, 0);
	key(125, 0);
	modifiers(0, 0);
	await(from + 4);
	check("a-dead-key-with-command-is-a-shortcut", from + 1 < count && events[from + 1].type == EVENT_DOWN &&
		events[from + 1].length == 1 && events[from + 1].text == '^' && events[from + 1].plain == '^' &&
		(events[from + 1].flags & COMMAND_FLAG), from);
	from = count;
	tap(30);
	check("and-starts-no-sequence", from < count && events[from].length == 1 && events[from].text == 'a', from);

	key(29, 1);
	modifiers(CONTROL, 0);
	key(13, 1);
	key(13, 0);
	key(29, 0);
	modifiers(0, 0);
	pump(0.3);
	from = count;
	tap(18);
	check("a-dead-key-with-control-starts-no-sequence",
		from < count && events[from].length == 1 && events[from].text == 'e', from);

	tap(41);
	from = count;
	key(125, 1);
	modifiers(SUPER, 0);
	key(46, 1);
	key(46, 0);
	key(125, 0);
	modifiers(0, 0);
	await(from + 4);
	from = count;
	tap(30);
	check("a-shortcut-keeps-a-started-sequence",
		from < count && events[from].length == 1 && events[from].text == 0x00E2, from);

	/* the keys xkeyboard-config names by XF86 symbols */
	ROWS("f13-to-f20-go-by-the-key", { 183, 0xF710, F, 0x69 }, { 184, 0xF711, F, 0x6B }, { 185, 0xF712, F, 0x71 },
		{ 186, 0xF713, F, 0x6A }, { 187, 0xF714, F, 0x40 }, { 188, 0xF715, F, 0x4F }, { 189, 0xF716, F, 0x50 },
		{ 190, 0xF717, F, 0x5A });

	from = count;
	modifiers(0, LOCK);
	await(from + 1);
	from = count;
	tap(46);
	check("caps-lock-types-capitals-but-not-ignoring-modifiers",
		from < count && events[from].text == 'C' && events[from].plain == 'c', from);
	from = count;
	key(125, 1);
	modifiers(SUPER, LOCK);
	key(46, 1);
	key(46, 0);
	key(125, 0);
	modifiers(0, LOCK);
	await(from + 4);
	check("command-with-caps-lock-ignores-the-lock", from + 1 < count && events[from + 1].plain == 'c' &&
		(events[from + 1].flags & (COMMAND_FLAG | CAPS_FLAG)) == (COMMAND_FLAG | CAPS_FLAG), from);
	modifiers(0, 0);
	pump(0.3);

	/* a modifier held while the focus is away and back: the keyboard tells what is held when it comes */
	from = count;
	key(42, 1);
	modifiers(SHIFT, 0);
	await(from + 1);
	SEND(void, id)(window, S("orderOut:"), 0);
	pump(0.5);
	res("hiding-the-window-keeps-the-modifier", flags_now() == (SHIFT_FLAG | 0x0002));
	if (!take_key_focus())
		die("the window did not get the keyboard back");
	int held = flags_become(SHIFT_FLAG | 0x0002);
	if (!held)
		printf("FUNCTION-KEYS flags after the focus came back: 0x%lx\n", flags_now());
	res("a-held-modifier-comes-back-with-the-focus", held);
	pump(0.2);
	from = count;
	key(42, 0);
	modifiers(0, 0);
	await(from + 1);
	check("and-its-release-is-told", one_change(from, 0x38, 0), from);

	/* controls take what the keys give */
	id enter = tapped(96), backspace = tapped(14), arrow = tapped(105), letter = tapped(30);
	Rect small = { 0, 0, 100, 30 };
	id button = SEND(id, Rect)(SEND(id)(C("NSButton"), S("alloc")), S("initWithFrame:"), small);
	SEND(void, id)(button, S("setKeyEquivalent:"), string("\r"));
	res("a-default-button-takes-the-keypad-enter",
		SEND(signed char, id)(button, S("performKeyEquivalent:"), enter) != 0);
	res("and-not-backspace", SEND(signed char, id)(button, S("performKeyEquivalent:"), backspace) == 0);

	id menu = SEND(id, id)(SEND(id)(C("NSMenu"), S("alloc")), S("initWithTitle:"), string("menu"));
	SEND(void, signed char)(menu, S("setAutoenablesItems:"), 0);
	id item = SEND(id, id, SEL, id)(menu, S("addItemWithTitle:action:keyEquivalent:"), string("item"),
		S("description"), string("\b"));
	SEND(void, unsigned long)(item, S("setKeyEquivalentModifierMask:"), 0);
	SEND(void, id)(item, S("setTarget:"), item);
	res("a-menu-item-takes-backspace", SEND(signed char, id)(menu, S("performKeyEquivalent:"), backspace) != 0);

	Rect whole = { 0, 0, 300, 100 };
	id text = SEND(id, Rect)(SEND(id)(C("NSTextView"), S("alloc")), S("initWithFrame:"), whole);
	SEND(void, id)(SEND(id)(window, S("contentView")), S("addSubview:"), text);
	SEND(void, id)(text, S("keyDown:"), arrow);
	SEND(void, id)(text, S("keyDown:"), backspace);
	unsigned long length = SEND(unsigned long)(SEND(id)(text, S("string")), S("length"));
	if (length)
		printf("FUNCTION-KEYS the text view holds %lu after an arrow and backspace\n", length);
	res("function-keys-type-nothing-into-text", length == 0);
	SEND(void, id)(text, S("keyDown:"), letter);
	length = SEND(unsigned long)(SEND(id)(text, S("string")), S("length"));
	res("a-letter-types-into-text", length == 1);
	/* AltGr is Option to AppKit, and no key binding may take the character of its key */
	SEND(void, id)(text, S("setString:"), string(""));
	if (third)
		SEND(void, id)(text, S("keyDown:"), third);
	res("the-third-level-types-into-text",
		third && SEND(signed char, id)(SEND(id)(text, S("string")), S("isEqualToString:"), string("@")) != 0);

	if (failed)
		printf("PROBE-FAIL function-keys: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK function-keys: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
