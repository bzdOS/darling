/* image-representation-probe: an NSImage gives the picture that fits where it is drawn. The representation is chosen by
 * pixels (the context transform or NSImageHintCTM), CGImageForProposedRect: snapshots images and representations,
 * drawing handlers run at the destination's resolution, and bitmaps keep their pixels and point sizes.
 *
 * START_AI_HEADER
 * MODULE: tests/src/image-representation-probe.c
 * PURPOSE: the NSImage, NSImageRep, NSBitmapImageRep and NSGraphicsContext messages Chromium turns Cocoa pictures into
 *   its own with, checked pixel by pixel in bitmap contexts.
 * INTERFACE: sh build-freebsd/guest-probe.sh image-representation-probe 60
 *   IMAGEREP <case> ok|FAIL
 *   PROBE-OK image-representation-probe: N cases
 *   PROBE-FAIL image-representation-probe: F of N cases failed
 * The only link dependency is libSystem; everything else is loaded at run time, and no display is needed.
 * END_AI_HEADER */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef void *Ref;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double w, h; } Size;
typedef struct { double a, b, c, d, tx, ty; } Affine;
typedef signed char (^Handler)(Rect);

/* NSCompositingOperation and CGImageAlphaInfo */
enum { COPY = 1, SOURCE_OVER = 2, PREMULTIPLIED_LAST = 1 };

static void *msg;
static id (*get_class)(const char *);
static SEL (*selector)(const char *);
static Ref (*device_rgb)(void);
static Ref (*device_gray)(void);
static Ref (*bitmap_context)(void *, size_t, size_t, size_t, size_t, Ref, uint32_t);
static void (*translate_ctm)(Ref, double, double);
static void (*scale_ctm)(Ref, double, double);
static void (*draw_image)(Ref, Rect, Ref);
static void (*set_rgb)(Ref, double, double, double, double);
static void (*set_alpha)(Ref, double);
static void (*fill_rect)(Ref, Rect);
static Affine (*device_transform)(Ref);
static size_t (*image_width)(Ref);
static size_t (*image_height)(Ref);
static Ref (*image_retain)(Ref);
static id hint_ctm;

#define S(name) selector(name)
#define C(name) get_class(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static const unsigned char RED[4] = {255, 0, 0, 255}, GREEN[4] = {0, 255, 0, 255}, BLUE[4] = {0, 0, 255, 255},
			   CLEAR[4] = {0, 0, 0, 0};
static const Rect ZERO = {0, 0, 0, 0}, ALL16 = {0, 0, 16, 16};

static int failed, total;

static void check(const char *name, int ok)
{
	printf("IMAGEREP %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	failed += !ok;
}

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL image-representation-probe: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

static void load(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW);
	void *cg = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW);
	if (!objc || !cg || !appkit)
		die("cannot load the libraries");
	msg = need(objc, "objc_msgSend");
	get_class = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();
	device_rgb = need(cg, "CGColorSpaceCreateDeviceRGB");
	device_gray = need(cg, "CGColorSpaceCreateDeviceGray");
	bitmap_context = need(cg, "CGBitmapContextCreate");
	translate_ctm = need(cg, "CGContextTranslateCTM");
	scale_ctm = need(cg, "CGContextScaleCTM");
	draw_image = need(cg, "CGContextDrawImage");
	set_rgb = need(cg, "CGContextSetRGBFillColor");
	set_alpha = need(cg, "CGContextSetAlpha");
	fill_rect = need(cg, "CGContextFillRect");
	device_transform = need(cg, "CGContextGetUserSpaceToDeviceSpaceTransform");
	image_width = need(cg, "CGImageGetWidth");
	image_height = need(cg, "CGImageGetHeight");
	image_retain = need(cg, "CGImageRetain");
	hint_ctm = *(id *)need(appkit, "NSImageHintCTM");
}

/* a bitmap of the probe's own: its bytes are R, G, B, A, the top row first */
typedef struct { Ref context; int wide, high; unsigned char *bytes; } Canvas;

static Canvas canvas(int wide, int high)
{
	Canvas c = {0, wide, high, calloc((size_t)wide * high, 4)};
	c.context = bitmap_context(c.bytes, wide, high, 8, (size_t)wide * 4, device_rgb(), PREMULTIPLIED_LAST);
	if (!c.context)
		die("no bitmap context");
	return c;
}

