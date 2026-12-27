/* iosurface-seed-probe: an IOSurface frame reaches window pixels even when the producer mutates
 * the surface in place without notifying the layer and without advancing the seed. Covers four
 * sites: O2Image contents, direct displayRectIgnoringOpacity:, nested sublayers of a layer tree,
 * and a read-only unlock that keeps the seed. Needs a Wayland compositor: WAYLAND_DISPLAY and
 * XDG_RUNTIME_DIR. Prints "IOSURFACE-SEED <case> ok|FAIL (...)" and then
 * "PROBE-OK iosurface-seed: N cases" or "PROBE-FAIL iosurface-seed: F of N cases failed";
 * exit code 0 / 1. PROBE-LINK: none; every framework is opened at run time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include <mach/mach_time.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double x, y; } Point;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id (*pool_push)(void);
static void (*pool_pop)(void *);
static signed char (*add_method)(id, SEL, void *, const char *);
static id (*allocate_class)(id, const char *, size_t);
static void (*register_class)(id);

static void *(*cg_color_space_device_rgb)(void);
static void (*cg_color_space_release)(void *);
static void *(*cg_bitmap_context_create)(void *, size_t, size_t, size_t, size_t,
                                         void *, uint32_t);
static void (*cg_context_release)(void *);
static unsigned char *(*cg_bitmap_context_get_data)(void *);
static size_t (*cg_bitmap_context_get_height)(void *);
static size_t (*cg_bitmap_context_get_stride)(void *);
static void *(*cg_bitmap_image)(void *);
static void (*cg_fill_color)(void *, double, double, double, double);
static void (*cg_fill_rect)(void *, Rect);

static void *(*surface_create)(void *);
static int (*surface_lock)(void *, unsigned int, unsigned int *);
static int (*surface_unlock)(void *, unsigned int, unsigned int *);
static unsigned char *(*surface_base)(void *);
static unsigned long (*surface_row_bytes)(void *);
static uint32_t (*surface_seed)(void *);
static void (**width_key)(void);
static void (**height_key)(void);
static void (**row_key)(void);
static void (**format_key)(void);
static void (**alloc_key)(void);
static void *io_lib;
static int32_t (*surface_get_use_count)(void *);
static void (*attach_image_surface)(id, void *);

static void *lookup(const char *name)
{
	return dlsym(io_lib, name);
}

#define SIDE 64
#define STRIDE (SIDE * 4)
#define BITMAP_INFO (2 | (2 << 12))
enum { RED, GREEN, BLUE };

static id app, default_mode, window, content, host;
static id parent_layer, sub_layer;
static int draws, failed, total;

static void die(const char *what)
{
	printf("PROBE-FAIL iosurface-seed: %s (%s)\n", what,
			dlerror() ? dlerror() : "");
	fflush(stdout);
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *p = dlsym(lib, name);

	if (p == NULL)
		die(name);
	return p;
}

static void *open_lib(const char *path)
{
	void *h = dlopen(path, 2 /* RTLD_LAZY | RTLD_GLOBAL */);

	if (h == NULL)
		die(path);
	return h;
}

static double now(void)
{
	static mach_timebase_info_data_t timebase;

	if (timebase.denom == 0)
		mach_timebase_info(&timebase);
	return (double)mach_absolute_time() * timebase.numer / timebase.denom / 1e9;
}

static void draw_content(id self, SEL cmd, Rect dirty)
{
	void *port = SEND(void *)(SEND(id)(C("NSGraphicsContext"), S("currentContext")),
			S("graphicsPort"));
	Rect all = { 0, 0, 2000, 2000 };

	(void)cmd;
	(void)dirty;
	draws++;
	cg_fill_color(port, 0.9, 0.9, 0.9, 1);
	cg_fill_rect(port, all);
}

static signed char is_opaque(id self, SEL cmd)
{
	(void)cmd;
	return self == content;
}

static void turn(void)
{
	void *pool = pool_push();
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.002);
	id event = SEND(id, unsigned long, id, id, signed char)(app,
			S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until,
			default_mode, 1);

	if (event)
		SEND(void, id)(app, S("sendEvent:"), event);
	pool_pop(pool);
}

