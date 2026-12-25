/* key-bindings-probe: the editing keys change the text and the selection of a text field and of a text view as they do
 * on macOS, AppKit finds the resources it asks its own bundle for, Escape asks for cancelOperation:, the open and save
 * panels, made from those resources, answer their caller and are freed, and Shift with an arrow keeps inside the text
 * after a selection which was not the one asked for. The key events are built as the window backend
 * builds them (function-keys-probe holds the backend to that), so no chord can be taken by the compositor on the way.
 * Needs a compositor: a text view asks the display for its cursor and its colors. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "KEY-BINDINGS <case> ok|FAIL" and then "PROBE-OK key-bindings: N cases" or
 * "PROBE-FAIL key-bindings: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { Point at; Size size; } Rect;
typedef struct { unsigned long at, length; } Range;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static id window, field, view;
static char probe_dir[128] = "/tmp/key-bindings-probe.XXXXXX";
static char path_old[256], path_new[256], path_named[256], path_spare[256], path_pick[256];

static double now_seconds(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return (double) tv.tv_sec + (double) tv.tv_usec / 1000000.0;
}

static char *at(char *buf, size_t size, const char *name)
{
	snprintf(buf, size, "%s/%s", probe_dir, name);
	return buf;
}

static void rm_probe(const char *name)
{
	char path[256];
	remove(at(path, sizeof(path), name));
}
static void *(*push_pool)(void);
static void (*pop_pool)(void *);

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL key-bindings: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void res(const char *name, int ok)
{
	printf("KEY-BINDINGS %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static id string(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

#define SHIFT (1UL << 17)
#define CONTROL (1UL << 18)
#define OPTION (1UL << 19)
#define COMMAND (1UL << 20)
#define PAD (1UL << 21)
#define FUNCTION (1UL << 23)

/* what one key gives: characters, charactersIgnoringModifiers, modifier flags, key code */
struct key {
	unsigned short text, plain;
	unsigned long flags;
	unsigned short code;
};

#define ARROW(unit, code) { unit, unit, FUNCTION | PAD, code }
#define NAVIGATION(unit, code) { unit, unit, FUNCTION, code }
#define WITH(key, mask) { key.text, key.plain, key.flags | (mask), key.code }

#define UP_ { 0xF700, 0xF700, FUNCTION | PAD, 0x7E }
#define DOWN_ { 0xF701, 0xF701, FUNCTION | PAD, 0x7D }
#define LEFT_ { 0xF702, 0xF702, FUNCTION | PAD, 0x7B }
#define RIGHT_ { 0xF703, 0xF703, FUNCTION | PAD, 0x7C }
#define HOME_ { 0xF729, 0xF729, FUNCTION, 0x73 }
#define END_ { 0xF72B, 0xF72B, FUNCTION, 0x77 }
#define DELETE_ { 0xF728, 0xF728, FUNCTION, 0x75 }
#define BACKSPACE_ { 0x7F, 0x7F, 0, 0x33 }
#define RETURN_ { 0x0D, 0x0D, 0, 0x24 }

#define SHIFT_UP { 0xF700, 0xF700, FUNCTION | PAD | SHIFT, 0x7E }
#define SHIFT_DOWN { 0xF701, 0xF701, FUNCTION | PAD | SHIFT, 0x7D }
#define SHIFT_LEFT { 0xF702, 0xF702, FUNCTION | PAD | SHIFT, 0x7B }
#define SHIFT_RIGHT { 0xF703, 0xF703, FUNCTION | PAD | SHIFT, 0x7C }
#define SHIFT_HOME { 0xF729, 0xF729, FUNCTION | SHIFT, 0x73 }
#define SHIFT_END { 0xF72B, 0xF72B, FUNCTION | SHIFT, 0x77 }
#define OPTION_LEFT { 0xF702, 0xF702, FUNCTION | PAD | OPTION, 0x7B }
#define OPTION_RIGHT { 0xF703, 0xF703, FUNCTION | PAD | OPTION, 0x7C }
#define OPTION_BACKSPACE { 0x7F, 0x7F, OPTION, 0x33 }
#define COMMAND_UP { 0xF700, 0xF700, FUNCTION | PAD | COMMAND, 0x7E }
#define COMMAND_DOWN { 0xF701, 0xF701, FUNCTION | PAD | COMMAND, 0x7D }
#define COMMAND_LEFT { 0xF702, 0xF702, FUNCTION | PAD | COMMAND, 0x7B }
#define COMMAND_RIGHT { 0xF703, 0xF703, FUNCTION | PAD | COMMAND, 0x7C }
#define COMMAND_BACKSPACE { 0x7F, 0x7F, COMMAND, 0x33 }
#define COMMAND_A { 'a', 'a', COMMAND, 0x00 }
#define CONTROL_A { 0x01, 'a', CONTROL, 0x00 }
#define CONTROL_E { 0x05, 'e', CONTROL, 0x0E }
#define CONTROL_K { 0x0B, 'k', CONTROL, 0x28 }
#define CONTROL_L { 0x0C, 'l', CONTROL, 0x25 }
#define CONTROL_O { 0x0F, 'o', CONTROL, 0x1F }
#define CONTROL_T { 0x14, 't', CONTROL, 0x11 }
#define ESCAPE_ { 0x1B, 0x1B, 0, 0x35 }

static id event(struct key key)
{
	id text = SEND(id, const unsigned short *, unsigned long)(C("NSString"), S("stringWithCharacters:length:"),
	    &key.text, 1);
	id plain = SEND(id, const unsigned short *, unsigned long)(C("NSString"), S("stringWithCharacters:length:"),
	    &key.plain, 1);
	return SEND(id, unsigned long, Point, unsigned long, double, long, id, id, id, signed char, unsigned short)(
	    C("NSEvent"), S("keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:characters:"
	    "charactersIgnoringModifiers:isARepeat:keyCode:"), 10 /* NSKeyDown */, (Point){ 0, 0 }, key.flags, 0.0,
	    SEND(long)(window, S("windowNumber")), NULL, text, plain, 0, key.code);
}

struct edit {
	const char *name;
	const char *text;
	unsigned long at, length; /* the selection before */
	struct key keys[2];
	const char *after;        /* NULL: the text stays */
	unsigned long to, size;   /* the selection after */
};

