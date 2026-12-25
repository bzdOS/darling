/* sheet-end-probe: sheets close like macOS: an endSheet: on a sheet attached to no window does
 * nothing; the return code reaches the handler; two sheets for one window show one after the other;
 * ending a waiting sheet leaves the first one; the sheet is key while shown and the parent after;
 * ending a sheet from inside its handler works. Needs a Wayland compositor. The only link dependency
 * is libSystem; everything else is loaded at run time.
 * Prints "SHEET-END <case> ok|FAIL" and then "PROBE-OK sheet-end: N cases" or
 * "PROBE-FAIL sheet-end: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { Point at; Size size; } Rect;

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
	printf("PROBE-FAIL sheet-end: %s: %s\n", what, why ? why : "");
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

static void res(const char *name, int ok, const char *fmt, ...)
{
	if (ok)
		printf("SHEET-END %s ok\n", name);
	else {
		printf("SHEET-END %s FAIL ", name);
		va_list ap;
		va_start(ap, fmt);
		vprintf(fmt, ap);
		va_end(ap);
		printf("\n");
	}
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void *alloc_class, *add_method, *register_class;

static id app, run_mode;
static id parent;
static id sheetA, sheetB, sheetC, sheetX, sheetUnattached;
static id delegate;
static int began_c;
static int end_from_handler;

static int handler_count;
static int code_seq[16], code_seq_n;
static id sheet_seq[16];
static int sheet_seq_n;
static void *last_context;
static id last_sheet;

static void reset_counters(void)
{
	handler_count = 0;
	code_seq_n = 0;
	sheet_seq_n = 0;
	last_context = 0;
	last_sheet = 0;
	began_c = 0;
	end_from_handler = 0;
}

static double seconds(void)
{
	return SEND(double)(SEND(id)(C("NSProcessInfo"), S("processInfo")), S("systemUptime"));
}

static void turn(void)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.05);
	id event = SEND(id, unsigned long, id, id, signed char)(app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"),
	    ~0UL, until, run_mode, 1);
	if (event)
		SEND(void, id)(app, S("sendEvent:"), event);
}

static void pump(double time)
{
	for (double end = seconds() + time; seconds() < end;)
		turn();
}

static void did_end(id self, SEL cmd, id sheet, long code, void *ctx)
{
	handler_count++;
	if (code_seq_n < 16)
		code_seq[code_seq_n++] = (int)code;
	if (sheet_seq_n < 16)
		sheet_seq[sheet_seq_n++] = sheet;
	last_sheet = sheet;
	last_context = ctx;

	if (sheet == sheetA && !began_c && end_from_handler) {
		began_c = 1;
		SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
		    sheetC, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), (void *)0xC0C0);
		SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetC, 7L);
	}
}

static Rect frame = { { 100, 100 }, { 400, 300 } };

static id make_sheet(void)
{
	id s = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), frame, 1UL, 2UL, 0);
	SEND(void, signed char)(s, S("setReleasedWhenClosed:"), 0);
	return s;
}

/* The key-window case, run once with no keyboard on the seat (the compositor activates by configure) and once
 * after make_input_devices() gives the seat a virtual keyboard (wl_keyboard.enter drives the same change). */
