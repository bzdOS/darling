/* appkit-color-picker-defaults-probe: what a colour picker answers the colour panel when it overrides nothing. A new mode
 * and a new size of the panel are accepted, the tool tip is the name of the class, the smallest size follows the way the
 * view is resized, and a picker that takes no colour does not claim to.
 * The methods used to be abstract, so that the panel got an exception in the place of an answer.
 * The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "COLOR-PICKER <case> ok|FAIL" and then "PROBE-OK color-picker-defaults: N cases" or
 * "PROBE-FAIL color-picker-defaults: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double w, h; } Size;
typedef struct { double x, y, w, h; } Rect;

enum { WIDTH_SIZABLE = 2, HEIGHT_SIZABLE = 16 };

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static jmp_buf next;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL color-picker-defaults: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void res(const char *name, int ok, const char *note)
{
	printf("COLOR-PICKER %s %s%s\n", name, ok ? "ok" : "FAIL", note);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* an exception with no handler ends the case and not the probe: the rest still has something to say */
static void raised(id exception) { longjmp(next, 1); }
#define CASE(name, ok) do { if (setjmp(next) == 0) res(name, ok, ""); else res(name, 0, " (exception)"); } while (0)

static int smallest(id picker, unsigned long mask, double w, double h)
{
	id view = SEND(id)(C("NSView"), S("alloc"));
	view = SEND(id, Rect)(view, S("initWithFrame:"), (Rect){ 5, 6, 120, 90 });
	if (!view)
		return 0;
	SEND(void, unsigned long)(view, S("setAutoresizingMask:"), mask);
	SEND(void, id)(picker, S("setSubview:"), view);
	Size size = SEND(Size)(picker, S("minContentSize"));
	return size.w == w && size.h == h;
}

static int no_view(id picker)
{
	Size size = SEND(Size)(picker, S("minContentSize"));
	return size.w == 0 && size.h == 0;
}

static int tool_tip(id picker, const char *name)
{
	id tip = SEND(id)(picker, S("buttonToolTip"));
	const char *text = tip ? SEND(const char *)(tip, S("UTF8String")) : NULL;
	return text && !strcmp(text, name);
}

static int takes_colour(const char *class)
{
	return SEND(signed char, SEL)(C(class), S("instancesRespondToSelector:"), S("setColor:"));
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
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	void (*set_handler)(void (*)(id)) = need(foundation, "NSSetUncaughtExceptionHandler");
	pool_push();
	set_handler(raised);

	/* a class is realized by its first message, and the runtime refuses to subclass it before that */
	SEND(id)(C("NSColorPicker"), S("class"));
	register_class(allocate_class(C("NSColorPicker"), "DefaultsProbePicker", 0));

	/* there is no nib of that name: the picker says so in the log and goes on without a view */
	id picker = SEND(id)(C("DefaultsProbePicker"), S("alloc"));
	picker = SEND(id, unsigned long, id)(picker, S("initWithPickerMask:colorPanel:"), ~0ul, NULL);
	if (!picker)
		die("cannot make the picker");

	CASE("a-new-mode-is-accepted", (SEND(void, long)(picker, S("setMode:"), 1), 1));
	CASE("a-new-size-of-the-panel-is-accepted", (SEND(void, id)(picker, S("viewSizeChanged:"), NULL), 1));
	CASE("the-tool-tip-is-the-class", tool_tip(picker, "DefaultsProbePicker"));
	CASE("no-view-no-smallest-size", no_view(picker));
	CASE("a-fixed-view-keeps-its-size", smallest(picker, 0, 120, 90));
	CASE("a-view-that-grows-wide-keeps-its-height", smallest(picker, WIDTH_SIZABLE, 0, 90));
	CASE("a-view-that-grows-tall-keeps-its-width", smallest(picker, HEIGHT_SIZABLE, 120, 0));
	CASE("a-view-that-grows-both-ways-has-no-bound", smallest(picker, WIDTH_SIZABLE | HEIGHT_SIZABLE, 0, 0));
	CASE("a-picker-that-takes-no-colour-says-so", !takes_colour("DefaultsProbePicker"));
	CASE("a-picker-that-takes-a-colour-says-so", takes_colour("NSColorPickerWheel") &&
	     takes_colour("NSColorPickerSliders") && takes_colour("NSColorPickerColorList"));

	if (failed)
		printf("PROBE-FAIL color-picker-defaults: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK color-picker-defaults: %d cases\n", total);
	return failed != 0;
}
