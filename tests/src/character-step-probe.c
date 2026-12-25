/* character-step-probe: NSTextView moves the insertion point, the selection and deletion over a whole composed
 * character (surrogate pair or base with combining marks) instead of a single UTF-16 code unit.
 * Prints "CHARACTER-STEP <case> ok|FAIL" and then "PROBE-OK character-step: N cases" or
 * "PROBE-FAIL character-step: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL character-step: %s: %s\n", what, why ? why : "");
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
	printf("CHARACTER-STEP %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static id string(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static id view, window;

static int check_text(const char *expected)
{
	const char *got = SEND(const char *)(SEND(id)(view, S("string")), S("UTF8String"));
	return got && !strcmp(got, expected);
}

static Range selected(void)
{
	return SEND(Range)(view, S("selectedRange"));
}

static void put(const char *text, unsigned long at, unsigned long length)
{
	SEND(void, id)(view, S("setString:"), string(text));
	SEND(void, Range)(view, S("setSelectedRange:"), (Range){ at, length });
}

/* sends one action and compares the text and the selection which follow it */
static void act(const char *name, const char *action, const char *text, unsigned long at, unsigned long length)
{
	SEND(void, id)(view, S(action), 0);
	Range r = selected();
	int ok = check_text(text) && r.at == at && r.length == length;
	if (!ok)
		printf("CHARACTER-STEP %s: got %lu+%lu, expected %lu+%lu with \"%s\"\n",
		    name, r.at, r.length, at, length, text);
	res(name, ok);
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
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	SEND(id)(C("NSApplication"), S("sharedApplication"));
	Rect frame = { { 100, 100 }, { 420, 260 } };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
	id content = SEND(id)(window, S("contentView"));
	view = SEND(id, Rect)(SEND(id)(C("NSTextView"), S("alloc")), S("initWithFrame:"),
	    (Rect){ { 10, 10 }, { 400, 170 } });
	if (!window || !content || !view)
		die("cannot make the objects");
	SEND(void, id)(content, S("addSubview:"), view);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);

	/* moveRight: walks over the emoji as one step */
	{
		SEND(void, id)(view, S("setString:"), string("a😀b"));
		SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 0, 0 });
		unsigned long expected[] = { 1, 3, 4 };
		int ok = 1;
		for (int i = 0; i < 3; i++) {
			SEND(void, id)(view, S("moveRight:"), 0);
			Range r = selected();
			if (r.at != expected[i] || r.length != 0) {
				printf("CHARACTER-STEP move-right-through-emoji: got %lu+%lu, expected %lu+0\n",
				    r.at, r.length, expected[i]);
				ok = 0;
			}
		}
		res("move-right-through-emoji", ok);
	}

	/* moveLeft: walks back over the emoji as one step */
	{
		SEND(void, id)(view, S("setString:"), string("a😀b"));
		SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 4, 0 });
		unsigned long expected[] = { 3, 1, 0 };
		int ok = 1;
		for (int i = 0; i < 3; i++) {
			SEND(void, id)(view, S("moveLeft:"), 0);
			Range r = selected();
			if (r.at != expected[i] || r.length != 0) {
				printf("CHARACTER-STEP move-left-through-emoji: got %lu+%lu, expected %lu+0\n",
				    r.at, r.length, expected[i]);
				ok = 0;
			}
		}
		res("move-left-through-emoji", ok);
	}

	/* deleteBackward: removes the whole emoji */
	{
		SEND(void, id)(view, S("setString:"), string("a😀b"));
		SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 3, 0 });
		SEND(void, id)(view, S("deleteBackward:"), 0);
		int ok = check_text("ab") && selected().at == 1 && selected().length == 0;
		if (!ok)
			printf("CHARACTER-STEP delete-backward-emoji: text/selection wrong\n");
		res("delete-backward-emoji", ok);
	}

	/* deleteForward: removes the whole emoji */
	{
		SEND(void, id)(view, S("setString:"), string("a😀b"));
		SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 1, 0 });
		SEND(void, id)(view, S("deleteForward:"), 0);
		int ok = check_text("ab") && selected().at == 1 && selected().length == 0;
		if (!ok)
			printf("CHARACTER-STEP delete-forward-emoji: text/selection wrong\n");
		res("delete-forward-emoji", ok);
	}

	/* moveForwardAndModifySelection: selects the whole emoji (2 units) */
	{
		SEND(void, id)(view, S("setString:"), string("a😀b"));
		SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 1, 0 });
		SEND(void, id)(view, S("moveForwardAndModifySelection:"), 0);
		Range r = selected();
		int ok = r.at == 1 && r.length == 2;
		if (!ok)
			printf("CHARACTER-STEP select-emoji: got %lu+%lu, expected 1+2\n", r.at, r.length);
		res("select-emoji", ok);
	}

	/* Backspace after a base with a combining mark removes only the mark */
	{
		SEND(void, id)(view, S("setString:"), string("e\u0301"));
		SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 2, 0 });
		SEND(void, id)(view, S("deleteBackward:"), 0);
		int ok = check_text("e") && selected().at == 1 && selected().length == 0;
		if (!ok)
			printf("CHARACTER-STEP backspace-combining: text/selection wrong\n");
		res("backspace-combining", ok);
	}

	/* moveRight stops at the end of the text */
	{
		SEND(void, id)(view, S("setString:"), string("ab"));
		SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 2, 0 });
		SEND(void, id)(view, S("moveRight:"), 0);
		Range r = selected();
		int ok = r.at == 2 && r.length == 0;
		res("move-right-at-end", ok);
	}

	put("ae\u0301b", 1, 0);
	act("move-right-over-combining", "moveRight:", "ae\u0301b", 3, 0);
	act("move-left-over-combining", "moveLeft:", "ae\u0301b", 1, 0);

	put("e\u0301x", 0, 0);
	act("delete-forward-combining", "deleteForward:", "x", 0, 0);

	put("a😀b", 3, 0);
	act("select-backward-emoji", "moveBackwardAndModifySelection:", "a😀b", 1, 2);

	/* a selection which starts inside a sign shrinks to nothing, not below */
	put("a😀b", 2, 0);
	SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 2, 1 });
	act("shrink-back-inside-emoji", "moveBackwardAndModifySelection:", "a😀b", 2, 0);
	SEND(void, Range)(view, S("setSelectedRange:"), (Range){ 1, 1 });
	act("shrink-forward-inside-emoji", "moveForwardAndModifySelection:", "a😀b", 2, 0);

	/* with the insertion point between the halves neither deletion leaves one of them */
	put("a😀b", 2, 0);
	act("backspace-inside-emoji", "deleteBackward:", "ab", 1, 0);
	put("a😀b", 2, 0);
	act("delete-inside-emoji", "deleteForward:", "ab", 1, 0);

	/* a heart with its variation selector is one emoji */
	put("a\u2764\uFE0Fb", 3, 0);
	act("backspace-emoji-selector", "deleteBackward:", "ab", 1, 0);

	if (failed)
		printf("PROBE-FAIL character-step: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK character-step: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