static void pump(double seconds)
{
	double end = now() + seconds;

	do
		turn();
	while (now() < end);
}

/* the pixel of the window under a point of the host view */
static uint32_t pixel(double x, double y)
{
	Point at = { x, y };
	Point in_window = SEND(Point, Point, id)(host, S("convertPoint:toView:"), at, 0);
	void *port = SEND(void *)(SEND(id)(window, S("graphicsContext")), S("graphicsPort"));
	size_t stride = cg_bitmap_context_get_stride(port);
	size_t row = cg_bitmap_context_get_height(port) - 1 - (size_t)in_window.y;
	uint32_t value;

	memcpy(&value, cg_bitmap_context_get_data(port) + row * stride +
			(size_t)in_window.x * 4, 4);
	return value;
}

static int colour_of(uint32_t p)
{
	unsigned r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;

	if (r > 170 && g < 80 && b < 80)
		return RED;
	if (g > 170 && r < 80 && b < 80)
		return GREEN;
	if (b > 170 && r < 80 && g < 80)
		return BLUE;
	return -1;
}

static void res(const char *name, int ok, const char *detail)
{
	printf("IOSURFACE-SEED %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void write_surface_bytes(id surface, unsigned char b, unsigned char g,
                                unsigned char r)
{
	unsigned char *base = surface_base(surface);
	size_t stride = surface_row_bytes(surface);

	if (base == NULL)
		die("IOSurfaceGetBaseAddress");
	for (int y = 0; y < SIDE; y++)
		for (int x = 0; x < SIDE; x++) {
			unsigned char *q = base + (size_t)y * stride + (size_t)x * 4;

			q[0] = b;
			q[1] = g;
			q[2] = r;
			q[3] = 0xff;
		}
}

static void fill_surface(id surface, unsigned char b, unsigned char g,
                         unsigned char r, unsigned int options)
{
	if (surface_lock(surface, options, NULL) != 0)
		die("IOSurfaceLock");
	write_surface_bytes(surface, b, g, r);
	if (surface_unlock(surface, options, NULL) != 0)
		die("IOSurfaceUnlock");
}

static id make_surface(unsigned char b, unsigned char g, unsigned char r)
{
	id props = SEND(id)(SEND(id)(C("NSMutableDictionary"), S("dictionary")), S("retain"));
	id num = SEND(id, int)(C("NSNumber"), S("numberWithInt:"), SIDE);
	id surface;

	SEND(void, void *, void *)(props, S("setObject:forKey:"), num, *width_key);
	num = SEND(id, int)(C("NSNumber"), S("numberWithInt:"), SIDE);
	SEND(void, void *, void *)(props, S("setObject:forKey:"), num, *height_key);
	num = SEND(id, int)(C("NSNumber"), S("numberWithInt:"), STRIDE);
	SEND(void, void *, void *)(props, S("setObject:forKey:"), num, *row_key);
	num = SEND(id, int)(C("NSNumber"), S("numberWithInt:"), (int)'BGRA');
	SEND(void, void *, void *)(props, S("setObject:forKey:"), num, *format_key);
	num = SEND(id, int)(C("NSNumber"), S("numberWithInt:"), STRIDE * SIDE);
	SEND(void, void *, void *)(props, S("setObject:forKey:"), num, *alloc_key);
	surface = (id)surface_create(props);
	if (surface == NULL)
		die("IOSurfaceCreate");
	fill_surface(surface, b, g, r, 0);
	SEND(void)(props, S("release"));
	return surface;
}

/* an O2Image that holds a copy of the surface's pixels and knows the surface's seed */
static id copied_surface_image(id surface)
{
	void *space = cg_color_space_device_rgb();
	void *ctx = cg_bitmap_context_create(NULL, SIDE, SIDE, 8, STRIDE, space,
			BITMAP_INFO);
	id layer = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));
	Rect box = { 0, 0, SIDE, SIDE };
	id image;

	if (ctx == NULL)
		die("CGBitmapContextCreate");
	SEND(void, Rect)(layer, S("setFrame:"), box);
	SEND(void, id)(layer, S("setContents:"), surface);
	SEND(void, void *, int, double)(layer, S("_renderInContext:flipped:alpha:"),
			ctx, 0, 1.0);
	image = (id)cg_bitmap_image(ctx);
	if (image == NULL)
		die("CGBitmapContextCreateImage");
	attach_image_surface(image, surface);
	cg_context_release(ctx);
	cg_color_space_release(space);
	SEND(void)(layer, S("release"));
	return image;
}

