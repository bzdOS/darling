/* opengl-property-copy-probe: NSOpenGLPixelBuffer stores the pixel size it is created with,
 * and gives it back. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "OPENGL-PROPERTY-COPY <case> ok|FAIL (...)" and then
 * "PROBE-OK opengl-property-copy: N cases" or "PROBE-FAIL opengl-property-copy: F of N cases failed";
 * exit code 0 / 1. */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef void *Class;
typedef long NSInteger;
typedef unsigned long NSUInteger;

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
	printf("PROBE-FAIL opengl-property-copy: %s%s%s\n", what, why ? ": " : "", why ? why : "");
	fflush(stdout);
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void res(const char *name, int ok, const char *detail)
{
	printf("OPENGL-PROPERTY-COPY %s %s%s%s%s\n", name, ok ? "ok" : "FAIL",
	    detail ? " (" : "", detail ? detail : "", detail ? ")" : "");
	fflush(stdout);
	total++;
	failed += !ok;
}

static void check_pixelbuffer(void)
{
	id pb = ((id (*)(id, SEL))msg)(C("NSOpenGLPixelBuffer"), S("alloc"));
	/* initWithTextureTarget:textureInternalFormat:textureMaxMipMapLevel:pixelsWide:pixelsHigh: */
	pb = ((id (*)(id, SEL, unsigned int, unsigned int, int, int, int))msg)(pb,
	    S("initWithTextureTarget:textureInternalFormat:textureMaxMipMapLevel:pixelsWide:pixelsHigh:"),
	    0x0DE1u /* GL_TEXTURE_2D */, 0x1908u /* GL_RGBA */, 0, 64, 32);
	{
		int wide = ((int (*)(id, SEL))msg)(pb, S("pixelsWide"));
		int high = ((int (*)(id, SEL))msg)(pb, S("pixelsHigh"));
		char d[64];
		snprintf(d, sizeof(d), "wide=%d high=%d", wide, high);
		res("pixelbuffer-wide", wide == 64, d);
		res("pixelbuffer-high", high == 32, d);
	}
	SEND(void)(pb, S("release"));
}

int main(void)
{
	void *foundation, *appkit, *objc, *cf;

	cf = dlopen(FW "CoreFoundation.framework/CoreFoundation", RTLD_LAZY | RTLD_GLOBAL);
	foundation = dlopen(FW "Foundation.framework/Foundation", RTLD_LAZY | RTLD_GLOBAL);
	appkit = dlopen(FW "AppKit.framework/AppKit", RTLD_LAZY | RTLD_GLOBAL);
	objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY | RTLD_GLOBAL);
	if (!objc)
		objc = dlopen("libobjc.so.4", RTLD_LAZY | RTLD_GLOBAL);
	(void)cf;
	if (!foundation || !appkit || !objc)
		die("framework load");

	msg = need(objc, "objc_msgSend");
	getClass = (id (*)(const char *))need(objc, "objc_getClass");
	selector = (SEL (*)(const char *))need(objc, "sel_registerName");

	/* bring classes into the runtime */
	SEND(void)(C("NSOpenGLPixelBuffer"), S("class"));

	check_pixelbuffer();

	if (failed)
		printf("PROBE-FAIL opengl-property-copy: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK opengl-property-copy: %d cases\n", total);
	fflush(stdout);
	return failed ? 1 : 0;
}
