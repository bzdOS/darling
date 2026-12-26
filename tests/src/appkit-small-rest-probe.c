/* appkit-small-rest-probe: NSView stores canDrawConcurrently (default NO) across
 * subclasses and keyed archives without logging an unimplemented method,
 * -[NSImage compositeToPoint:operation:fraction:] passes its fraction through to
 * the drawing path instead of forcing 1.0, and CGBitmapContextCreateWithData
 * creates a context and calls releaseCallback exactly once at release, not at
 * all for a refused format, and nil geometry strings or missing keyed geometry
 * keys give zero geometry without passing nil to NSScanner. The check
 * ("window-dealloc-not-retained-in-snapshot") moved to the window-notes probe,
 * which runs with a compositor.
 * Only libSystem is linked; libobjc, Foundation, AppKit and CoreGraphics are
 * loaded at run time. Prints "APPKIT-SMALL-REST <case> ok|FAIL" then
 * "PROBE-OK ..." or "PROBE-FAIL ..."; exit code 0 / 1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double a, b, c, d; } R;
typedef struct { double a, b; } P;
typedef struct { unsigned long a, b; } NR;

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static id (*allocate_class)(id, const char *, size_t);
static signed char (*add_method)(id, SEL, void *, const char *);
static void (*register_class)(id);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);

#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static double saw_fraction;
static int draw_calls;
static int callback_calls;
static void *callback_data;
static void *callback_info;

typedef void (*release_data_cb)(void *, void *);
static void *(*bitmap_create_with_data)(void *, size_t, size_t, size_t, size_t,
    void *, unsigned, release_data_cb, void *);
static void *(*bitmap_get_data)(void *);
static void (*context_release)(void *);
static void *(*rgb_color_space)(void);
static void (*color_space_release)(void *);
static R (*rect_from_string)(id);
static P (*size_from_string)(id);
static P (*point_from_string)(id);
static NR (*range_from_string)(id);

static void release_data_spy(void *info, void *data)
{
	callback_calls++;
	callback_info = info;
	callback_data = data;
}

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL appkit-small-rest: %s: %s\n", what, why ? why : "");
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
	printf("APPKIT-SMALL-REST %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void spy_draw(id self, SEL cmd, R rect, R source, int operation, double fraction)
{
	(void)self; (void)cmd; (void)rect; (void)source; (void)operation;
	draw_calls++;
	saw_fraction = fraction;
}

static signed char concurrent(id self) { return SEND(signed char)(self, S("canDrawConcurrently")); }
static void set_concurrent(id self, signed char flag) { SEND(void, signed char)(self, S("setCanDrawConcurrently:"), flag); }
static void release(id obj) { SEND(void)(obj, S("release")); }

static int default_is_no(void)
{
	id view = SEND(id, R)(SEND(id)(C("NSView"), S("alloc")),
	    S("initWithFrame:"), (R){0, 0, 8, 8});
	int ok = view != (id)0 && concurrent(view) == 0;
	release(view);
	return ok;
}

static int setter_is_stored(void)
{
	id view = SEND(id, R)(SEND(id)(C("NSView"), S("alloc")),
	    S("initWithFrame:"), (R){0, 0, 8, 8});
	int ok = 0;
	if (view) {
		set_concurrent(view, 1);
		ok = concurrent(view) != 0;
		set_concurrent(view, 0);
		ok = ok && concurrent(view) == 0;
		release(view);
	}
	return ok;
}

static int subclass_is_stored(void)
{
	id view = SEND(id, R)(SEND(id)(C("ProbeView"), S("alloc")),
	    S("initWithFrame:"), (R){0, 0, 8, 8});
	int ok = 0;
	if (view) {
		set_concurrent(view, 1);
		ok = concurrent(view) != 0;
		release(view);
	}
	return ok;
}

static int archive_round_trip(void)
{
	id view = SEND(id, R)(SEND(id)(C("NSView"), S("alloc")),
	    S("initWithFrame:"), (R){0, 0, 8, 8});
	id data, restored;
	int ok = 0;
	if (!view)
		return 0;
	set_concurrent(view, 1);
	data = SEND(id, id)(C("NSKeyedArchiver"), S("archivedDataWithRootObject:"), view);
	restored = data ? SEND(id, id)(C("NSKeyedUnarchiver"), S("unarchiveObjectWithData:"), data) : (id)0;
	ok = restored != (id)0 && concurrent(restored) != 0;
	release(view);
	return ok;
}

static int composite_honors_fraction(double fraction, double want)
{
	id image = SEND(id)(SEND(id)(C("ProbeImage"), S("alloc")), S("init"));
	int ok = 0;
	if (!image)
		return 0;
	draw_calls = 0;
	saw_fraction = -1.0;
	SEND(void, P, int, double)(image, S("compositeToPoint:operation:fraction:"),
	    (P){1, 1}, 1, fraction);
	ok = draw_calls == 1 && saw_fraction == want;
	release(image);
	return ok;
}

static int bitmap_with_data_releases_once(void)
{
	void *space = rgb_color_space();
	unsigned char *bytes = malloc(8 * 2);
	void *ctx;
	int ok = 0;

	if (!space || !bytes) {
		free(bytes);
		if (space)
			color_space_release(space);
		return 0;
	}
	bytes[0] = 0x11;
	callback_calls = 0;
	callback_data = (void *)0;
	callback_info = (void *)0;
	ctx = bitmap_create_with_data(bytes, 2, 2, 8, 8, space, 3,
	    release_data_spy, &callback_calls);
	ok = ctx != (void *)0 && bitmap_get_data(ctx) == bytes;
	context_release(ctx);
	ok = ok && callback_calls == 1 && callback_data == bytes &&
	    callback_info == &callback_calls;
	free(bytes);
	color_space_release(space);
	return ok;
}

static int bitmap_refused_format_no_callback(void)
{
	void *space = rgb_color_space();
	unsigned char *bytes = malloc(4 * 2);
	void *ctx;
	int ok = 0;

	if (!space || !bytes) {
		free(bytes);
		if (space)
			color_space_release(space);
		return 0;
	}
	callback_calls = 0;
	ctx = bitmap_create_with_data(bytes, 2, 2, 3, 4, space, 3,
	    release_data_spy, &callback_calls);
	ok = ctx == (void *)0 && callback_calls == 0;
	free(bytes);
	color_space_release(space);
	return ok;
}

static int bitmap_create_null_data_still_works(void)
{
	void *space = rgb_color_space();
	void *ctx;
	int ok = 0;

	if (!space)
		return 0;
	callback_calls = 0;
	ctx = bitmap_create_with_data((void *)0, 2, 2, 8, 0, space, 3,
	    release_data_spy, &callback_calls);
	ok = ctx != (void *)0 && bitmap_get_data(ctx) != (void *)0;
	context_release(ctx);
	ok = ok && callback_calls == 1 && callback_data == (void *)0;
	color_space_release(space);
	return ok;
}

static int call_without_nil_scanner_warning(void (*fn)(void *), void *ctx)
{
	FILE *capture = tmpfile();
	int saved = dup(2);
	char buf[4096];
	size_t n;
	int clean;

	if (!capture || saved < 0)
		die("cannot capture stderr");
	fflush(stderr);
	dup2(fileno(capture), 2);
	fn(ctx);
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	rewind(capture);
	n = fread(buf, 1, sizeof(buf) - 1, capture);
	buf[n] = 0;
	fclose(capture);
	clean = strstr(buf, "NSScanner: nil string argument") == NULL;
	return clean;
}

static void nil_geometry_calls(void *ctx)
{
	R r = rect_from_string((id)0);
	P s = size_from_string((id)0);
	P p = point_from_string((id)0);
	NR n = range_from_string((id)0);

	*(int *)ctx = r.a == 0 && r.b == 0 && r.c == 0 && r.d == 0 &&
	    s.a == 0 && s.b == 0 && p.a == 0 && p.b == 0 &&
	    n.a == 0 && n.b == 0;
}

static int nil_geometry_strings_no_warning(void)
{
	int values = 0;

	return call_without_nil_scanner_warning(nil_geometry_calls, &values) && values;
}

static void missing_key_calls(void *ctx)
{
	id dict = SEND(id)(C("NSDictionary"), S("dictionary"));
	id data = SEND(id, id)(C("NSKeyedArchiver"), S("archivedDataWithRootObject:"), dict);
	id decoder = SEND(id, id)(SEND(id)(C("NSKeyedUnarchiver"), S("alloc")),
	    S("initForReadingWithData:"), data);
	R r = {-1, -1, -1, -1};
	P s = SEND(P, id)(decoder, S("decodeSizeForKey:"),
	    SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "NSFrameSize"));
	P p = SEND(P, id)(decoder, S("decodePointForKey:"),
	    SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "NSOrigin"));

	/* A 32-byte rectangle comes back in memory, unlike the 16-byte size and point. */
	((void (*)(R *, id, SEL, id))msg_stret)(&r, decoder, S("decodeRectForKey:"),
	    SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "NSFrame"));
	SEND(void)(decoder, S("finishDecoding"));
	release(decoder);
	*(int *)ctx = r.a == 0 && r.b == 0 && r.c == 0 && r.d == 0 &&
	    s.a == 0 && s.b == 0 && p.a == 0 && p.b == 0;
}