/* a text field edits through the field editor of its window, a text view takes the keys itself */
static void edits(const char *where, id target, const struct edit *rows, int count)
{
	for (int i = 0; i < count; i++) {
		const struct edit *e = &rows[i];
		const char *after = e->after ? e->after : e->text;
		char name[96];

		SEND(void, id)(target, S("setString:"), string(e->text));
		SEND(void, Range)(target, S("setSelectedRange:"), (Range){ e->at, 0 });
		SEND(void, Range)(target, S("setSelectedRange:"), (Range){ e->at, e->length });
		for (int k = 0; k < 2 && e->keys[k].text; k++)
			SEND(void, id)(target, S("keyDown:"), event(e->keys[k]));
		const char *got = SEND(const char *)(SEND(id)(target, S("string")), S("UTF8String"));
		Range selected = SEND(Range)(target, S("selectedRange"));
		int ok = got && !strcmp(got, after) && selected.at == e->to && selected.length == e->size;
		if (!ok)
			printf("KEY-BINDINGS %s-%s: text \"%s\" selection %lu+%lu, expected \"%s\" %lu+%lu\n", where, e->name,
			    got ? got : "(none)", selected.at, selected.length, after, e->to, e->size);
		snprintf(name, sizeof name, "%s-%s", where, e->name);
		res(name, ok);
	}
}
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

#define LINE "hello world" /* 11 */

static const struct edit in_a_field[] = {
	{ "left", LINE, 11, 0, { LEFT_ }, 0, 10, 0 },
	{ "right", LINE, 0, 0, { RIGHT_ }, 0, 1, 0 },
	{ "left-stops-at-the-start", LINE, 0, 0, { LEFT_ }, 0, 0, 0 },
	{ "right-stops-at-the-end", LINE, 11, 0, { RIGHT_ }, 0, 11, 0 },
	{ "left-collapses-a-selection", LINE, 2, 3, { LEFT_ }, 0, 2, 0 },
	{ "right-collapses-a-selection", LINE, 2, 3, { RIGHT_ }, 0, 5, 0 },
	{ "backspace", LINE, 5, 0, { BACKSPACE_ }, "hell world", 4, 0 },
	{ "backspace-at-the-start", LINE, 0, 0, { BACKSPACE_ }, 0, 0, 0 },
	{ "backspace-takes-a-selection", LINE, 0, 6, { BACKSPACE_ }, "world", 0, 0 },
	{ "delete", LINE, 0, 0, { DELETE_ }, "ello world", 0, 0 },
	{ "delete-at-the-end", LINE, 11, 0, { DELETE_ }, 0, 11, 0 },
	{ "home-leaves-the-insertion-point", LINE, 5, 0, { HOME_ }, 0, 5, 0 },
	{ "end-leaves-the-insertion-point", LINE, 5, 0, { END_ }, 0, 5, 0 },
	{ "shift-home", LINE, 5, 0, { SHIFT_HOME }, 0, 0, 5 },
	{ "shift-end", LINE, 5, 0, { SHIFT_END }, 0, 5, 6 },
	{ "command-a", LINE, 5, 0, { COMMAND_A }, 0, 0, 11 },
	{ "shift-left-after-command-a", LINE, 11, 0, { COMMAND_A, SHIFT_LEFT }, 0, 0, 10 },
	{ "control-a", LINE, 5, 0, { CONTROL_A }, 0, 0, 0 },
	{ "control-e", LINE, 5, 0, { CONTROL_E }, 0, 11, 0 },
	{ "command-left-from-the-end", LINE, 11, 0, { COMMAND_LEFT }, 0, 0, 0 },
	{ "command-right", LINE, 0, 0, { COMMAND_RIGHT }, 0, 11, 0 },
	{ "up-goes-to-the-start", LINE, 5, 0, { UP_ }, 0, 0, 0 },
	{ "down-goes-to-the-end", LINE, 5, 0, { DOWN_ }, 0, 11, 0 },
	{ "shift-left-twice", LINE, 5, 0, { SHIFT_LEFT, SHIFT_LEFT }, 0, 3, 2 },
	{ "shift-left-then-right", LINE, 5, 0, { SHIFT_LEFT, SHIFT_RIGHT }, 0, 5, 0 },
	{ "shift-right-twice", LINE, 5, 0, { SHIFT_RIGHT, SHIFT_RIGHT }, 0, 5, 2 },
	{ "shift-up", LINE, 5, 0, { SHIFT_UP }, 0, 0, 5 },
	{ "shift-down", LINE, 5, 0, { SHIFT_DOWN }, 0, 5, 6 },
	{ "option-left", LINE, 11, 0, { OPTION_LEFT }, 0, 6, 0 },
	{ "option-left-from-a-space", "aaa bbb ccc", 7, 0, { OPTION_LEFT }, 0, 4, 0 },
	{ "option-right", LINE, 0, 0, { OPTION_RIGHT }, 0, 5, 0 },
	{ "option-backspace", LINE, 11, 0, { OPTION_BACKSPACE }, "hello ", 6, 0 },
	{ "command-backspace", LINE, 11, 0, { COMMAND_BACKSPACE }, "", 0, 0 },
	{ "control-k", LINE, 5, 0, { CONTROL_K }, "hello", 5, 0 },
	{ "control-k-at-the-end", LINE, 11, 0, { CONTROL_K }, 0, 11, 0 },
	{ "control-t", "abcd", 2, 0, { CONTROL_T }, "acbd", 3, 0 },
	{ "control-t-at-the-end", "abcd", 4, 0, { CONTROL_T }, "abdc", 4, 0 },
	{ "control-l-types-nothing", LINE, 5, 0, { CONTROL_L }, 0, 5, 0 },
	{ "escape-types-nothing", LINE, 5, 0, { ESCAPE_ }, 0, 5, 0 },
};

#define LINES "first line\nsecond\nthird line" /* the lines start at 0, 11 and 18; 28 in all */
#define MATH_A "\xF0\x9D\x90\x80" /* U+1D400: one character, two UTF-16 units */

