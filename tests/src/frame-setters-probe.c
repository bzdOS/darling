/* frame-setters-probe: a view that overrides only -setFrameSize: or -setFrameOrigin: hears of a change made through
 * -setFrame:, as in AppKit. A container that sizes its children in -setFrameSize: is the case that matters: without the
 * call its children keep the empty frame they were created with.
 * Needs no compositor. The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "FRAME-SETTERS <case> ok|FAIL" and then "PROBE-OK frame-setters: N cases" or
 * "PROBE-FAIL frame-setters: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { Point at; Size size; } Rect;
typedef struct { id receiver; id super; } Super;

static void *msg, *msg_stret, *msg_super;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)
#define RECT(object, name) ((Rect (*)(id, SEL))msg_stret)(object, S(name))

static int failed, total;
static int origins, sizes, notes;
static Size last_size;
static Point last_origin;
static id container, child; /* the container gives the child its own size, and only in -setFrameSize: */

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL frame-setters: %s: %s\n", what, why ? why : "");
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
	printf("FRAME-SETTERS %s %s (origins %d, sizes %d, notes %d)\n", name, ok ? "ok" : "FAIL", origins, sizes, notes);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
	origins = sizes = notes = 0;
}

static Rect rect(double x, double y, double w, double h)
{
	Rect r = { { x, y }, { w, h } };
	return r;
}

static int same(Rect a, double x, double y, double w, double h)
{
	return a.at.x == x && a.at.y == y && a.size.w == w && a.size.h == h;
}

static void set_origin(id self, SEL cmd, Point origin)
{
	Super up = { self, C("NSView") };
	origins++;
	last_origin = origin;
	((void (*)(Super *, SEL, Point))msg_super)(&up, cmd, origin);
}

static void set_size(id self, SEL cmd, Size size)
{
	Super up = { self, C("NSView") };
	sizes++;
	last_size = size;
	((void (*)(Super *, SEL, Size))msg_super)(&up, cmd, size);
	if (self == container)
		SEND(void, Rect)(child, S("setFrame:"), rect(0, 0, size.w, size.h));
}

static void resize_nothing(id self, SEL cmd, Size old) { }
static void frame_did_change(id self, SEL cmd, id note) { notes++; }

static id new_view(const char *class, Rect frame)
{
	return SEND(id, Rect)(SEND(id)(C(class), S("alloc")), S("initWithFrame:"), frame);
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
	msg_super = need(objc, "objc_msgSendSuper");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	id did_change = *(id *)need(appkit, "NSViewFrameDidChangeNotification");
	pool_push();

	/* a class is realized by its first message, and the runtime refuses to subclass it before that */
	SEND(id)(C("NSView"), S("class"));
	id view_class = allocate_class(C("NSView"), "FrameProbeView", 0);
	add_method(view_class, S("setFrameOrigin:"), (void *)set_origin, "v32@0:8{CGPoint=dd}16");
	add_method(view_class, S("setFrameSize:"), (void *)set_size, "v32@0:8{CGSize=dd}16");
	register_class(view_class);
	id container_class = allocate_class(view_class, "FrameProbeContainer", 0);
	add_method(container_class, S("resizeSubviewsWithOldSize:"), (void *)resize_nothing, "v32@0:8{CGSize=dd}16");
	register_class(container_class);
	id observer_class = allocate_class(C("NSObject"), "FrameProbeObserver", 0);
	add_method(observer_class, S("frameDidChange:"), (void *)frame_did_change, "v24@0:8@16");
	register_class(observer_class);

	id view = new_view("FrameProbeView", rect(0, 0, 10, 10));
	id observer = SEND(id)(SEND(id)(C("FrameProbeObserver"), S("alloc")), S("init"));
	id center = SEND(id)(C("NSNotificationCenter"), S("defaultCenter"));
	SEND(void, id, SEL, id, id)(center, S("addObserver:selector:name:object:"), observer, S("frameDidChange:"),
	                            did_change, view);
	origins = sizes = notes = 0;

	SEND(void, Rect)(view, S("setFrame:"), rect(3, 4, 50, 60));
	res("a-frame-reaches-both-setters", origins == 1 && sizes == 1 && last_origin.x == 3 && last_origin.y == 4 &&
	    last_size.w == 50 && last_size.h == 60 && same(RECT(view, "frame"), 3, 4, 50, 60) &&
	    same(RECT(view, "bounds"), 0, 0, 50, 60));

	SEND(void, Rect)(view, S("setFrame:"), rect(5, 6, 70, 80));
	res("a-frame-is-one-notification", notes == 1);

	SEND(void, Rect)(view, S("setFrame:"), rect(5, 6, 70, 80));
	res("the-same-frame-is-no-notification", notes == 0);

	SEND(void, Size)(view, S("setFrameSize:"), rect(0, 0, 20, 30).size);
	res("a-size-alone", notes == 1 && sizes == 1 && same(RECT(view, "frame"), 5, 6, 20, 30) &&
	    same(RECT(view, "bounds"), 0, 0, 20, 30));

	SEND(void, Point)(view, S("setFrameOrigin:"), rect(1, 2, 0, 0).at);
	res("an-origin-alone", notes == 1 && origins == 1 && same(RECT(view, "frame"), 1, 2, 20, 30) &&
	    same(RECT(view, "bounds"), 0, 0, 20, 30));

	/* bounds of half the frame stay half of it */
	SEND(void, Size)(view, S("setBoundsSize:"), rect(0, 0, 10, 15).size);
	SEND(void, Rect)(view, S("setFrame:"), rect(1, 2, 40, 80));
	res("the-scale-of-the-bounds-is-kept", same(RECT(view, "bounds"), 0, 0, 20, 40));

	/* a view that follows its superview is resized through its own setter */
	id parent = new_view("NSView", rect(0, 0, 100, 100));
	id follower = new_view("FrameProbeView", rect(0, 0, 100, 100));
	SEND(void, unsigned long)(follower, S("setAutoresizingMask:"), 2 | 16 /* width and height sizable */);
	SEND(void, id)(parent, S("addSubview:"), follower);
	origins = sizes = notes = 0;
	SEND(void, Rect)(parent, S("setFrame:"), rect(0, 0, 300, 200));
	res("a-follower-hears-of-its-size", sizes == 1 && same(RECT(follower, "frame"), 0, 0, 300, 200));

	/* created empty, its children sized nowhere but in its -setFrameSize: */
	container = new_view("FrameProbeContainer", rect(0, 0, 0, 0));
	child = new_view("NSView", rect(0, 0, 0, 0));
	SEND(void, id)(container, S("addSubview:"), child);
	origins = sizes = notes = 0;
	SEND(void, Rect)(container, S("setFrame:"), rect(0, 7, 1280, 531));
	res("a-container-sizes-its-child", sizes == 1 && same(RECT(child, "frame"), 0, 0, 1280, 531) &&
	    same(RECT(child, "bounds"), 0, 0, 1280, 531));

	if (failed)
		printf("PROBE-FAIL frame-setters: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK frame-setters: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
