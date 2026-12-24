/* transaction-completion-probe: the completion block of a CATransaction runs when the animations added after it was
 * set have finished or were removed, and right after the commit when there are none; +completionBlock answers it;
 * each level of nested transactions has its own.
 * Needs no compositor. The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "COMPLETION <case> ok|FAIL" and then "PROBE-OK transaction-completion: N cases" or
 * "PROBE-FAIL transaction-completion: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef void (^Block)(void);
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static id (*string_create)(void *, const char *, uint32_t);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static int f, g;

static Block block_f = ^{ f++; };
static Block block_g = ^{ g++; };

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL transaction-completion: %s: %s\n", what, why ? why : "");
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
	printf("COMPLETION %s %s (F ran %d, G ran %d)\n", name, ok ? "ok" : "FAIL", f, g);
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

static void begin(void) { SEND(void)(C("CATransaction"), S("begin")); }
static void commit(void) { SEND(void)(C("CATransaction"), S("commit")); }
static void set_block(Block block) { SEND(void, Block)(C("CATransaction"), S("setCompletionBlock:"), block); }
static Block current_block(void) { return SEND(Block)(C("CATransaction"), S("completionBlock")); }

static id string(const char *text) { return string_create(0, text, 0x08000100 /* kCFStringEncodingUTF8 */); }

/* a layer that takes animations: it needs a context, which without a surface never draws a frame */
static id make_layer(void)
{
	id layer = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));
	Rect frame = { 0, 0, 100, 100 };
	id context = SEND(id, Rect)(SEND(id)(C("CALayerContext"), S("alloc")), S("initWithFrame:"), frame);
	SEND(void, id)(context, S("setLayer:"), layer);
	return layer;
}

static void animate(id layer, const char *key, double duration)
{
	id animation = SEND(id, id)(C("CABasicAnimation"), S("animationWithKeyPath:"), string("opacity"));
	SEND(void, double)(animation, S("setDuration:"), duration);
	SEND(void, id, id)(layer, S("addAnimation:forKey:"), animation, string(key));
}

static void remove_animation(id layer, const char *key)
{
	SEND(void, id)(layer, S("removeAnimationForKey:"), string(key));
}

/* a block of its own for one case, after the previous case has had its say */
static void start(void)
{
	pump(0.2);
	f = g = 0;
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *quartz = dlopen(FW "QuartzCore.framework/Versions/A/QuartzCore", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !cf || !foundation || !quartz)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	string_create = need(cf, "CFStringCreateWithCString");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	pool_push();

	id layer = make_layer(), bare = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));

	start();
	begin();
	set_block(block_f);
	int answered = current_block() == block_f;
	int early = f;
	commit();
	int inside = f;
	pump(0.3);
	res("no-animations", answered && early == 0 && inside == 0 && f == 1);

	start();
	begin();
	set_block(block_f);
	animate(bare, "a", 30);
	commit();
	pump(0.3);
	res("layer-without-context", f == 1);

	start();
	begin();
	set_block(block_f);
	animate(layer, "a", 0.8);
	commit();
	pump(0.3);
	early = f;
	pump(1.2);
	res("waits-for-the-duration", early == 0 && f == 1);
	remove_animation(layer, "a");
	pump(0.3);
	res("runs-once", f == 1);

	start();
	begin();
	set_block(block_f);
	animate(layer, "a", 30);
	animate(layer, "b", 30);
	commit();
	pump(0.3);
	early = f;
	remove_animation(layer, "a");
	pump(0.3);
	int one_left = f;
	SEND(void)(layer, S("removeAllAnimations"));
	inside = f;
	pump(0.3);
	res("waits-until-all-are-removed", early == 0 && one_left == 0 && inside == 0 && f == 1);

	start();
	begin();
	set_block(block_f);
	animate(layer, "a", 30);
	commit();
	begin();
	set_block(block_g);
	animate(layer, "a", 30);
	commit();
	pump(0.3);
	int replaced = f == 1 && g == 0;
	remove_animation(layer, "a");
	pump(0.3);
	res("replaced-animation-has-finished", replaced && g == 1);

	start();
	begin();
	animate(layer, "a", 30);
	set_block(block_f);
	commit();
	pump(0.3);
	res("earlier-animations-do-not-count", f == 1);
	remove_animation(layer, "a");

	/* another block in the same transaction: the first one keeps what it was waiting for, the second has nothing */
	start();
	begin();
	set_block(block_f);
	animate(layer, "a", 30);
	set_block(block_g);
	answered = current_block() == block_g;
	commit();
	pump(0.3);
	int apart = f == 0 && g == 1;
	remove_animation(layer, "a");
	pump(0.3);
	res("block-replaced", answered && apart && f == 1);

	start();
	begin();
	set_block(block_f);
	set_block(0);
	answered = current_block() == 0;
	pump(0.3);
	int at_once = f == 1;
	commit();
	pump(0.3);
	res("block-cleared", answered && at_once && f == 1);

	/* the inner block does not wait for what the outer transaction animates */
	start();
	begin();
	set_block(block_f);
	animate(layer, "a", 30);
	begin();
	answered = current_block() == 0;
	set_block(block_g);
	answered = answered && current_block() == block_g;
	commit();
	answered = answered && current_block() == block_f;
	commit();
	pump(0.3);
	apart = f == 0 && g == 1;
	remove_animation(layer, "a");
	pump(0.3);
	res("nested-blocks-apart", answered && apart && f == 1);

	/* what a nested transaction animates is part of the outer one */
	start();
	begin();
	set_block(block_f);
	begin();
	animate(layer, "a", 30);
	commit();
	commit();
	pump(0.3);
	early = f;
	remove_animation(layer, "a");
	pump(0.3);
	res("nested-animation-counts-outside", early == 0 && f == 1);

	/* without +begin: the run loop commits */
	start();
	set_block(block_f);
	answered = current_block() == block_f;
	inside = f;
	pump(0.3);
	res("implicit-transaction", answered && inside == 0 && f == 1);

	if (failed)
		printf("PROBE-FAIL transaction-completion: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK transaction-completion: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