static const struct edit in_a_view[] = {
	{ "down", LINES, 3, 0, { DOWN_ }, 0, 14, 0 },
	{ "down-to-a-shorter-line", LINES, 8, 0, { DOWN_ }, 0, 17, 0 },
	{ "up", LINES, 14, 0, { UP_ }, 0, 3, 0 },
	{ "up-from-the-first-line", LINES, 3, 0, { UP_ }, 0, 0, 0 },
	{ "down-from-the-last-line", LINES, 20, 0, { DOWN_ }, 0, 28, 0 },
	{ "control-a", LINES, 14, 0, { CONTROL_A }, 0, 11, 0 },
	{ "control-e", LINES, 12, 0, { CONTROL_E }, 0, 17, 0 },
	{ "control-e-before-a-last-newline", "ab\ncd\n", 3, 0, { CONTROL_E }, 0, 5, 0 },
	{ "command-right-stays-on-the-line", LINES, 3, 0, { COMMAND_RIGHT }, 0, 10, 0 },
	{ "command-left-from-the-end", LINES, 28, 0, { COMMAND_LEFT }, 0, 18, 0 },
	{ "command-up", LINES, 14, 0, { COMMAND_UP }, 0, 0, 0 },
	{ "command-down", LINES, 14, 0, { COMMAND_DOWN }, 0, 28, 0 },
	{ "backspace-joins-lines", LINES, 11, 0, { BACKSPACE_ }, "first linesecond\nthird line", 10, 0 },
	{ "delete-joins-lines", LINES, 10, 0, { DELETE_ }, "first linesecond\nthird line", 10, 0 },
	{ "shift-down", LINES, 3, 0, { SHIFT_DOWN }, 0, 3, 11 },
	{ "shift-up", LINES, 14, 0, { SHIFT_UP }, 0, 3, 11 },
	{ "return", "ab", 1, 0, { RETURN_ }, "a\nb", 2, 0 },
	{ "down-to-the-empty-last-line", "ab\n", 1, 0, { DOWN_ }, 0, 3, 0 },
	{ "up-from-the-empty-last-line", "ab\n", 3, 0, { UP_ }, 0, 0, 0 },
	{ "arrows-in-no-text", "", 0, 0, { UP_, DOWN_ }, 0, 0, 0 },
	{ "shift-arrows-in-no-text", "", 0, 0, { SHIFT_LEFT, SHIFT_UP }, 0, 0, 0 },
	{ "deleting-in-no-text", "", 0, 0, { BACKSPACE_, DELETE_ }, 0, 0, 0 },
	{ "control-k-keeps-the-line-break", LINES, 5, 0, { CONTROL_K }, "first\nsecond\nthird line", 5, 0 },
	{ "control-k-takes-the-line-break", LINES, 10, 0, { CONTROL_K }, "first linesecond\nthird line", 10, 0 },
	{ "control-o", "ab", 1, 0, { CONTROL_O }, "a\nb", 1, 0 },
	{ "control-t-inside-a-pair", "a" MATH_A "b", 2, 0, { CONTROL_T }, MATH_A "ab", 3, 0 },
	{ "control-t-inside-a-first-pair", MATH_A "ab", 1, 0, { CONTROL_T }, 0, 1, 0 },
	{ "control-t-before-a-line-break", "ab\ncd", 2, 0, { CONTROL_T }, "ba\ncd", 2, 0 },
};

/* a name of AppKit's own bundle */
static int found(const char *name, const char *type)
{
	id bundle = SEND(id, id)(C("NSBundle"), S("bundleForClass:"), C("NSView"));
	int ok = SEND(id, id, id)(bundle, S("pathForResource:ofType:"), string(name), string(type)) != NULL;
	if (!ok)
		printf("KEY-BINDINGS not found: %s.%s\n", name, type);
	return ok;
}

static void resources(void)
{
	static const char *const images[] = { "NSSwitch", "NSHighlightedSwitch", "NSRadioButton",
		"NSPopUpButtonCellPullDown", "NSAlertPanelExclamation", "NSApplicationIcon", "NSMenuArrow", "NSPoof",
		"NSSearchGlass", "NSStopProgressFreestandingTemplate" };
	int all = found("StandardKeyBindings", "keyBindings");
	res("the-key-table-is-installed", all);
	all = found("NSMenu", "plist") & found("Localizable", "strings") & found("defaultBindingOptions", "plist");
	res("the-tables-are-installed", all);
	id keys = SEND(id)(C("NSMenuItem"), S("keyNames"));
	res("the-menu-reads-its-key-names", keys && SEND(unsigned long)(keys, S("count")) > 0);

	id content = SEND(id)(window, S("contentView"));
	all = 1;
	SEND(void)(content, S("lockFocus"));
	for (int i = 0; i < COUNT(images); i++) {
		printf("KEY-BINDINGS drawing %s\n", images[i]); /* a crash in the drawing names its image */
		fflush(stdout);
		id image = SEND(id, id)(C("NSImage"), S("imageNamed:"), string(images[i]));
		Size size = image ? SEND(Size)(image, S("size")) : (Size){ 0, 0 };
		if (size.w > 0 && size.h > 0) {
			SEND(void, Rect, Rect, unsigned long, double)(image, S("drawInRect:fromRect:operation:fraction:"),
			    (Rect){ { 0, 0 }, size }, (Rect){ { 0, 0 }, { 0, 0 } }, 2 /* source over */, 1.0);
		} else {
			printf("KEY-BINDINGS no image %s\n", images[i]);
			all = 0;
		}
	}
	SEND(void)(content, S("unlockFocus"));
	res("the-images-are-found-and-drawn", all);
}

/* a class of this probe: a subclass with one method of its own */
static void *allocate_class, *add_method, *register_class;

static id subclass(const char *base, const char *name, const char *method, void *imp, const char *types)
{
	id cls = ((id (*)(id, const char *, unsigned long))allocate_class)(C(base), name, 0);
	((signed char (*)(id, SEL, void *, const char *))add_method)(cls, S(method), imp, types);
	((void (*)(id))register_class)(cls);
	return cls;
}

static id new_with_frame(id cls)
{
	return SEND(id, Rect)(SEND(id)(cls, S("alloc")), S("initWithFrame:"), (Rect){ { 0, 0 }, { 100, 40 } });
}

static id new_window(void)
{
	Rect frame = { { 120, 120 }, { 600, 440 } };
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	SEND(void, id)(made, S("makeKeyAndOrderFront:"), 0);
	return made;
}

/* the run loop turns for a moment: what was put off happens */
static void spin(void)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.3);
	while (SEND(double)(until, S("timeIntervalSinceNow")) > 0)
		SEND(void, id)(SEND(id)(C("NSRunLoop"), S("currentRunLoop")), S("runUntilDate:"), until);
}

/* NSApp is sent a message once a modal loop runs, after so many seconds */
static void send_in_modal_loop(const char *what, double after)
{
	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	id modes = SEND(id, id)(C("NSArray"), S("arrayWithObject:"), string("NSModalPanelRunLoopMode"));
	SEND(void, SEL, id, double, id)(app, S("performSelector:withObject:afterDelay:inModes:"), S(what), NULL, after,
	    modes);
}