/* the pixel, counted from the top left, within two steps of the colour */
static int at(const Canvas *c, int x, int y, const unsigned char *want)
{
	const unsigned char *got = c->bytes + ((size_t)y * c->wide + x) * 4;
	int i, ok = 1;
	for (i = 0; i < 4; i++)
		ok &= abs((int)got[i] - (int)want[i]) <= 2;
	if (!ok)
		printf("IMAGEREP   at %d,%d got %u %u %u %u, want %u %u %u %u\n", x, y, got[0], got[1], got[2], got[3],
		       want[0], want[1], want[2], want[3]);
	return ok;
}

/* a pixel of a CGImage, seen by drawing the whole image */
static int picture_is(Ref image, int x, int y, const unsigned char *want)
{
	if (!image)
		return 0;
	int wide = (int)image_width(image), high = (int)image_height(image);
	if (x >= wide || y >= high)
		return 0;
	Canvas c = canvas(wide, high);
	draw_image(c.context, (Rect){0, 0, wide, high}, image);
	return at(&c, x, y, want);
}

static id graphics(Ref context, int flipped)
{
	return SEND(id, Ref, signed char)(C("NSGraphicsContext"), S("graphicsContextWithGraphicsPort:flipped:"), context,
	    flipped);
}

static void use(id context) { SEND(void, id)(C("NSGraphicsContext"), S("setCurrentContext:"), context); }

static id current(void) { return SEND(id)(C("NSGraphicsContext"), S("currentContext")); }

/* the current context is the canvas; a flipped one counts y from its top */
static void draw_into(Canvas *c, int flipped, double scale)
{
	if (flipped) {
		translate_ctm(c->context, 0, c->high);
		scale_ctm(c->context, 1, -1);
	}
	scale_ctm(c->context, scale, scale);
	use(graphics(c->context, flipped));
}

/* rows are counted from the top of the bitmap */
static void paint(id rep, int left, int top, int right, int bottom, const unsigned char *colour)
{
	unsigned char *bytes = SEND(unsigned char *)(rep, S("bitmapData"));
	int stride = SEND(int)(rep, S("bytesPerRow")), x, y, i;
	for (y = top; y < bottom; y++)
		for (x = left; x < right; x++)
			for (i = 0; i < 4; i++)
				bytes[y * stride + x * 4 + i] = colour[i];
}

/* a bitmap representation of wide x high pixels, shown at width x height points, of one colour */
static id solid(long wide, long high, double width, double height, const unsigned char *colour)
{
	id name = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "NSDeviceRGBColorSpace");
	id rep = SEND(id, void *, long, long, long, long, signed char, signed char, id, long, long)(
	    SEND(id)(C("NSBitmapImageRep"), S("alloc")),
	    S("initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:"
	      "colorSpaceName:bytesPerRow:bitsPerPixel:"),
	    0, wide, high, 8, 4, 1, 0, name, 0, 0);
	if (!rep)
		die("no bitmap representation");
	SEND(void, Size)(rep, S("setSize:"), (Size){width, height});
	paint(rep, 0, 0, (int)wide, (int)high, colour);
	return rep;
}

static id image_of(double side, id first, id second)
{
	id image = SEND(id, Size)(SEND(id)(C("NSImage"), S("alloc")), S("initWithSize:"), (Size){side, side});
	SEND(void, id)(image, S("addRepresentation:"), first);
	if (second)
		SEND(void, id)(image, S("addRepresentation:"), second);
	return image;
}

static id hints_for_scale(double scale)
{
	id transform = SEND(id)(C("NSAffineTransform"), S("transform"));
	SEND(void, double)(transform, S("scaleBy:"), scale);
	return SEND(id, id, id)(C("NSDictionary"), S("dictionaryWithObject:forKey:"), transform, hint_ctm);
}

static id best(id image, id context, id hints)
{
	return SEND(id, Rect, id, id)(image, S("bestRepresentationForRect:context:hints:"), ALL16, context, hints);
}

static Ref snapshot(id picture, Rect *rect, id hints)
{
	return SEND(Ref, Rect *, id, id)(picture, S("CGImageForProposedRect:context:hints:"), rect, 0, hints);
}

