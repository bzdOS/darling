/* layer-redraw-probe: composites of a layer tree end when the delegate of a layer without contents changes another
 * layer every time it draws, and a mark made while drawing still goes to the next pass. The loop below is what a view
 * does: it composites again for as long as the tree reports a change.
 * Needs no compositor. The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "LAYER-REDRAW <case> ok|FAIL" and then "PROBE-OK layer-redraw: N cases" or
 * "PROBE-FAIL layer-redraw: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define PASS_LIMIT 20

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
static int pending, passes, draws;
static int marks_itself; /* how many more draws mark the drawn layer again */
static id sibling;       /* the draw marks this layer, when set */
static id context;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL layer-redraw: %s: %s\n", what, why ? why : "");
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
	printf("LAYER-REDRAW %s %s (passes %d, draws %d, pending %d)\n", name, ok ? "ok" : "FAIL", passes, draws, pending);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* the presenter of the tree: all it does with a change is remember that a composite is due */
static void tree_did_change(id self, SEL cmd) { pending = 1; }

static void draw_layer(id self, SEL cmd, id layer, void *ctx)
{
	draws++;
	if (marks_itself > 0) {
		marks_itself--;
		SEND(void)(layer, S("setNeedsDisplay"));
	}
	if (sibling)
		SEND(void)(sibling, S("setNeedsDisplay"));
}

static id new_layer(void)
{
	id layer = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));
	Rect frame = { 0, 0, 8, 8 };
	SEND(void, Rect)(layer, S("setFrame:"), frame);
	return layer;
}

static void mark(id layer) { SEND(void)(layer, S("setNeedsDisplay")); }

/* composite for as long as a composite is asked for */
static void composite(id root)
{
	passes = draws = 0;
	do {
		pending = 0;
		SEND(void, id)(root, S("renderInContext:"), context);
		passes++;
	} while (pending && passes < PASS_LIMIT);
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *graphics = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW | RTLD_GLOBAL);
	void *quartz = dlopen(FW "QuartzCore.framework/Versions/A/QuartzCore", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !cf || !foundation || !graphics || !quartz)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	void *(*space_create)(void) = need(graphics, "CGColorSpaceCreateDeviceRGB");
	id (*bitmap_create)(void *, size_t, size_t, size_t, size_t, void *, uint32_t) =
		need(graphics, "CGBitmapContextCreate");
	pool_push();

	id observer_class = allocate_class(C("NSObject"), "RedrawProbePresenter", 0);
	add_method(observer_class, S("_layerTreeDidChange"), (void *)tree_did_change, "v16@0:8");
	register_class(observer_class);
	id delegate_class = allocate_class(C("NSObject"), "RedrawProbeDelegate", 0);
	add_method(delegate_class, S("drawLayer:inContext:"), (void *)draw_layer, "v32@0:8@16^v24");
	register_class(delegate_class);

	id presenter = SEND(id)(SEND(id)(C("RedrawProbePresenter"), S("alloc")), S("init"));
	id delegate = SEND(id)(SEND(id)(C("RedrawProbeDelegate"), S("alloc")), S("init"));
	context = bitmap_create(0, 16, 16, 8, 64, space_create(), 1 /* kCGImageAlphaPremultipliedLast */);
	if (!context)
		die("no bitmap context");

	id root = new_layer(), drawn = new_layer(), other = new_layer();
	SEND(void, id)(root, S("_setDisplayObserver:"), presenter);
	SEND(void, id)(drawn, S("setDelegate:"), delegate);
	SEND(void, id)(root, S("addSublayer:"), drawn);
	SEND(void, id)(root, S("addSublayer:"), other);

	/* never marked: CoreAnimation would not draw it at all, so what it changes while drawn asks for nothing */
	sibling = other;
	composite(root);
	res("never-marked-layer", passes == 1 && draws == 1);

	/* the draw after the mark is heard and asks for one more composite; that one repeats the draw and ends it */
	mark(drawn);
	composite(root);
	res("composites-end", passes == 2 && draws == 2);

	/* and they stay ended however often something else composites the tree */
	composite(root);
	res("repeated-draw-is-quiet", passes == 1 && draws == 1);

	/* a layer that marks itself while drawn is drawn again in the next pass, each time it does */
	sibling = 0;
	marks_itself = 3;
	mark(drawn);
	composite(root);
	res("mark-inside-goes-to-the-next-pass", passes == 4 && draws == 4);

	/* -displayIfNeeded takes the mark without drawing into a frame: the draw that follows is still the marked one */
	sibling = other;
	mark(drawn);
	SEND(void)(drawn, S("displayIfNeeded"));
	composite(root);
	res("display-before-the-composite", passes == 2 && draws == 2);

	/* a change made outside any draw is heard as before */
	sibling = 0;
	pending = 0;
	mark(other);
	passes = draws = 0;
	res("change-outside-a-draw", pending == 1);

	if (failed)
		printf("PROBE-FAIL layer-redraw: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK layer-redraw: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
