/* animation-delegate-probe: the delegate of an animation hears when it starts and when it stops, finished or taken
 * away; a layer keeps a copy of what it is given and drops it at its end or when it leaves every tree;
 * NSAnimationContext groups and runs completion handlers; a window has an animator.
 * Needs a Wayland compositor for the window cases: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is
 * libSystem; everything else is loaded at run time.
 * Prints "ANIMATION <case> ok|FAIL (...)" and then "PROBE-OK animation-delegate: N cases" or
 * "PROBE-FAIL animation-delegate: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef void (^Block)(void);
typedef void (^Changes)(id context);
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static void (*msg_stret)(Rect *, id, SEL);
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static id (*string_create)(void *, const char *, uint32_t);
static double (*media_time)(void);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static id delegate;
/* what the delegate and the completion block have heard since start() */
static int starts, stops, finished_stops, blocks, sequence, last_start, last_stop, last_block;

static void did_start(id self, SEL cmd, id animation)
{
	starts++;
	last_start = ++sequence;
}

static void did_stop(id self, SEL cmd, id animation, signed char finished)
{
	stops++;
	if (finished)
		finished_stops++;
	last_stop = ++sequence;
}

static Block completion = ^{
	blocks++;
	last_block = ++sequence;
};

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL animation-delegate: %s: %s\n", what, why ? why : "");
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
	printf("ANIMATION %s %s (starts %d, stops %d, finished %d, blocks %d)\n", name, ok ? "ok" : "FAIL",
	       starts, stops, finished_stops, blocks);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void pump(double seconds)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), seconds);
	while (SEND(double)(until, S("timeIntervalSinceNow")) > 0)
		SEND(void, id)(SEND(id)(C("NSRunLoop"), S("currentRunLoop")), S("runUntilDate:"), until);
}

/* nothing of the previous case is still to come */
static void start(void)
{
	pump(0.2);
	starts = stops = finished_stops = blocks = sequence = last_start = last_stop = last_block = 0;
}

static id string(const char *text) { return string_create(0, text, 0x08000100 /* kCFStringEncodingUTF8 */); }

static int same(id a, const char *b) { return a && SEND(signed char, id)(a, S("isEqualToString:"), string(b)); }