/* START_PROBE_CHOICE */
static void choice_cases(id one, id two, id image)
{
	check("without-a-hint-the-1x-representation-is-chosen", best(image, 0, 0) == one);
	check("the-ctm-hint-chooses-the-2x-representation", best(image, 0, hints_for_scale(2)) == two);
	Canvas c = canvas(64, 64);
	scale_ctm(c.context, 2, 2);
	check("the-context-transform-chooses-the-2x-representation", best(image, graphics(c.context, 0), 0) == two);

	id near = solid(24, 24, 16, 16, BLUE), twice = solid(32, 32, 16, 16, GREEN);
	id other = image_of(16, near, twice);
	signed char matches = SEND(signed char)(other, S("matchesOnMultipleResolution"));
	check("a-whole-multiple-is-chosen-before-a-nearer-size", matches && best(other, 0, 0) == twice);
	SEND(void, signed char)(other, S("setMatchesOnMultipleResolution:"), 0);
	check("without-multiple-matching-the-nearest-larger-is-chosen", best(other, 0, 0) == near);
}
/* END_PROBE_CHOICE */

/* the drawing handler of the cases below fills the half of 8x8 points next to its origin */
static double handler_scale;

static Handler fill_half = ^signed char(Rect wanted) {
	Ref port = SEND(Ref)(current(), S("graphicsPort"));
	double a = device_transform(port).a;
	handler_scale = a < 0 ? -a : a;
	set_rgb(port, 0, 0, 1, 1);
	fill_rect(port, (Rect){0, 0, 8, 4});
	return 1;
};

static id drawn_image(int flipped)
{
	return SEND(id, Size, signed char, Handler)(C("NSImage"), S("imageWithSize:flipped:drawingHandler:"), (Size){8, 8},
	    flipped, fill_half);
}

/* START_PROBE_SNAPSHOTS */
static void snapshot_cases(id two, id image)
{
	Ref picture = snapshot(image, 0, 0);
	check("an-image-gives-a-cgimage", picture && image_width(picture) == 16 && picture_is(picture, 8, 8, RED));
	picture = snapshot(image, 0, hints_for_scale(2));
	check("the-cgimage-follows-the-ctm-hint",
	    picture && image_width(picture) == 32 && picture_is(picture, 16, 16, GREEN));
	picture = snapshot(two, 0, 0);
	check("a-bitmap-representation-gives-its-cgimage",
	    picture && image_width(picture) == 32 && picture_is(picture, 16, 16, GREEN));

	id drawn = drawn_image(0);
	handler_scale = 0;
	picture = snapshot(drawn, 0, hints_for_scale(2));
	check("a-drawing-handler-draws-at-the-scale-asked-for", picture && image_width(picture) == 16 &&
	    handler_scale == 2 && picture_is(picture, 8, 12, BLUE) && picture_is(picture, 8, 3, CLEAR));
	picture = snapshot(drawn_image(1), 0, hints_for_scale(2));
	check("a-flipped-drawing-handler-draws-from-the-top",
	    picture && picture_is(picture, 8, 3, BLUE) && picture_is(picture, 8, 12, CLEAR));
	Rect rect = {0.25, 0.25, 4, 4};
	picture = snapshot(drawn, &rect, hints_for_scale(2));
	check("the-proposed-rect-grows-to-whole-pixels", picture && image_width(picture) == 9 &&
	    image_height(picture) == 9 && rect.x == 0 && rect.y == 0 && rect.w == 4.5 && rect.h == 4.5);
}
/* END_PROBE_SNAPSHOTS */

/* START_PROBE_DRAWING */
static void drawing_cases(id image)
{
	Canvas c = canvas(32, 32);
	draw_into(&c, 0, 2);
	SEND(void, Rect, Rect, unsigned long, double)(image, S("drawInRect:fromRect:operation:fraction:"), ALL16, ZERO,
	    SOURCE_OVER, 1.0);
	check("drawing-into-a-2x-context-uses-the-2x-representation", at(&c, 16, 16, GREEN));

	c = canvas(16, 16);
	draw_into(&c, 0, 1);
	SEND(void, Rect)(image, S("drawInRect:"), ALL16);
	check("drawInRect-draws-the-image", at(&c, 8, 8, RED));

	/* red above green */
	id halves = solid(16, 16, 16, 16, RED);
	paint(halves, 0, 8, 16, 16, GREEN);
	c = canvas(16, 16);
	draw_into(&c, 1, 1);
	SEND(void, Rect, Rect, unsigned long, double, signed char, id)(image_of(16, halves, 0),
	    S("drawInRect:fromRect:operation:fraction:respectFlipped:hints:"), ALL16, ZERO, SOURCE_OVER, 1.0, 1, 0);
	check("an-image-stays-upright-in-a-flipped-context", at(&c, 8, 3, RED) && at(&c, 8, 12, GREEN));

	/* 32 pixels shown as 16 points, red left of green: the right half of the points is green */
	id sides = solid(32, 32, 16, 16, RED);
	paint(sides, 16, 0, 32, 32, GREEN);
	c = canvas(16, 16);
	draw_into(&c, 0, 1);
	SEND(signed char, Rect, Rect, unsigned long, double, signed char, id)(sides,
	    S("drawInRect:fromRect:operation:fraction:respectFlipped:hints:"), ALL16, (Rect){8, 0, 8, 16}, COPY, 1.0, 0,
	    0);
	check("a-representation-takes-its-source-rect-in-points", at(&c, 4, 8, GREEN) && at(&c, 12, 8, GREEN));

	id bar = solid(16, 8, 16, 8, RED);
	paint(bar, 0, 4, 16, 8, GREEN);
	c = canvas(16, 24);
	draw_into(&c, 1, 1);
	SEND(signed char, Rect, Rect, unsigned long, double, signed char, id)(bar,
	    S("drawInRect:fromRect:operation:fraction:respectFlipped:hints:"), (Rect){0, 8, 16, 8}, ZERO, SOURCE_OVER,
	    1.0, 1, 0);
	check("a-representation-stays-upright-away-from-the-origin",
	    at(&c, 8, 9, RED) && at(&c, 8, 14, GREEN) && at(&c, 8, 3, CLEAR));
	use(0);
}
/* END_PROBE_DRAWING */