static int escapes, refusals, answers;
static long answer;

static void count_escape(id self, SEL command, id sender) { escapes++; }
static signed char refuse(id self, SEL command, id sender, id url, id *error)
{
	refusals++;
	return 0;
}

static void (^handler)(long) = ^(long response) {
	answers++;
	answer = response;
};

static int answered(const char *what, int times, long code)
{
	if (answers == times && (!times || answer == code))
		return 1;
	printf("KEY-BINDINGS %s: %d answers, the last %ld, expected %d, %ld\n", what, answers, answer, times, code);
	return 0;
}

static id panel(const char *kind)
{
	return SEND(id)(C(!strcmp(kind, "open") ? "NSOpenPanel" : "NSSavePanel"),
	    S(!strcmp(kind, "open") ? "openPanel" : "savePanel"));
}

static id file_url(const char *path)
{
	return SEND(id, id)(C("NSURL"), S("fileURLWithPath:"), string(path));
}

static const char *path_of(id url)
{
	return url ? SEND(const char *)(SEND(id)(url, S("path")), S("UTF8String")) : "(none)";
}

static int has(id object, const char *const *methods, int count)
{
	int all = 1;
	for (int i = 0; i < count; i++)
		if (!SEND(signed char, SEL)(object, S("respondsToSelector:"), S(methods[i]))) {
			printf("KEY-BINDINGS no method %s\n", methods[i]);
			all = 0;
		}
	return all;
}

/* Escape reaches cancelOperation:, and through it whoever has cancel: */
static void escape(void)
{
	struct key esc = ESCAPE_;
	id watcher = new_with_frame(subclass("NSView", "ProbeEscapeView", "cancelOperation:", (void *)count_escape,
	    "v@:@"));
	escapes = 0;
	SEND(void, id)(watcher, S("interpretKeyEvents:"), SEND(id, id)(C("NSArray"), S("arrayWithObject:"), event(esc)));
	res("escape-asks-for-cancel-operation", escapes == 1);

	id text = new_with_frame(subclass("NSTextView", "ProbeEscapeText", "cancel:", (void *)count_escape, "v@:@"));
	escapes = 0;
	SEND(void, id)(text, S("keyDown:"), event(esc));
	res("escape-reaches-cancel-of-a-text-view", escapes == 1);

	id popup = new_with_frame(subclass("NSPopUpView", "ProbeEscapePopUp", "cancel:", (void *)count_escape, "v@:@"));
	id combo = new_with_frame(subclass("NSComboBoxView", "ProbeEscapeCombo", "cancel:", (void *)count_escape,
	    "v@:@"));
	escapes = 0;
	SEND(void, SEL)(popup, S("doCommandBySelector:"), S("cancelOperation:"));
	SEND(void, SEL)(combo, S("doCommandBySelector:"), S("cancelOperation:"));
	res("escape-reaches-cancel-of-the-lists", escapes == 2);

	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	id alone = new_window();
	send_in_modal_loop("cancelOperation:", 0.3);
	send_in_modal_loop("stopModal", 3.0); /* -1000: Escape did not end it */
	long code = SEND(long, id)(app, S("runModalForWindow:"), alone);
	SEND(void, id)(C("NSObject"), S("cancelPreviousPerformRequestsWithTarget:"), app);
	SEND(void)(alone, S("close"));
	res("escape-ends-a-modal-run", code == -1001 /* NSModalResponseAbort */);
}