static void key_window_case(const char *case_name)
{
	reset_counters();
	id keySheet = make_sheet();
	SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    keySheet, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), (void *)0);
	{
	    double until = seconds() + 3.0;
	    while (seconds() < until && !SEND(signed char)(keySheet, S("isKeyWindow")))
		turn();
	}
	int sheet_key = SEND(signed char)(keySheet, S("isKeyWindow"));
	SEND(void, id, long)(app, S("endSheet:returnCode:"), keySheet, 0L);
	{
	    double until = seconds() + 3.0;
	    while (seconds() < until && !SEND(signed char)(parent, S("isKeyWindow")))
		turn();
	}
	int parent_key = SEND(signed char)(parent, S("isKeyWindow"));
	res(case_name, sheet_key && parent_key, "sheet_key=%d parent_key=%d", sheet_key, parent_key);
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
	alloc_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	register_class = need(objc, "objc_registerClassPair");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");

	parent = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
	    S("initWithContentRect:styleMask:backing:defer:"), frame, 15UL, 2UL, 0);
	SEND(void, signed char)(parent, S("setReleasedWhenClosed:"), 0);
	SEND(void, id)(parent, S("makeKeyAndOrderFront:"), 0);
	pump(0.2);

	id delegate_class = ((id (*)(id, const char *, unsigned long))alloc_class)(C("NSObject"),
	    "SheetEndProbeDelegate", 0);
	((signed char (*)(id, SEL, void *, const char *))add_method)(delegate_class,
	    S("sheetDidEnd:returnCode:contextInfo:"), (void *)did_end, "v@:@l^v");
	((void (*)(id))register_class)(delegate_class);
	delegate = SEND(id)(SEND(id)(delegate_class, S("alloc")), S("init"));

	sheetA = make_sheet();
	sheetB = make_sheet();
	sheetC = make_sheet();
	sheetX = make_sheet();
	sheetUnattached = make_sheet();

	/* case: unattached */
	reset_counters();
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetUnattached, 99L);
	res("unattached", handler_count == 0, "handler_count=%d", handler_count);

	/* case: return-code */
	reset_counters();
	void *ctx = (void *)0x1234;
	SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    sheetX, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), ctx);
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetX, 42L);
	res("return-code", handler_count == 1 && code_seq_n == 1 && code_seq[0] == 42 && last_context == ctx,
	    "handler_count=%d code_seq_n=%d code0=%d ctx_match=%d", handler_count, code_seq_n, code_seq[0], last_context == ctx);

	/* case: sheet-is-attached */
	reset_counters();
	SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    sheetX, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), (void *)0);
	pump(0.1);
	int attached_ok = (SEND(id)(parent, S("attachedSheet")) == sheetX) &&
	    SEND(signed char)(sheetX, S("isVisible"));
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetX, 0L);
	pump(0.1);
	int detached_ok = (SEND(id)(parent, S("attachedSheet")) == 0) &&
	    !SEND(signed char)(sheetX, S("isVisible"));
	res("sheet-is-attached", attached_ok && detached_ok, "attached_ok=%d detached_ok=%d", attached_ok, detached_ok);

	/* case: two-sheets-one-after-the-other */
	reset_counters();
	SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    sheetA, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), (void *)0);
	pump(0.1);
	SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    sheetB, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), (void *)0);
	pump(0.1);
	int queued_ok = (SEND(id)(parent, S("attachedSheet")) == sheetA) &&
	    SEND(signed char)(sheetA, S("isVisible")) && !SEND(signed char)(sheetB, S("isVisible"));
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetA, 1L);
	pump(0.1);
	int after_first = (SEND(id)(parent, S("attachedSheet")) == sheetB) &&
	    SEND(signed char)(sheetB, S("isVisible"));
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetB, 2L);
	pump(0.1);
	int order_ok = (sheet_seq_n == 2 && sheet_seq[0] == sheetA && sheet_seq[1] == sheetB);
	res("two-sheets-one-after-the-other", queued_ok && after_first && order_ok,
	    "queued=%d after_first=%d order=%d", queued_ok, after_first, order_ok);

	/* case: end-of-a-waiting-sheet */
	reset_counters();
	SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    sheetA, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), (void *)0);
	pump(0.1);
	SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    sheetB, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), (void *)0);
	pump(0.1);
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetB, 3L);
	pump(0.1);
	int b_ended = (handler_count == 1 && sheet_seq[0] == sheetB);
	int a_remains = (SEND(id)(parent, S("attachedSheet")) == sheetA);
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetA, 4L);
	pump(0.1);
	int b_not_shown = (SEND(id)(parent, S("attachedSheet")) == 0);
	res("end-of-a-waiting-sheet", b_ended && a_remains && b_not_shown,
	    "ended=%d remains=%d not_shown=%d", b_ended, a_remains, b_not_shown);

	/* case: key-window, twice: no keyboard on the seat, then with a virtual keyboard */
	key_window_case("key-window");
	make_input_devices();
	key_window_case("key-window-virtual");

	/* case: end-from-the-handler */
	reset_counters();
	SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    sheetA, parent, delegate, S("sheetDidEnd:returnCode:contextInfo:"), (void *)0);
	end_from_handler = 1;
	SEND(void, id, long)(app, S("endSheet:returnCode:"), sheetA, 5L);
	pump(0.1);
	int nested_ok = (handler_count >= 2 && sheet_seq_n >= 2 && sheet_seq[0] == sheetA && sheet_seq[1] == sheetC);
	res("end-from-the-handler", nested_ok, "nested_ok=%d", nested_ok);

	if (failed)
		printf("PROBE-FAIL sheet-end: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK sheet-end: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