/* the representations read back from the image's TIFF */
static id tiff_reps(id image)
{
	id data = SEND(id)(image, S("TIFFRepresentation"));
	return data ? SEND(id, id)(C("NSBitmapImageRep"), S("imageRepsWithData:"), data) : 0;
}

/* the i-th representation has side pixels shown as points points, and that colour in its middle */
static int rep_is(id reps, unsigned long i, int side, double points, const unsigned char *colour)
{
	if (!reps || SEND(unsigned long)(reps, S("count")) <= i)
		return 0;
	id rep = SEND(id, unsigned long)(reps, S("objectAtIndex:"), i);
	Size size = SEND(Size)(rep, S("size"));
	int wide = SEND(int)(rep, S("pixelsWide"));
	int ok = wide == side && size.w == points && size.h == points;
	if (!ok)
		printf("IMAGEREP   representation %lu: %d pixels, %g x %g points\n", i, wide, size.w, size.h);
	return ok && picture_is(SEND(Ref)(rep, S("CGImage")), side / 2, side / 2, colour);
}

/* START_PROBE_TIFF */
static void tiff_cases(id two, id image)
{
	id reps = tiff_reps(image_of(16, two, 0));
	check("tiff-keeps-the-size-in-points", rep_is(reps, 0, 32, 16, GREEN));
	reps = tiff_reps(image);
	check("tiff-holds-every-representation", reps && SEND(unsigned long)(reps, S("count")) == 2 &&
	    rep_is(reps, 0, 16, 16, RED) && rep_is(reps, 1, 32, 16, GREEN));
	reps = tiff_reps(drawn_image(0));
	id rep = reps && SEND(unsigned long)(reps, S("count")) == 1
	    ? SEND(id, unsigned long)(reps, S("objectAtIndex:"), 0) : 0;
	Ref picture = rep ? SEND(Ref)(rep, S("CGImage")) : 0;
	check("tiff-of-a-drawn-image", picture_is(picture, 4, 6, BLUE) && picture_is(picture, 4, 1, CLEAR));
}
/* END_PROBE_TIFF */

/* START_PROBE_BITMAP */
static void bitmap_cases(id two)
{
	id original = solid(4, 4, 4, 4, RED);
	id copy = SEND(id)(original, S("copy"));
	paint(copy, 0, 0, 4, 4, GREEN);
	unsigned char *bytes = SEND(unsigned char *)(original, S("bitmapData"));
	check("a-copy-owns-its-pixels", bytes[0] == 255 && bytes[1] == 0);

	id source = solid(4, 4, 4, 4, RED);
	Ref taken = SEND(Ref)(source, S("CGImage"));
	if (taken)
		image_retain(taken);
	paint(source, 0, 0, 4, 4, GREEN);
	check("a-cgimage-keeps-the-pixels-it-was-made-of", picture_is(taken, 1, 1, RED));

	id plain = solid(4, 4, 4, 4, RED);
	id srgb = SEND(id)(C("NSColorSpace"), S("sRGBColorSpace"));
	id tagged = SEND(id, id)(plain, S("bitmapImageRepByRetaggingWithColorSpace:"), srgb);
	check("retagging-keeps-the-pixels", tagged && picture_is(SEND(Ref)(tagged, S("CGImage")), 1, 1, RED));
	id gray = SEND(id, Ref)(SEND(id)(C("NSColorSpace"), S("alloc")), S("initWithCGColorSpace:"), device_gray());
	check("retagging-refuses-another-colour-model",
	    gray && SEND(id, id)(plain, S("bitmapImageRepByRetaggingWithColorSpace:"), gray) == 0);

	Ref pixels = SEND(Ref)(two, S("CGImage"));
	id made = SEND(id, Ref, Size)(SEND(id)(C("NSImage"), S("alloc")), S("initWithCGImage:size:"), pixels,
	    (Size){16, 16});
	id reps = made ? SEND(id)(made, S("representations")) : 0;
	id first = reps ? SEND(id, unsigned long)(reps, S("objectAtIndex:"), 0) : 0;
	Size size = first ? SEND(Size)(first, S("size")) : (Size){0, 0};
	check("the-representation-of-a-cgimage-has-the-size-given", size.w == 16 && size.h == 16);
	check("no-cgimage-makes-no-image", SEND(id, Ref, Size)(SEND(id)(C("NSImage"), S("alloc")),
	    S("initWithCGImage:size:"), 0, (Size){16, 16}) == 0);
}
/* END_PROBE_BITMAP */