static void panels(void)
{
	static const char *const both[] = { "beginWithCompletionHandler:", "beginSheetModalForWindow:completionHandler:",
		"setMessage:", "setPrompt:", "setDirectoryURL:", "setNameFieldStringValue:", "setDelegate:",
		"setAllowedFileTypes:", "setAllowsOtherFileTypes:", "setAccessoryView:", "accessoryView", "URL",
		"setExtensionHidden:", "setCanSelectHiddenExtension:", "setShowsTagField:", "setCanCreateDirectories:",
		"tagNames", "ok:", "cancel:" };
	static const char *const open_only[] = { "setAllowsMultipleSelection:", "setCanChooseFiles:",
		"setCanChooseDirectories:", "canChooseFiles", "canChooseDirectories", "URLs" };
	const char *old = at(path_old, sizeof(path_old), "key-bindings-probe.old"),
	           *fresh = at(path_new, sizeof(path_new), "key-bindings-probe.new");

	id save = panel("save"), open = panel("open");
	res("open-and-save-panels-are-made", save && open);
	if (!save || !open)
		return;
	int all = has(save, both, COUNT(both)) & has(open, both, COUNT(both)) & has(open, open_only, COUNT(open_only));
	res("the-panels-have-what-they-are-asked", all);

	SEND(void, signed char)(save, S("setExtensionHidden:"), 1);
	SEND(void, signed char)(save, S("setShowsTagField:"), 1);
	SEND(void, signed char)(save, S("setCanSelectHiddenExtension:"), 1);
	SEND(void, signed char)(save, S("setAllowsOtherFileTypes:"), 1);
	res("the-panels-keep-their-settings", SEND(signed char)(save, S("isExtensionHidden")) &&
	    SEND(signed char)(save, S("showsTagField")) && SEND(signed char)(save, S("canSelectHiddenExtension")) &&
	    SEND(signed char)(save, S("allowsOtherFileTypes")));

	/* Escape on a sheet: the answer comes from the run loop, and one only */
	id host = new_window();
	answers = 0;
	SEND(void, id, void (^)(long))(save, S("beginSheetModalForWindow:completionHandler:"), host, handler);
	int ok = SEND(id)(host, S("attachedSheet")) == save && answered("sheet", 0, 0);
	SEND(void, id)(save, S("cancelOperation:"), 0);
	ok = ok && answered("sheet before the loop turns", 0, 0);
	spin();
	ok = ok && answered("cancelled sheet", 1, 0) && !SEND(id)(host, S("attachedSheet"));
	SEND(void, id)(save, S("cancel:"), 0);
	spin();
	res("a-sheet-answers-later-and-once", ok && answered("cancelled twice", 1, 0));

	answers = 0;
	SEND(void, id, void (^)(long))(open, S("beginSheetModalForWindow:completionHandler:"), host, handler);
	SEND(void)(host, S("close"));
	spin();
	res("closing-its-window-answers-a-sheet", answered("closed window", 1, 0));

	answers = 0;
	id own = panel("save");
	SEND(void, void (^)(long))(own, S("beginWithCompletionHandler:"), handler);
	SEND(void)(own, S("close"));
	spin();
	res("closing-a-panel-answers-it", answered("closed panel", 1, 0));

	remove(fresh);
	answers = 0;
	id named = panel("save");
	SEND(void, id)(named, S("setDirectoryURL:"), file_url(probe_dir));
	SEND(void, id)(named, S("setNameFieldStringValue:"), string("key-bindings-probe.new"));
	SEND(void, void (^)(long))(named, S("beginWithCompletionHandler:"), handler);
	SEND(void, id)(named, S("ok:"), 0);
	spin();
	ok = answered("save", 1, 1);
	const char *got = path_of(SEND(id)(named, S("URL")));
	if (!got || strcmp(got, fresh)) {
		printf("KEY-BINDINGS save: %s, expected %s\n", got ? got : "(none)", fresh);
		ok = 0;
	}
	res("ok-saves-under-the-given-name", ok);

	/* a file that is there: the question is left by ending its modal loop, and the panel stays up */
	FILE *file = fopen(old, "w");
	if (file)
		fclose(file);
	answers = 0;
	id again = panel("save");
	SEND(void, id)(again, S("setDirectoryURL:"), file_url(probe_dir));
	SEND(void, id)(again, S("setNameFieldStringValue:"), string("key-bindings-probe.old"));
	SEND(void, void (^)(long))(again, S("beginWithCompletionHandler:"), handler);
	send_in_modal_loop("abortModal", 0.5);
	SEND(void, id)(again, S("ok:"), 0);
	spin();
	ok = file && answered("not replaced", 0, 0);
	SEND(void, id)(again, S("cancel:"), 0);
	spin();
	res("ok-asks-before-it-replaces", ok && answered("cancelled after the question", 1, 0));
	remove(old);

	id delegate = SEND(id)(subclass("NSObject", "ProbePanelDelegate", "panel:validateURL:error:", (void *)refuse,
	    "c@:@@^@"), S("new"));
	answers = 0;
	refusals = 0;
	id guarded = panel("save");
	SEND(void, id)(guarded, S("setDelegate:"), delegate);
	SEND(void, id)(guarded, S("setDirectoryURL:"), file_url(probe_dir));
	SEND(void, id)(guarded, S("setNameFieldStringValue:"), string("key-bindings-probe.new"));
	SEND(void, void (^)(long))(guarded, S("beginWithCompletionHandler:"), handler);
	SEND(void, id)(guarded, S("ok:"), 0);
	spin();
	ok = refusals == 1 && answered("refused", 0, 0);
	SEND(void, id)(guarded, S("cancel:"), 0);
	spin();
	res("a-delegate-can-refuse", ok && answered("cancelled after the refusal", 1, 0));
	SEND(void, id)(guarded, S("setDelegate:"), 0);

	answers = 0;
	char choose_dir[256];
	snprintf(choose_dir, sizeof(choose_dir), "%s/choose", probe_dir);
	if (mkdir(choose_dir, 0700))
		die("mkdir choose");
	FILE *pick = fopen(at(path_pick, sizeof(path_pick), "choose/pick.txt"), "w");
	if (!pick)
		die("fopen choose/pick.txt");
	fclose(pick);
	id choose = panel("open");
	SEND(void, id)(choose, S("setDirectoryURL:"), file_url(choose_dir));
	SEND(void, signed char)(choose, S("setCanChooseDirectories:"), 1);
	SEND(void, void (^)(long))(choose, S("beginWithCompletionHandler:"), handler);
	SEND(void, id)(choose, S("ok:"), 0);
	spin();
	ok = answered("nothing selected", 0, 0);
	id outline = SEND(id, id)(choose, S("valueForKey:"), string("_outlineView"));
	long rows = outline ? SEND(long)(outline, S("numberOfRows")) : 0;
	id files = SEND(id)(C("NSFileManager"), S("defaultManager"));
	long row = 0;
	while (row < rows && !SEND(signed char, id)(files, S("fileExistsAtPath:"),
	    SEND(id)(SEND(id, long)(outline, S("itemAtRow:"), row), S("path"))))
		row++;
	if (row < rows) {
		SEND(void, id, signed char)(outline, S("selectRowIndexes:byExtendingSelection:"),
		    SEND(id, unsigned long)(C("NSIndexSet"), S("indexSetWithIndex:"), (unsigned long)row), 0);
		SEND(void, id)(choose, S("ok:"), 0);
		spin();
	} else {
		printf("KEY-BINDINGS the open panel lists %ld rows and none of them is there\n", rows);
	}
	ok = ok && answered("selection", 1, 1) && SEND(unsigned long)(SEND(id)(choose, S("URLs")), S("count")) == 1;
	res("ok-takes-what-is-selected-to-open", ok);
	SEND(void, id)(choose, S("cancel:"), 0);
	spin();
	rm_probe("choose/pick.txt");
	rmdir(choose_dir);

	/* the calls a browser makes to add a format list to its save dialog */
	id label = SEND(id, id)(C("NSTextField"), S("labelWithString:"), string("Format:"));
	id popup = SEND(id, Rect, signed char)(SEND(id)(C("NSPopUpButton"), S("alloc")),
	    S("initWithFrame:pullsDown:"), (Rect){ { 0, 0 }, { 0, 0 } }, 0);
	id group = new_with_frame(C("NSView"));
	ok = label && popup && !SEND(signed char)(label, S("isEditable"));
	if (ok) {
		static const char *const anchors[] = { "topAnchor", "leadingAnchor", "trailingAnchor", "bottomAnchor",
			"centerXAnchor", "centerYAnchor", "firstBaselineAnchor" };
		id constraints = SEND(id)(C("NSMutableArray"), S("array"));
		SEND(void, id)(group, S("addSubview:"), label);
		SEND(void, id)(group, S("addSubview:"), popup);
		for (int i = 0; i < COUNT(anchors); i++) {
			id mine = SEND(id)(popup, S(anchors[i])), theirs = SEND(id)(group, S(anchors[i]));
			id made = mine ? SEND(id, id, double)(mine, S("constraintEqualToAnchor:constant:"), theirs, 10.0) : NULL;
			if (made)
				SEND(void, id)(constraints, S("addObject:"), made);
			else
				printf("KEY-BINDINGS no constraint over %s\n", anchors[i]);
		}
		ok = SEND(unsigned long)(constraints, S("count")) == (unsigned long)COUNT(anchors);
		SEND(void, id)(C("NSLayoutConstraint"), S("activateConstraints:"), constraints);
	}
	res("a-format-list-for-a-dialog-can-be-built", ok);
}

