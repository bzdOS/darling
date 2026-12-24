/* appkit-color-conversion-probe: a colour and a secure field answer what they are asked. A conversion from RGB to
 * white is the luminance of the colour; it used to be the blue part alone, because of a comma in the place of a
 * plus. A colour of a catalog is the same after a program asked for it in another colour space; it used to become
 * the answer of the first conversion. And a secure field says that it takes no pictures, in the place of an exception.
 * No compositor is needed. The only link dependency is libSystem; everything else is loaded at run time.
 * Prints "COLOR-CONVERSION <case> ok|FAIL" and then "PROBE-OK color-conversion: N cases" or
 * "PROBE-FAIL color-conversion: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static jmp_buf next;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL color-conversion: %s: %s\n", what, why ? why : "");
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
	printf("COLOR-CONVERSION %s %s%s\n", name, ok ? "ok" : "FAIL", note);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* an exception with no handler ends the case and not the probe: the rest still has something to say */
static void raised(id exception)
{
	id reason = SEND(id)(exception, S("reason"));
	printf("COLOR-CONVERSION raised: %s\n", reason ? SEND(const char *)(reason, S("UTF8String")) : "no reason");
	longjmp(next, 1);
}
#define CASE(name, ok) do { if (setjmp(next) == 0) res(name, ok, ""); else res(name, 0, " (exception)"); } while (0)

static id string(const char *text) { return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text); }

static int near(double got, double want)
{
	double off = got > want ? got - want : want - got;
	if (off < 0.01)
		return 1;
	printf("COLOR-CONVERSION got=%f want=%f\n", got, want);
	return 0;
}

static id orange(void)
{
	return SEND(id, double, double, double, double)(C("NSColor"), S("colorWithDeviceRed:green:blue:alpha:"),
	    1.0, 0.5, 0.0, 1.0);
}

static id in_space(id color, const char *space)
{
	id made = SEND(id, id)(color, S("colorUsingColorSpaceName:"), string(space));
	if (!made)
		printf("COLOR-CONVERSION no colour in %s\n", space);
	return made;
}

static int is_luminance(id color)
{
	id white = in_space(color, "NSDeviceWhiteColorSpace");
	return white && near(SEND(double)(white, S("whiteComponent")), 0.299 + 0.587 * 0.5);
}

static int is_orange(id color)
{
	id rgb = in_space(color, "NSDeviceRGBColorSpace");
	return rgb && near(SEND(double)(rgb, S("redComponent")), 1.0) &
	    near(SEND(double)(rgb, S("greenComponent")), 0.5) & near(SEND(double)(rgb, S("blueComponent")), 0.0);
}

static int survives(void)
{
	/* made directly: the usual way looks into the list of system colours, and that takes a display */
	id color = SEND(id, id, id, id)(SEND(id)(C("NSColor_catalog"), S("alloc")),
	    S("initWithCatalogName:colorName:color:"), string("Probe"), string("orange"), orange());
	if (!color)
		return 0;
	void *inner = pool_push();
	in_space(color, "NSDeviceWhiteColorSpace");
	pool_pop(inner);
	return is_orange(color);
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
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	void (*set_handler)(void (*)(id)) = need(foundation, "NSSetUncaughtExceptionHandler");
	pool_push();
	set_handler(raised);
	if (!C("NSColor") || !C("NSColor_catalog") || !C("NSSecureTextView"))
		die("a class is missing");

	CASE("rgb-to-rgb-is-the-same", is_orange(orange()));
	CASE("rgb-to-white-is-the-luminance", is_luminance(orange()));
	CASE("a-catalog-colour-survives-a-conversion", survives());
	/* the view is not initialized: that takes a display, and the answer does not depend on it */
	CASE("a-secure-field-takes-no-pictures", SEND(signed char)(SEND(id)(C("NSSecureTextView"), S("alloc")),
	    S("importsGraphics")) == 0);

	if (failed)
		printf("PROBE-FAIL color-conversion: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK color-conversion: %d cases\n", total);
	return failed != 0;
}