static int missing_keyed_geometry_no_warning(void)
{
	int values = 0;

	return call_without_nil_scanner_warning(missing_key_calls, &values) && values;
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	void *cg = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW | RTLD_GLOBAL);
	id view_class, image_class;
	void *pool;

	if (!objc || !foundation || !appkit || !cg)
		die("cannot load the frameworks");
	bitmap_create_with_data = need(cg, "CGBitmapContextCreateWithData");
	bitmap_get_data = need(cg, "CGBitmapContextGetData");
	context_release = need(cg, "CGContextRelease");
	rgb_color_space = need(cg, "CGColorSpaceCreateDeviceRGB");
	color_space_release = need(cg, "CGColorSpaceRelease");
	rect_from_string = need(foundation, "NSRectFromString");
	size_from_string = need(foundation, "NSSizeFromString");
	point_from_string = need(foundation, "NSPointFromString");
	range_from_string = need(foundation, "NSRangeFromString");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	register_class = need(objc, "objc_registerClassPair");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	pool = pool_push();

	view_class = allocate_class(C("NSView"), "ProbeView", 0);
	image_class = allocate_class(C("NSImage"), "ProbeImage", 0);
	if (!view_class || !image_class)
		die("cannot allocate subclasses");
	if (!add_method(image_class,
	    S("drawInRect:fromRect:operation:fraction:respectFlipped:hints:"),
	    (void *)spy_draw,
	    "v96@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16{CGRect={CGPoint=dd}{CGSize=dd}}48i80d88"))
		die("cannot add the drawing spy");
	register_class(view_class);
	register_class(image_class);

	res("view-defaults-to-no-concurrent-drawing", default_is_no());
	res("view-stores-concurrent-drawing", setter_is_stored());
	res("view-subclass-stores-concurrent-drawing", subclass_is_stored());
	res("archive-round-trip-preserves-concurrent-drawing", archive_round_trip());
	res("composite-to-point-passes-fraction", composite_honors_fraction(0.25, 0.25));
	res("composite-to-point-full-fraction-unchanged", composite_honors_fraction(1.0, 1.0));
	res("bitmap-context-with-data-releases-once", bitmap_with_data_releases_once());
	res("bitmap-context-refused-format-no-callback", bitmap_refused_format_no_callback());
	res("bitmap-context-null-data-releases-once", bitmap_create_null_data_still_works());
	res("nil-geometry-strings-no-nil-scanner", nil_geometry_strings_no_warning());
	res("missing-keyed-geometry-no-nil-scanner", missing_keyed_geometry_no_warning());

	pool_pop(pool);
	if (failed)
		printf("PROBE-FAIL appkit-small-rest: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK appkit-small-rest: %d cases\n", total);
	return failed != 0;
}