static id array_of(const char *text)
{
	return SEND(id, id)(C("NSArray"), S("arrayWithObject:"), string(text));
}

/* OK on a save panel begun in /tmp under this name, with one allowed type or a required one */
static int saves(const char *name, const char *allowed, const char *required, int others, const char *expected)
{
	id save = panel("save");

	SEND(void, id)(save, S("setDirectoryURL:"), file_url(probe_dir));
	SEND(void, id)(save, S("setNameFieldStringValue:"), string(name));
	if (allowed)
		SEND(void, id)(save, S("setAllowedFileTypes:"), array_of(allowed));
	if (required)
		SEND(void, id)(save, S("setRequiredFileType:"), string(required));
	SEND(void, signed char)(save, S("setAllowsOtherFileTypes:"), (signed char)others);
	remove(expected); /* a file which is there is asked about, in a modal loop */
	answers = 0;
	SEND(void, void (^)(long))(save, S("beginWithCompletionHandler:"), handler);
	SEND(void, id)(save, S("ok:"), 0);
	spin();
	int ok = answered(name, 1, 1);
	const char *got = ok ? path_of(SEND(id)(save, S("URL"))) : NULL;
	if (ok && (!got || strcmp(got, expected))) {
		printf("KEY-BINDINGS save \"%s\": %s, expected %s\n", name, got ? got : "(none)", expected);
		ok = 0;
	}
	SEND(void, id)(save, S("cancel:"), 0);
	spin();
	return ok;
}

static int allows(id open, const char *type)
{
	SEND(void, id)(open, S("setAllowedFileTypes:"), array_of(type));
	return SEND(signed char, id)(open, S("_allowsName:"), string(at(path_new, sizeof(path_new), "key-bindings-probe.new")));
}

static int listed(id app, id wanted)
{
	id windows = SEND(id)(app, S("windows"));
	unsigned long count = SEND(unsigned long)(windows, S("count"));

	for (unsigned long i = 0; i < count; i++)
		if (SEND(id, unsigned long)(windows, S("objectAtIndex:"), i) == wanted)
			return 1;
	return 0;
}

/* once a dismissed panel loses its caller, the application's list of windows is all that has it */
static int freed(id app, const char *kind)
{
	void *pool = push_pool();
	id gone = panel(kind);
	unsigned long at_created = SEND(unsigned long)(gone, S("retainCount"));

	SEND(id)(gone, S("retain"));
	answers = 0;
	SEND(void, void (^)(long))(gone, S("beginWithCompletionHandler:"), handler);
	unsigned long at_shown = SEND(unsigned long)(gone, S("retainCount"));
	SEND(void, id)(gone, S("cancel:"), 0);
	unsigned long at_cancelled = SEND(unsigned long)(gone, S("retainCount"));
	spin();
	unsigned long at_loop = SEND(unsigned long)(gone, S("retainCount"));
	int ok = answered("dismissed panel", 1, 0);
	pop_pool(pool);

	unsigned long held = SEND(unsigned long)(gone, S("retainCount"));
	if (held != 2)
		printf("KEY-BINDINGS the dismissed %s panel has %lu references, not ours and the list's:"
		       " created %lu, shown %lu, cancelled %lu, after loop %lu, after pool %lu\n",
		       kind, held, at_created, at_shown, at_cancelled, at_loop, held);
	SEND(void)(gone, S("release"));
	SEND(void)(app, S("_checkForReleasedWindows"));
	return ok && held == 2 && !listed(app, gone);
}

static void panel_types_and_ends(void)
{
	const char *fresh = at(path_new, sizeof(path_new), "key-bindings-probe.new"),
	           *bare = at(path_named, sizeof(path_named), "key-bindings-probe-name");
	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));

	int all = saves("key-bindings-probe.new", "*", NULL, 0, fresh);
	all &= saves("key-bindings-probe.new", "org.openxmlformats.wordprocessingml.document", NULL, 0, fresh);
	all &= saves("key-bindings-probe-name", "*", NULL, 0, bare);
	res("a-star-and-an-identifier-allow-every-name", all);

	id any = panel("open");
	res("the-open-panel-allows-what-a-star-allows",
	    allows(any, "*") && allows(any, "org.example.kind") && !allows(any, "md"));

	all = saves("key-bindings-probe-name", NULL, "txt", 0, at(path_spare, sizeof(path_spare), "key-bindings-probe-name.txt"));
	all &= saves("key-bindings-probe-name", "md", NULL, 1, at(path_spare, sizeof(path_spare), "key-bindings-probe-name.md"));
	res("a-name-without-an-extension-gets-the-type", all);

	/* only the required type is named: a name with another extension gets it too, unless other types are allowed */
	all = saves("key-bindings-probe.new", NULL, "txt", 0, at(path_spare, sizeof(path_spare), "key-bindings-probe.new.txt"));
	all &= saves("key-bindings-probe.new", NULL, "txt", 1, fresh);
	res("a-name-with-another-extension-gets-the-required-type", all);

	/* an identifier of any root is told by its two dots; an extension has one at most */
	all = saves("key-bindings-probe-name", "jp.co.example.kind", NULL, 0, bare);
	all &= allows(any, "jp.co.example.kind");
	all &= saves("key-bindings-probe-name", "tar.gz", NULL, 0, at(path_spare, sizeof(path_spare), "key-bindings-probe-name.tar.gz"));
	res("an-identifier-of-any-root-is-no-extension", all);

	id host = new_window();
	id sheet = panel("save");
	answers = 0;
	SEND(void, id, void (^)(long))(sheet, S("beginSheetModalForWindow:completionHandler:"), host, handler);
	int ok = SEND(id)(host, S("attachedSheet")) == sheet;
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheet, 7);
	spin();
	ok = ok && answered("ended by the application", 1, 7) && !SEND(id)(host, S("attachedSheet"));
	answers = 0;
	SEND(void, id, void (^)(long))(sheet, S("beginSheetModalForWindow:completionHandler:"), host, handler);
	ok = ok && SEND(id)(host, S("attachedSheet")) == sheet && answered("shown again", 0, 0);
	SEND(void, id)(sheet, S("cancel:"), 0);
	spin();
	res("an-application-may-end-a-sheet-panel", ok && answered("cancelled when shown again", 1, 0));
	SEND(void)(host, S("close"));

	all = freed(app, "open");
	all &= freed(app, "save");
	res("a-dismissed-panel-is-freed", all);
}

