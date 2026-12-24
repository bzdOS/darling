/* layer-walk-probe: a walk over the sublayers of a layer keeps the array it started with, whatever the code it runs
 * does to that list: -setSublayers: releases the array it replaces. The list under a walk here is an array of a class of
 * the probe's own, which notes its release and keeps its memory, so a walk over a released array is seen and not
 * guessed from a crash.
 * Needs no compositor. The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "LAYER-WALK <case> ok|FAIL" and then "PROBE-OK layer-walk: N cases" or
 * "PROBE-FAIL layer-walk: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define WIDTH_SIZABLE 2 /* kCALayerWidthSizable */

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
/* NSFastEnumerationState */
typedef struct { unsigned long state; id *items; unsigned long *mutations; unsigned long extra[5]; } Walk;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static id (*allocate_class)(id, const char *, size_t);
static signed char (*add_method)(id, SEL, void *, const char *);
static void (*register_class)(id);
static id (*create_instance)(id, size_t);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static id context;

static id root, first, second, added;
static int list_releases; /* how often the list of the case was released for good */
static int released_in_walk; /* what was released while the walk was still on it */
static int draws;            /* of the second layer */

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL layer-walk: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void res(const char *name, int ok, int releases)
{
	printf("LAYER-WALK %s %s (released in the walk %d, released %d)\n", name, ok ? "ok" : "FAIL", released_in_walk,
	       releases);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* the list: the primitives of an array, two entries. Its release leaves the memory as it was */
static id list_items[2];
static unsigned long list_mutations;

static unsigned long list_count(id self, SEL cmd) { return 2; }
static id list_at(id self, SEL cmd, unsigned long i) { return list_items[i]; }
static id list_copy(id self, SEL cmd, void *zone) { return SEND(id)(self, S("retain")); }
static void list_dealloc(id self, SEL cmd) { list_releases++; }

static unsigned long list_walk(id self, SEL cmd, Walk *walk, id *buffer, unsigned long room)
{
	if (walk->state)
		return 0;
	walk->state = 1;
	walk->items = list_items;
	walk->mutations = &list_mutations;
	return 2;
}

static id new_layer(const char *class_name)
{
	id layer = SEND(id)(SEND(id)(C(class_name), S("alloc")), S("init"));
	Rect frame = { 0, 0, 8, 8 };
	SEND(void, Rect)(layer, S("setFrame:"), frame);
	return layer;
}

/* a new tree: the root shows the first and the second layer through a list of the probe's class */
static void plant(const char *first_class, id delegate)
{
	root = new_layer("CALayer");
	first = new_layer(first_class);
	second = new_layer("CALayer");
	added = new_layer("CALayer");
	SEND(void, id)(first, S("setDelegate:"), delegate);
	SEND(void, id)(second, S("setDelegate:"), delegate);
	list_items[0] = first;
	list_items[1] = second;
	id list = create_instance(C("WalkProbeList"), 0);
	SEND(void, id)(root, S("setSublayers:"), list);
	SEND(void)(list, S("release"));
	list_releases = released_in_walk = draws = 0;
}

static void render(void) { SEND(void, id)(root, S("renderInContext:"), context); }

/* the first layer takes itself out of the tree and puts another one in */
static void draw_layer(id self, SEL cmd, id layer, void *ctx)
{
	if (layer == second)
		draws++;
	if (layer == first) {
		SEND(void)(layer, S("removeFromSuperlayer"));
		SEND(void, id)(root, S("addSublayer:"), added);
		released_in_walk = list_releases;
	}
}

/* a layer that leaves the tree when it is given a new frame */
static void leaving_set_frame(id self, SEL cmd, Rect frame)
{
	if (self == first && SEND(id)(self, S("superlayer"))) {
		SEND(void)(self, S("removeFromSuperlayer"));
		released_in_walk = list_releases;
	}
}

static id define(const char *name, const char *parent)
{
	id cls = allocate_class(C(parent), name, 0);
	if (!cls)
		die(name);
	return cls;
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
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	register_class = need(objc, "objc_registerClassPair");
	create_instance = need(objc, "class_createInstance");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	void *(*space_create)(void) = need(graphics, "CGColorSpaceCreateDeviceRGB");
	id (*bitmap_create)(void *, size_t, size_t, size_t, size_t, void *, uint32_t) =
		need(graphics, "CGBitmapContextCreate");
	pool_push();

	id cls = define("WalkProbeList", "NSArray");
	add_method(cls, S("count"), (void *)list_count, "Q16@0:8");
	add_method(cls, S("objectAtIndex:"), (void *)list_at, "@24@0:8Q16");
	add_method(cls, S("copyWithZone:"), (void *)list_copy, "@24@0:8^v16");
	add_method(cls, S("countByEnumeratingWithState:objects:count:"), (void *)list_walk, "Q40@0:8^v16^@24Q32");
	add_method(cls, S("dealloc"), (void *)list_dealloc, "v16@0:8");
	register_class(cls);
	cls = define("WalkProbeLeavingLayer", "CALayer");
	add_method(cls, S("setFrame:"), (void *)leaving_set_frame, "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
	register_class(cls);
	cls = define("WalkProbeDelegate", "NSObject");
	add_method(cls, S("drawLayer:inContext:"), (void *)draw_layer, "v32@0:8@16^v24");
	register_class(cls);

	id delegate = SEND(id)(SEND(id)(C("WalkProbeDelegate"), S("alloc")), S("init"));
	context = bitmap_create(0, 16, 16, 8, 64, space_create(), 1 /* kCGImageAlphaPremultipliedLast */);
	if (!context)
		die("no bitmap context");

	/* a delegate edits the list while the tree is rendered: the walk goes on over the list it began with */
	void *pool = pool_push();
	plant("CALayer", delegate);
	render();
	pool_pop(pool);
	res("delegate-edits-while-rendered", released_in_walk == 0 && list_releases == 1 && draws == 1, list_releases);

	/* a sublayer leaves while the new size of the root lays the list out */
	pool = pool_push();
	plant("WalkProbeLeavingLayer", 0);
	SEND(void, unsigned int)(first, S("setAutoresizingMask:"), WIDTH_SIZABLE);
	Rect wider = { 0, 0, 16, 8 };
	SEND(void, Rect)(root, S("setBounds:"), wider);
	pool_pop(pool);
	res("sublayer-leaves-while-laid-out", released_in_walk == 0 && list_releases == 1, list_releases);

	/* the loop of an application over -sublayers that takes the layers out as it goes */
	pool = pool_push();
	plant("CALayer", 0);
	id walked = SEND(id)(root, S("sublayers"));
	SEND(void)(first, S("removeFromSuperlayer"));
	released_in_walk = list_releases;
	int same = SEND(unsigned long)(walked, S("count")) == 2;
	pool_pop(pool);
	res("loop-over-sublayers-removes", same && released_in_walk == 0 && list_releases == 1, list_releases);

	if (failed)
		printf("PROBE-FAIL layer-walk: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK layer-walk: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