static id new_layer(void) { return SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init")); }

/* a layer that takes animations: it needs a context, which without a surface never draws a frame */
static id root_layer(void)
{
	id layer = new_layer();
	Rect frame = { 0, 0, 100, 100 };
	id context = SEND(id, Rect)(SEND(id)(C("CALayerContext"), S("alloc")), S("initWithFrame:"), frame);
	SEND(void, id)(context, S("setLayer:"), layer);
	return layer;
}

static id animation_of(double duration)
{
	id animation = SEND(id, id)(C("CABasicAnimation"), S("animationWithKeyPath:"), string("opacity"));
	SEND(void, double)(animation, S("setDuration:"), duration);
	SEND(void, id)(animation, S("setDelegate:"), delegate);
	return animation;
}

static void add(id layer, id animation, const char *key)
{
	SEND(void, id, id)(layer, S("addAnimation:forKey:"), animation, string(key));
}

static id held(id layer, const char *key) { return SEND(id, id)(layer, S("animationForKey:"), string(key)); }

static void remove_animation(id layer, const char *key)
{
	SEND(void, id)(layer, S("removeAnimationForKey:"), string(key));
}

static double duration_of_context(void)
{
	return SEND(double)(SEND(id)(C("NSAnimationContext"), S("currentContext")), S("duration"));
}

static void set_duration_of_context(double seconds)
{
	SEND(void, double)(SEND(id)(C("NSAnimationContext"), S("currentContext")), S("setDuration:"), seconds);
}

static void run_group(Changes changes, Block handler)
{
	SEND(void, Changes, Block)(C("NSAnimationContext"), S("runAnimationGroup:completionHandler:"), changes, handler);
}

static void layer_cases(void)
{
	id layer = root_layer();

	start();
	id animation = animation_of(0.3);
	SEND(void, id)(animation, S("setDelegate:"), 0);
	int defaults = SEND(signed char)(animation, S("isRemovedOnCompletion")) &&
		       SEND(double)(animation, S("speed")) == 1 && same(SEND(id)(animation, S("fillMode")), "removed");
	res("defaults", defaults);

	start();
	animation = animation_of(7);
	SEND(void, signed char)(animation, S("setRemovedOnCompletion:"), 0);
	SEND(void, id)(animation, S("setFillMode:"), string("forwards"));
	id copy = SEND(id)(animation, S("copy"));
	res("copy-carries-the-settings",
	    copy && copy != animation && SEND(double)(copy, S("duration")) == 7 &&
	    SEND(id)(copy, S("delegate")) == delegate && !SEND(signed char)(copy, S("isRemovedOnCompletion")) &&
	    same(SEND(id)(copy, S("fillMode")), "forwards") && same(SEND(id)(copy, S("keyPath")), "opacity"));

	start();
	animation = animation_of(30);
	add(layer, animation, "a");
	int inside = starts;
	SEND(void, double)(animation, S("setDuration:"), 9);
	id kept = held(layer, "a");
	res("layer-keeps-a-copy", kept && kept != animation && SEND(double)(kept, S("duration")) == 30);
	pump(0.3);
	res("starts-from-the-run-loop", inside == 0 && starts == 1 && stops == 0);
	remove_animation(layer, "a");
	inside = stops;
	pump(0.3);
	res("removed-before-the-end", inside == 0 && starts == 1 && stops == 1 && finished_stops == 0);

	start();
	add(layer, animation_of(0.4), "a");
	pump(0.2);
	int early = stops;
	pump(0.6);
	res("stops-at-the-end", early == 0 && starts == 1 && stops == 1 && finished_stops == 1);
	res("removed-on-completion", held(layer, "a") == 0);

	start();
	animation = animation_of(0.2);
	SEND(void, signed char)(animation, S("setRemovedOnCompletion:"), 0);
	add(layer, animation, "a");
	pump(0.6);
	int stayed = held(layer, "a") != 0;
	remove_animation(layer, "a");
	pump(0.3);
	res("stays-when-asked-to", stayed && stops == 1 && finished_stops == 1);

	start();
	animation = animation_of(0.2);
	SEND(void, double)(animation, S("setBeginTime:"), media_time() + 0.6);
	add(layer, animation, "a");
	pump(0.3);
	int before = starts + stops;
	pump(0.9);
	res("begins-later", before == 0 && starts == 1 && stops == 1 && finished_stops == 1);

	start();
	add(layer, animation_of(30), "a");
	pump(0.2);
	add(layer, animation_of(30), "a");
	pump(0.3);
	res("layer-replaces", starts == 2 && stops == 1 && finished_stops == 0 && last_stop < last_start);
	remove_animation(layer, "a");

	start();
	add(layer, animation_of(30), "a");
	add(layer, animation_of(30), "b");
	pump(0.2);
	SEND(void)(layer, S("removeAllAnimations"));
	pump(0.3);
	res("remove-all", stops == 2 && finished_stops == 0);

	id other = root_layer(), child = new_layer();
	SEND(void, id)(layer, S("addSublayer:"), child);
	start();
	add(child, animation_of(30), "a");
	pump(0.2);
	SEND(void, id)(other, S("addSublayer:"), child);
	pump(0.3);
	res("kept-when-moved", stops == 0 && held(child, "a") != 0);
	SEND(void)(child, S("removeFromSuperlayer"));
	pump(0.3);
	res("dropped-with-the-tree", stops == 1 && finished_stops == 0 && held(child, "a") == 0);

	start();
	SEND(void)(C("CATransaction"), S("begin"));
	SEND(void, Block)(C("CATransaction"), S("setCompletionBlock:"), completion);
	add(layer, animation_of(0.3), "a");
	SEND(void)(C("CATransaction"), S("commit"));
	pump(0.8);
	res("stop-comes-before-the-completion-block", stops == 1 && blocks == 1 && last_stop < last_block);
}

static id group_layer;

static void context_cases(void)
{
	start();
	double outside = duration_of_context();
	SEND(void)(C("NSAnimationContext"), S("beginGrouping"));
	set_duration_of_context(0.7);
	int inside = duration_of_context() == 0.7 && SEND(double)(C("CATransaction"), S("animationDuration")) == 0.7;
	SEND(void)(C("NSAnimationContext"), S("endGrouping"));
	res("context-grouping", inside && duration_of_context() == outside);

	group_layer = root_layer();
	start();
	run_group(^(id context) {
		add(group_layer, animation_of(0.4), "a");
	}, completion);
	pump(0.2);
	int early = blocks;
	pump(0.7);
	res("group-waits-for-its-animations", early == 0 && blocks == 1 && stops == 1);

	start();
	run_group(^(id context) {
	}, completion);
	int at_once = blocks;
	pump(0.3);
	res("group-with-nothing-animated", at_once == 0 && blocks == 1);
}

static id window;

static Rect window_frame(void)
{
	Rect frame = { 0, 0, 0, 0 };
	msg_stret(&frame, window, S("frame"));
	return frame;
}

static void set_alpha_animated(double alpha)
{
	SEND(void, double)(SEND(id)(window, S("animator")), S("setAlphaValue:"), alpha);
}

static void window_cases(void)
{
	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	Rect frame = { 100, 100, 200, 150 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
			S("initWithContentRect:styleMask:backing:defer:"), frame, 1 | 2 | 4 | 8, 2, 0);
	if (!window)
		die("no window");
	SEND(void, signed char)(window, S("setReleasedWhenClosed:"), 0);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1.0);

	start();
	id found = SEND(id, id)(window, S("animationForKey:"), string("alphaValue"));
	res("window-animation-for-key", found && same(SEND(id)(found, S("keyPath")), "alphaValue") &&
	    SEND(id, id)(window, S("animationForKey:"), string("title")) == 0);

	/* as a panel that closes itself once it has faded out does it */
	start();
	id fade = SEND(id)(found, S("copy"));
	SEND(void, id)(fade, S("setDelegate:"), delegate);
	SEND(void, double)(fade, S("setDuration:"), 0.3);
	SEND(void, id)(window, S("setAnimations:"), SEND(id, id, id)(C("NSDictionary"),
			S("dictionaryWithObject:forKey:"), fade, string("alphaValue")));
	set_alpha_animated(0.5);
	int set = SEND(double)(window, S("alphaValue")) == 0.5 && stops == 0;
	pump(0.7);
	res("animator-tells-the-delegate", set && starts == 1 && stops == 1 && finished_stops == 1);

	SEND(void, double)(fade, S("setDuration:"), 30);
	SEND(void, id)(window, S("setAnimations:"), SEND(id, id, id)(C("NSDictionary"),
			S("dictionaryWithObject:forKey:"), fade, string("alphaValue")));
	start();
	set_alpha_animated(0.7);
	pump(0.2);
	set_alpha_animated(1.0);
	pump(0.3);
	// the stop of the replaced animation is heard before the start of the one that replaces it
	res("animator-replaces", starts == 2 && stops == 1 && finished_stops == 0 && last_stop < last_start);
	SEND(void, id)(window, S("setAnimations:"), SEND(id)(C("NSDictionary"), S("dictionary")));

	start();
	Rect target = window_frame();
	target.w += 120;
	target.h += 80;
	/* the handler of a group, and an animated resize through the animator */
	Changes resize = ^(id context) {
		set_duration_of_context(0.4);
		SEND(void, Rect, signed char, signed char)(SEND(id)(window, S("animator")),
				S("setFrame:display:animate:"), target, 1, 1);
	};
	run_group(resize, completion);
	Rect now = window_frame();
	int resized = now.w == target.w && now.h == target.h;
	pump(0.2);
	int early = blocks;
	pump(0.8);
	res("animator-resizes-at-once-and-waits", resized && early == 0 && blocks == 1);
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *quartz = dlopen(FW "QuartzCore.framework/Versions/A/QuartzCore", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !cf || !foundation || !quartz || !appkit)
		die("cannot load the frameworks");
	/* the behaviour library of the product, which replaces the event wait of the backend */
	dlopen("/usr/lib/AppKitExtras.dylib", RTLD_NOW | RTLD_GLOBAL);
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	string_create = need(cf, "CFStringCreateWithCString");
	media_time = need(quartz, "CACurrentMediaTime");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	pool_push();

	id delegate_class = allocate_class(C("NSObject"), "AnimationProbeDelegate", 0);
	add_method(delegate_class, S("animationDidStart:"), (void *)did_start, "v24@0:8@16");
	add_method(delegate_class, S("animationDidStop:finished:"), (void *)did_stop, "v28@0:8@16c24");
	register_class(delegate_class);
	delegate = SEND(id)(SEND(id)(C("AnimationProbeDelegate"), S("alloc")), S("init"));

	layer_cases();
	context_cases();
	window_cases();

	if (failed)
		printf("PROBE-FAIL animation-delegate: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK animation-delegate: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