static int shortcuts;
static signed char take_shortcut(id self, SEL command, id chord) { shortcuts++; return 1; }
static signed char take_focus(id self, SEL command) { return 1; }
static void act(id self, SEL command, id sender) {}

/* a window which is ordered out stays the key one: no shortcut and no action of a menu is for it */
static void hidden_window(void)
{
	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	id taking = subclass("NSView", "ProbeShortcutView", "performKeyEquivalent:", (void *)take_shortcut, "c@:@");

	((signed char (*)(id, SEL, void *, const char *))add_method)(taking, S("acceptsFirstResponder"),
	    (void *)take_focus, "c@:");
	((signed char (*)(id, SEL, void *, const char *))add_method)(taking, S("probeAct:"), (void *)act, "v@:@");

	id host = new_window();
	id taker = new_with_frame(taking);
	SEND(void, id)(SEND(id)(host, S("contentView")), S("addSubview:"), taker);
	SEND(signed char, id)(host, S("makeFirstResponder:"), taker);
	spin();

	/* Command-K as the window backend sends it with no window on screen: windowNumber 0 */
	id chord = SEND(id, unsigned long, Point, unsigned long, double, long, id, id, id, signed char, unsigned short)(
	    C("NSEvent"), S("keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:characters:"
	    "charactersIgnoringModifiers:isARepeat:keyCode:"), 10 /* NSKeyDown */, (Point){ 0, 0 }, COMMAND, 0.0, 0,
	    NULL, string("k"), string("k"), 0, 40);
	/* the key window is set by hand: the case does not depend on where the compositor moves the keyboard */
	SEND(void, id)(app, S("_setKeyWindow:"), host);
	SEND(void, id)(app, S("sendEvent:"), chord);
	int shown = shortcuts == 1 && SEND(id, SEL)(app, S("targetForAction:"), S("probeAct:")) == taker;
	SEND(void, id)(host, S("orderOut:"), 0);
	spin();
	SEND(void, id)(app, S("_setKeyWindow:"), host);
	SEND(void, id)(app, S("sendEvent:"), chord);
	int silent = shortcuts == 1 && SEND(id, SEL)(app, S("targetForAction:"), S("probeAct:")) != taker;
	if (!shown || !silent)
		printf("KEY-BINDINGS hidden window: %d shortcuts, on screen %s, hidden %s\n", shortcuts,
		    shown ? "ok" : "wrong", silent ? "ok" : "wrong");
	res("a-hidden-window-answers-no-shortcut", shown && silent);
	SEND(void)(host, S("close"));
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	spin();
}

static Range move_caret(id self, SEL command, id text, Range from, Range to)
{
	return to.at == 7 && !to.length ? (Range){ 3, 0 } : to;
}

static Point drag_point;
static Point drag_location(id self, SEL command) { return drag_point; }
static unsigned long drag_mask(id self, SEL command) { return 1; /* copy */ }

static int selected(const char *what, unsigned long at, unsigned long length)
{
	Range got = SEND(Range)(view, S("selectedRange"));
	if (got.at == at && got.length == length)
		return 1;
	printf("KEY-BINDINGS %s: selection %lu+%lu, expected %lu+%lu\n", what, got.at, got.length, at, length);
	return 0;
}

/* a selection which is not the one asked for; a length which wraps around raises, so these cases are the last */
static void moved_selections(void)
{
	struct key right = SHIFT_RIGHT, left = SHIFT_LEFT;

	id delegate = SEND(id)(subclass("NSObject", "ProbeCaretDelegate",
	    "textView:willChangeSelectionFromCharacterRange:toCharacterRange:", (void *)move_caret,
	    "{_NSRange=QQ}@:@{_NSRange=QQ}{_NSRange=QQ}"), S("new"));
	SEND(void, id)(view, S("setString:"), string(LINE));
	SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 0, 0 });
	SEND(void, id)(view, S("setDelegate:"), delegate);
	SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 7, 0 }); /* the delegate puts it at 3 */
	SEND(void, id)(view, S("keyDown:"), event(right));
	int ok = selected("shift-right after the delegate", 3, 1);
	SEND(void, id)(view, S("keyDown:"), event(left));
	SEND(void, id)(view, S("keyDown:"), event(left));
	res("shift-arrows-after-the-delegate-moves-the-selection", ok && selected("shift-left twice", 2, 1));
	SEND(void, id)(view, S("setDelegate:"), 0);

	/* text dragged over the view and away leaves the insertion point where it passed */
	id dragged = subclass("NSObject", "ProbeDrag", "draggingLocation", (void *)drag_location, "{CGPoint=dd}@:");
	((signed char (*)(id, SEL, void *, const char *))add_method)(dragged, S("draggingSourceOperationMask"),
	    (void *)drag_mask, "Q@:");
	SEND(void, id)(view, S("setString:"), string(LINES));
	SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 28, 0 });
	drag_point = SEND(Point, Point, id)(view, S("convertPoint:toView:"), (Point){ 1, 1 }, NULL);
	SEND(unsigned long, id)(view, S("draggingUpdated:"), SEND(id)(dragged, S("new")));
	Range passed = SEND(Range)(view, S("selectedRange"));
	SEND(void, id)(view, S("keyDown:"), event(right));
	ok = passed.at < 28 && !passed.length && selected("shift-right after a drag", passed.at, 1);
	res("shift-arrows-after-a-drag-passed-over", ok);
}

/* A directory is read once per snapshot: 2000 files, a hidden file, a deletion between the row count and
 * the rows, a new directoryURL, and a missing or unreadable directory must leave the outline view
 * ordered, bounded, fast and free of exceptions. */