int main(void)
{
	void *objc = open_lib("/usr/lib/libobjc.A.dylib");
	void *cf = open_lib(FW "CoreFoundation.framework/Versions/A/CoreFoundation");
	void *foundation = open_lib(FW "Foundation.framework/Versions/C/Foundation");
	void *graphics = open_lib(FW "CoreGraphics.framework/Versions/A/CoreGraphics");
	void *quartz = open_lib(FW "QuartzCore.framework/Versions/A/QuartzCore");
	void *appkit = open_lib(FW "AppKit.framework/Versions/C/AppKit");
	void *io = open_lib(FW "IOSurface.framework/Versions/A/IOSurface");
	Rect small = { 200, 180, 20, 20 };

	io_lib = io;
	int was_red;

	(void)cf;
	(void)appkit;
	dlopen("/usr/lib/AppKitExtras.dylib", 2);
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	register_class = need(objc, "objc_registerClassPair");
	cg_color_space_device_rgb = need(graphics, "CGColorSpaceCreateDeviceRGB");
	cg_color_space_release = need(graphics, "CGColorSpaceRelease");
	cg_bitmap_context_create = need(graphics, "CGBitmapContextCreate");
	cg_context_release = need(graphics, "CGContextRelease");
	cg_bitmap_context_get_data = need(graphics, "CGBitmapContextGetData");
	cg_bitmap_context_get_height = need(graphics, "CGBitmapContextGetHeight");
	cg_bitmap_context_get_stride = need(graphics, "CGBitmapContextGetBytesPerRow");
	cg_bitmap_image = need(graphics, "CGBitmapContextCreateImage");
	cg_fill_color = need(graphics, "CGContextSetRGBFillColor");
	cg_fill_rect = need(graphics, "CGContextFillRect");
	surface_create = need(io, "IOSurfaceCreate");
	surface_lock = need(io, "IOSurfaceLock");
	surface_unlock = need(io, "IOSurfaceUnlock");
	surface_base = need(io, "IOSurfaceGetBaseAddress");
	surface_row_bytes = need(io, "IOSurfaceGetBytesPerRow");
	surface_seed = need(io, "IOSurfaceGetSeed");
	width_key = need(io, "kIOSurfaceWidth");
	height_key = need(io, "kIOSurfaceHeight");
	row_key = need(io, "kIOSurfaceBytesPerRow");
	format_key = need(io, "kIOSurfacePixelFormat");
	alloc_key = need(io, "kIOSurfaceAllocSize");
	surface_get_use_count = need(io, "IOSurfaceGetUseCount");
	attach_image_surface = need(quartz, "_CALayerAttachIOSurfaceToImage");

	pool_push();

	id view_class = allocate_class(C("NSView"), "SeedProbeView", 0);

	add_method(view_class, S("drawRect:"), (void *)draw_content,
			"v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
	add_method(view_class, S("isOpaque"), (void *)is_opaque, "c16@0:8");
	register_class(view_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	Rect frame = { 100, 100, 320, 240 };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(
			SEND(id)(C("NSWindow"), S("alloc")),
			S("initWithContentRect:styleMask:backing:defer:"), frame, 15, 2, 0);
	if (window == NULL)
		die("no window");
	Rect content_frame = { 0, 0, 320, 240 };
	content = SEND(id, Rect)(SEND(id)(C("SeedProbeView"), S("alloc")),
			S("initWithFrame:"), content_frame);
	Rect host_frame = { 10, 10, 100, 80 };
	host = SEND(id, Rect)(SEND(id)(C("SeedProbeView"), S("alloc")),
			S("initWithFrame:"), host_frame);
	SEND(void, id)(window, S("setContentView:"), content);
	SEND(void, id)(content, S("addSubview:"), host);
	parent_layer = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));
	sub_layer = SEND(id)(SEND(id)(C("CALayer"), S("alloc")), S("init"));
	Rect box = { 0, 0, SIDE, SIDE };
	SEND(void, Rect)(parent_layer, S("setFrame:"), box);
	SEND(void, Rect)(sub_layer, S("setFrame:"), box);
	SEND(void, id)(parent_layer, S("addSublayer:"), sub_layer);
	SEND(void, id)(host, S("setLayer:"), parent_layer);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(1.5);
	if (!draws)
		die("the window was never drawn");

	/* site 1: O2Image contents backed by an IOSurface, seed checked on the copied bytes */
	id surface = make_surface(0x00, 0x00, 0xff);
	id image = copied_surface_image(surface);
	void *(*surface_copy_for_base)(const void *) = lookup("IOSurfaceCopyForBaseAddress");

	SEND(void, id)(parent_layer, S("setContents:"), image);
	pump(0.3);
	was_red = colour_of(pixel(32, 32)) == RED;
	int pinned = surface_get_use_count(surface) > 0;
	fill_surface(surface, 0x00, 0xff, 0x00, 0);
	SEND(void)(SEND(id)(content, S("superview")), S("_presentPendingLayers"));
	pump(0.3);
	res("o2image-seed", surface_copy_for_base != NULL && was_red && pinned &&
			colour_of(pixel(32, 32)) == GREEN,
			"window pixels follow the seed of the surface behind the image");

	/* site 2: a direct display of an unrelated rect composites the IOSurface layer */
	SEND(void, id)(parent_layer, S("setContents:"), surface);
	fill_surface(surface, 0x00, 0x00, 0xff, 0);
	pump(0.3);
	SEND(void, Rect)(content, S("displayRectIgnoringOpacity:"), small);
	was_red = colour_of(pixel(32, 32)) == RED;
	fill_surface(surface, 0x00, 0xff, 0x00, 0);
	SEND(void, Rect)(content, S("displayRectIgnoringOpacity:"), small);
	res("composite-drawn-rect", was_red && colour_of(pixel(32, 32)) == GREEN,
			"window pixels follow an in-place write on a direct display pass");

	/* site 3: an IOSurface on a sublayer is found by the layer tree walk */
	SEND(void, id)(parent_layer, S("setContents:"), (id)0);
	id sub_surface = make_surface(0x00, 0x00, 0xff);

	SEND(void, id)(sub_layer, S("setContents:"), sub_surface);
	pump(0.3);
	was_red = colour_of(pixel(32, 32)) == RED;
	fill_surface(sub_surface, 0x00, 0xff, 0x00, 0);
	SEND(void)(SEND(id)(content, S("superview")), S("_presentPendingLayers"));
	res("sublayer-tree", was_red && colour_of(pixel(32, 32)) == GREEN,
			"window pixels follow an in-place write on a nested sublayer");

	/* site 4: a read-only unlock keeps the seed, and the guard still refreshes the window */
	SEND(void, id)(sub_layer, S("setContents:"), (id)0);
	SEND(void, id)(parent_layer, S("setContents:"), surface);
	fill_surface(surface, 0x00, 0x00, 0xff, 0);
	pump(0.3);
	was_red = colour_of(pixel(32, 32)) == RED;
	uint32_t seed_before = surface_seed(surface);
	uint64_t *checks = (uint64_t *) lookup("_iosurface_readonly_unlock_seed_checks");
	uint64_t checks_before = checks != NULL ? *checks : 0;
	uint32_t lock_seed = 0, after_seed = 0;

	if (surface_lock(surface, 1, &lock_seed) != 0)
		die("IOSurfaceLock read only");
	write_surface_bytes(surface, 0x00, 0xff, 0x00);
	if (surface_unlock(surface, 1, &after_seed) != 0)
		die("IOSurfaceUnlock read only");
	uint32_t seed_after = surface_seed(surface);
	int seed_kept = checks != NULL && lock_seed == seed_before &&
			after_seed == seed_before && seed_after == seed_before &&
			*checks > checks_before;

	SEND(void)(SEND(id)(content, S("superview")), S("_presentPendingLayers"));
	res("readonly-unlock-seed", was_red && seed_kept &&
			colour_of(pixel(32, 32)) == GREEN,
			"read-only unlock kept the seed and the window shows the new bytes");

	/* An O2Image whose geometry/stride disagrees with the surface must be rejected, not read
	 * past the end of the surface allocation: the layer then shows nothing, that is the window
	 * behind it. The same image without a surface is drawn, so a refusal is told from a layer
	 * that never draws. */
	SEND(void, id)(parent_layer, S("setContents:"), (id)0);
	fill_surface(surface, 0x00, 0x00, 0xff, 0);
	pump(0.3);
	SEND(void)(SEND(id)(content, S("superview")), S("_presentPendingLayers"));
	pump(0.3);
	uint32_t behind = pixel(32, 32);
	void *mismatch_space = cg_color_space_device_rgb();
	unsigned char *mismatch_buf = calloc(1, STRIDE * 2 * SIDE * 2);
	for (size_t mi = 0; mi < (size_t)STRIDE * 2 * SIDE * 2; mi += 4) {
		mismatch_buf[mi + 0] = 0x00;
		mismatch_buf[mi + 1] = 0xff;
		mismatch_buf[mi + 2] = 0x00;
		mismatch_buf[mi + 3] = 0xff;
	}
	void *mismatch_ctx = cg_bitmap_context_create(mismatch_buf, SIDE * 2,
			SIDE * 2, 8, STRIDE * 2, mismatch_space, BITMAP_INFO);
	id mismatch_image = mismatch_ctx != NULL ? (id)cg_bitmap_image(mismatch_ctx) : (id)0;

	if (mismatch_image == (id)0)
		die("CGBitmapContextCreate mismatched geometry");
	SEND(void, id)(parent_layer, S("setContents:"), mismatch_image);
	SEND(void)(SEND(id)(content, S("superview")), S("_presentPendingLayers"));
	pump(0.3);
	int plain_drawn = colour_of(pixel(32, 32)) == GREEN;

	SEND(void, id)(parent_layer, S("setContents:"), (id)0);
	attach_image_surface(mismatch_image, surface);
	SEND(void, id)(parent_layer, S("setContents:"), mismatch_image);
	SEND(void)(SEND(id)(content, S("superview")), S("_presentPendingLayers"));
	pump(0.3);
	uint32_t refused = pixel(32, 32);
	int mismatch_refused = plain_drawn && colour_of(behind) == -1 && refused == behind;

	printf("IOSURFACE-SEED mismatch behind=%08x plain_drawn=%d refused=%08x\n",
			behind, plain_drawn, refused);

	SEND(void, id)(parent_layer, S("setContents:"), (id)0);
	cg_context_release(mismatch_ctx);
	free(mismatch_buf);
	cg_color_space_release(mismatch_space);
	res("o2image-geometry-mismatch", mismatch_refused,
			"an O2Image of wrong geometry is refused instead of reading past the surface");

	/* regression: an unbalanced unlock must fail without leaving pixelsLock held */
	uint32_t extra_before = surface_seed(surface);
	int extra_unlock = surface_unlock(surface, 0, NULL);
	int write_after = surface_lock(surface, 0, NULL);
	int extra_pass = extra_unlock == 5 && write_after == 0;

	if (write_after == 0) {
		write_surface_bytes(surface, 0x00, 0x00, 0xff);
		extra_pass = extra_pass && surface_unlock(surface, 0, NULL) == 0 &&
				surface_seed(surface) == extra_before + 1;
	}
	res("unbalanced-unlock", extra_pass,
			"extra unlock returns KERN_FAILURE and leaves the write lock usable");

	if (failed)
		printf("PROBE-FAIL iosurface-seed: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK iosurface-seed: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