/* START_PROBE_STATE_STACK */
static void state_cases(void)
{
	Canvas c = canvas(4, 4);
	use(0);
	SEND(void)(C("NSGraphicsContext"), S("saveGraphicsState"));
	use(graphics(c.context, 0));
	SEND(void)(C("NSGraphicsContext"), S("restoreGraphicsState"));
	check("restoring-brings-back-having-no-context", current() == 0);
}
/* END_PROBE_STATE_STACK */

/* START_PROBE_FRACTION_ALPHA */
/* A picture's fraction multiplies the canvas global alpha instead of replacing
   it: opaque red on a half-alpha canvas blends to 0.5 at fraction 1 and 0.25 at
   fraction 0.5. */
static void fraction_alpha_cases(id red)
{
	const unsigned char HALF_RED[4] = {255, 127, 127, 255};
	const unsigned char QUARTER_RED[4] = {255, 191, 191, 255};
	const unsigned char WHITE[4] = {255, 255, 255, 255};
	Canvas c = canvas(16, 16);

	set_rgb(c.context, 1, 1, 1, 1);
	fill_rect(c.context, (Rect){0, 0, 16, 16});
	set_alpha(c.context, 0.5);
	draw_into(&c, 0, 1);
	SEND(void, Rect, Rect, unsigned long, double)(red, S("drawInRect:fromRect:operation:fraction:"),
	    (Rect){0, 0, 8, 12}, ZERO, SOURCE_OVER, 1.0);
	SEND(void, Rect, Rect, unsigned long, double)(red, S("drawInRect:fromRect:operation:fraction:"),
	    (Rect){8, 0, 8, 12}, ZERO, SOURCE_OVER, 0.5);
	check("image-fraction-multiplies-global-alpha",
	    at(&c, 4, 8, HALF_RED) && at(&c, 12, 8, QUARTER_RED) && at(&c, 4, 2, WHITE));

	set_rgb(c.context, 1, 0, 0, 1);
	fill_rect(c.context, (Rect){0, 12, 16, 16});
	check("image-fraction-keeps-the-canvas-alpha", at(&c, 4, 1, HALF_RED));

	Canvas opaque = canvas(16, 16);
	set_rgb(opaque.context, 1, 1, 1, 1);
	fill_rect(opaque.context, (Rect){0, 0, 16, 16});
	draw_into(&opaque, 0, 1);
	SEND(void, Rect, Rect, unsigned long, double)(red, S("drawInRect:fromRect:operation:fraction:"),
	    (Rect){0, 0, 8, 12}, ZERO, SOURCE_OVER, 0.5);
	check("image-fraction-blends-on-an-opaque-canvas",
	    at(&opaque, 4, 8, HALF_RED) && at(&opaque, 4, 2, WHITE));
	use(0);
}
/* END_PROBE_FRACTION_ALPHA */

int main(void)
{
	load();

	id one = solid(16, 16, 16, 16, RED), two = solid(32, 32, 16, 16, GREEN);
	id image = image_of(16, one, two);

	choice_cases(one, two, image);
	snapshot_cases(two, image);
	drawing_cases(image);
	tiff_cases(two, image);
	bitmap_cases(two);
	state_cases();
	fraction_alpha_cases(image_of(16, one, 0));

	if (failed)
		printf("PROBE-FAIL image-representation-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK image-representation-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