static void panel_listing(void)
{
	char list[256], second[256], locked[256], path[256];
	snprintf(list, sizeof(list), "%s/listing.XXXXXX", probe_dir);
	if (!mkdtemp(list))
		die("mkdtemp listing");
	snprintf(second, sizeof(second), "%s/second.XXXXXX", probe_dir);
	if (!mkdtemp(second))
		die("mkdtemp second");
	for (int i = 0; i < 2000; i++) {
		snprintf(path, sizeof(path), "%s/f%04d", list, i);
		FILE *f = fopen(path, "w");
		if (!f)
			die("fopen list file");
		fclose(f);
	}
	snprintf(path, sizeof(path), "%s/.hidden", list);
	FILE *hidden = fopen(path, "w");
	if (!hidden)
		die("fopen .hidden");
	fclose(hidden);
	snprintf(path, sizeof(path), "%s/sub", list);
	if (mkdir(path, 0700))
		die("mkdir sub");
	for (int i = 0; i < 3; i++) {
		snprintf(path, sizeof(path), "%s/s%d", second, i);
		FILE *f = fopen(path, "w");
		if (!f)
			die("fopen second file");
		fclose(f);
	}

	answers = 0;
	id p = panel("save");
	SEND(void, id)(p, S("setDirectoryURL:"), file_url(list));
	double t0 = now_seconds();
	SEND(void, void (^)(long))(p, S("beginWithCompletionHandler:"), handler);
	double shown = now_seconds() - t0;
	id outline = SEND(id, id)(p, S("valueForKey:"), string("_outlineView"));
	long rows = outline ? SEND(long)(outline, S("numberOfRows")) : 0;
	printf("KEY-BINDINGS panel-listing: %ld rows shown in %.3f s\n", rows, shown);
	res("panel-listing-2000-files-under-2s", shown < 2.0 && rows == 2001);

	SEND(void, signed char)(p, S("setShowsHiddenFiles:"), 1);
	long with_hidden = outline ? SEND(long)(outline, S("numberOfRows")) : 0;
	SEND(void, signed char)(p, S("setShowsHiddenFiles:"), 0);
	long without_hidden = outline ? SEND(long)(outline, S("numberOfRows")) : 0;
	res("panel-listing-hidden-files-follow-the-flag", with_hidden == 2002 && without_hidden == 2001);

	snprintf(path, sizeof(path), "%s/f1000", list);
	remove(path);
	int ordered = rows == 2001;
	for (long i = 0; i < rows && ordered; i++) {
		id item = SEND(id, long)(outline, S("itemAtRow:"), i);
		const char *name = item ? SEND(const char *)(SEND(id)(item, S("lastPathComponent")), S("UTF8String")) : NULL;
		char want[32];
		if (i < 2000)
			snprintf(want, sizeof(want), "f%04ld", i);
		else
			snprintf(want, sizeof(want), "sub");
		if (!name || strcmp(name, want)) {
			printf("KEY-BINDINGS panel-listing row %ld: %s, expected %s\n", i, name ? name : "(none)", want);
			ordered = 0;
		}
	}
	res("panel-listing-2000-rows-in-order-after-delete", ordered);

	SEND(void, id)(p, S("setDirectoryURL:"), file_url(second));
	long second_rows = outline ? SEND(long)(outline, S("numberOfRows")) : 0;
	res("panel-listing-directory-url-reloads", second_rows == 3);

	snprintf(path, sizeof(path), "%s/gone", probe_dir);
	SEND(void, id)(p, S("setDirectoryURL:"), file_url(path));
	long gone_rows = outline ? SEND(long)(outline, S("numberOfRows")) : 0;
	snprintf(locked, sizeof(locked), "%s/locked.XXXXXX", probe_dir);
	if (!mkdtemp(locked))
		die("mkdtemp locked");
	if (chmod(locked, 0000))
		die("chmod locked");
	SEND(void, id)(p, S("setDirectoryURL:"), file_url(locked));
	long locked_rows = outline ? SEND(long)(outline, S("numberOfRows")) : 0;
	res("panel-listing-unreadable-directory-stays-empty", gone_rows == 0 && locked_rows == 0);
	if (chmod(locked, 0700))
		die("chmod locked back");
	SEND(void, id)(p, S("setDirectoryURL:"), file_url(list));
	long again_rows = outline ? SEND(long)(outline, S("numberOfRows")) : 0;
	res("panel-listing-first-directory-comes-back", again_rows == 2000);
	SEND(void, id)(p, S("cancel:"), 0);
	spin();

	for (int i = 0; i < 2000; i++) {
		snprintf(path, sizeof(path), "%s/f%04d", list, i);
		remove(path);
	}
	snprintf(path, sizeof(path), "%s/.hidden", list);
	remove(path);
	snprintf(path, sizeof(path), "%s/sub", list);
	rmdir(path);
	rmdir(list);
	rmdir(locked);
	for (int i = 0; i < 3; i++) {
		snprintf(path, sizeof(path), "%s/s%d", second, i);
		remove(path);
	}
	rmdir(second);
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);

	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	register_class = need(objc, "objc_registerClassPair");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	push_pool = need(objc, "objc_autoreleasePoolPush");
	pop_pool = need(objc, "objc_autoreleasePoolPop");
	push_pool();
	if (!mkdtemp(probe_dir))
		die("mkdtemp probe_dir");

	SEND(id)(C("NSApplication"), S("sharedApplication"));
	Rect frame = { { 100, 100 }, { 420, 260 } };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
	id content = SEND(id)(window, S("contentView"));
	field = SEND(id, Rect)(SEND(id)(C("NSTextField"), S("alloc")), S("initWithFrame:"),
	    (Rect){ { 10, 200 }, { 300, 22 } });
	view = SEND(id, Rect)(SEND(id)(C("NSTextView"), S("alloc")), S("initWithFrame:"),
	    (Rect){ { 10, 10 }, { 400, 170 } });
	if (!window || !content || !field || !view)
		die("cannot make the objects");
	SEND(void, signed char)(field, S("setEditable:"), 1);
	SEND(void, id)(field, S("setStringValue:"), string(LINE));
	SEND(void, id)(content, S("addSubview:"), field);
	SEND(void, id)(content, S("addSubview:"), view);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	SEND(void, id)(field, S("selectText:"), 0);
	id editor = SEND(id)(field, S("currentEditor"));
	if (!editor)
		die("the text field has no field editor");

	edits("field", editor, in_a_field, COUNT(in_a_field));
	edits("view", view, in_a_view, COUNT(in_a_view));
	resources();
	escape();
	panels();
	panel_types_and_ends();
	hidden_window();
	moved_selections();
	panel_listing();
	rm_probe("key-bindings-probe.old");
	rm_probe("key-bindings-probe.new");
	rm_probe("key-bindings-probe-name");
	rm_probe("key-bindings-probe-name.txt");
	rm_probe("key-bindings-probe-name.md");
	rm_probe("key-bindings-probe-name.tar.gz");
	rm_probe("key-bindings-probe.new.txt");
	rm_probe("key-bindings-probe.new.md");
	rmdir(probe_dir);

	if (failed)
		printf("PROBE-FAIL key-bindings: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK key-bindings: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
