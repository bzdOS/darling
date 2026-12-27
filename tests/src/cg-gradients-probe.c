/* cg-gradients-probe: CGContextDrawLinearGradient, CGContextDrawRadialGradient
 * and CGContextDrawTiledImage draw pixels instead of printing STUB. Gradients
 * carry three color stops built with CGGradientCreateWithColorComponents and
 * CGGradientCreateWithColors; options control extension before the start and
 * after the end location; clip masks limit gradient coverage. The rectangle of a
 * tiled image is one tile: the image is scaled to it and repeated over the whole
 * clip, whose box CGContextGetClipBoundingBox gives in user space.
 * Only libSystem is linked; CoreGraphics and CoreFoundation are resolved at
 * run time.
 * START_CG_GRADIENTS_PROBE
 * MODULE: tests/src/cg-gradients-probe.c
 * PURPOSE: verify the three CGContext drawing stubs against RGBA pixels of a
 *   bitmap context, including extension options, a mask, the phase, size and
 *   extent of the tiles and the box of the clip.
 * INTERFACE: sh build-freebsd/guest-probe.sh cg-gradients-probe 60
 * PRINTS: CGGRAD <case> ok|FAIL, then PROBE-OK cg-gradients-probe: N cases or
 *   PROBE-FAIL cg-gradients-probe: F of N cases failed; exit 0 / 1.
 * END_CG_GRADIENTS_PROBE */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CG_PATH "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"
#define CF_PATH "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"

typedef void *Ref;
typedef struct { double x, y, w, h; } R;
typedef struct { double x, y; } P;

enum { PLAST = 1 };
enum { W = 16, H = 16 };
enum { BEFORE = 1, AFTER = 2 };

static Ref (*pCreate)(void *, size_t, size_t, size_t, size_t, Ref, unsigned);
static void (*pRelease)(Ref);
static Ref (*pSpaceRGB)(void);
static Ref (*pSpaceGray)(void);
static void (*pSpaceRelease)(Ref);
static Ref (*pGradientCreate)(Ref, const double *, const double *, size_t);
static Ref (*pGradientCreateColors)(Ref, Ref, const double *);
static void (*pGradientRelease)(Ref);
static Ref (*pColorCreate)(Ref, const double *);
static void (*pColorRelease)(Ref);
static Ref (*pArrayCreate)(Ref, const void **, long, const void *);
static void (*pCFRelease)(Ref);
static const void *pArrayCallbacks;
static Ref (*pProvider)(void *, const void *, size_t, void *);
static void (*pProviderRelease)(Ref);
static Ref (*pImageCreate)(size_t, size_t, size_t, size_t, size_t, Ref, unsigned, Ref, const double *, _Bool, int);
static Ref (*pMaskCreate)(size_t, size_t, size_t, size_t, size_t, Ref, const double *, _Bool);
static void (*pImageRelease)(Ref);
static void (*pSetRGB)(Ref, double, double, double, double);
static void (*pFill)(Ref, R);
static void (*pClipMask)(Ref, R, Ref);
static void (*pDrawLinear)(Ref, Ref, P, P, unsigned);
static void (*pDrawRadial)(Ref, Ref, P, double, P, double, unsigned);
static void (*pDrawTiled)(Ref, R, Ref);
static void (*pClipRect)(Ref, R);
static R (*pClipBox)(Ref);
static R (*pRectToDevice)(Ref, R);
static R (*pRectToUser)(Ref, R);
static void (*pSave)(Ref);
static void (*pRestore)(Ref);
static void (*pTranslate)(Ref, double, double);
static void (*pScale)(Ref, double, double);

static Ref rgb;
static int failed, total;

static void check(const char *name, int ok)
{
	printf("CGGRAD %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	failed += !ok;
}

typedef struct { Ref ctx; unsigned char *bytes; } Canvas;

static Canvas canvas(void)
{
	Canvas c;
	c.bytes = calloc((size_t) W * H, 4);
	c.ctx = c.bytes ? pCreate(c.bytes, W, H, 8, W * 4, rgb, PLAST) : 0;
	if (!c.ctx) {
		printf("PROBE-FAIL cg-gradients-probe: no bitmap context\n");
		exit(1);
	}
	pSetRGB(c.ctx, 1, 1, 1, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	return c;
}

static void drop(Canvas *c)
{
	pRelease(c->ctx);
	free(c->bytes);
	c->ctx = 0;
	c->bytes = 0;
}

/* pixel at row y from the top of the bitmap (user y = H-1-y) */
static int at(const Canvas *c, int x, int y, int r, int g, int b, int tol)
{
	const unsigned char *got = c->bytes + ((size_t) y * W + x) * 4;
	int ok = abs((int) got[0] - r) <= tol && abs((int) got[1] - g) <= tol &&
		 abs((int) got[2] - b) <= tol && got[3] >= 250;
	if (!ok)
		printf("CGGRAD   at %d,%d got %u %u %u %u want %d %d %d tol %d\n", x, y,
		       got[0], got[1], got[2], got[3], r, g, b, tol);
	return ok;
}

static Ref three_color_gradient(void)
{
	static const double comps[] = {1, 0, 0, 1,  0, 1, 0, 1,  0, 0, 1, 1};
	static const double locs[] = {0.0, 0.5, 1.0};

	return pGradientCreate(rgb, comps, locs, 3);
}

static Ref two_color_gradient(void)
{
	static const double comps[] = {1, 0, 0, 1,  0, 0, 1, 1};

	return pGradientCreate(rgb, comps, 0, 2);
}

static Ref red_gradient(void)
{
	static const double comps[] = {1, 0, 0, 1,  1, 0, 0, 1};

	return pGradientCreate(rgb, comps, 0, 2);
}

static int linear_three_colors(void)
{
	Ref gradient = three_color_gradient();
	Canvas c;
	int ok = 0;

	if (!gradient)
		return 0;
	c = canvas();
	pDrawLinear(c.ctx, gradient, (P){0, 12}, (P){16, 12}, 0);
	ok = at(&c, 1, 3, 255, 0, 0, 45) &&
	     at(&c, 8, 3, 0, 255, 0, 55) &&
	     at(&c, 15, 3, 0, 0, 255, 45);
	drop(&c);
	pGradientRelease(gradient);
	return ok;
}

static int radial_three_colors(void)
{
	Ref gradient = three_color_gradient();
	Canvas c;
	int ok = 0;

	if (!gradient)
		return 0;
	c = canvas();
	pDrawRadial(c.ctx, gradient, (P){8, 8}, 0, (P){8, 8}, 7.5, BEFORE | AFTER);
	ok = at(&c, 8, 8, 255, 0, 0, 65) &&
	     at(&c, 12, 8, 0, 255, 0, 70) &&
	     at(&c, 15, 8, 0, 0, 255, 55);
	drop(&c);
	pGradientRelease(gradient);
	return ok;
}

static int linear_options(int options, int expectExtend)
{
	Ref gradient = two_color_gradient();
	Canvas c;
	int ok = 0;

	if (!gradient)
		return 0;
	c = canvas();
	pDrawLinear(c.ctx, gradient, (P){4, 12}, (P){12, 12}, options);
	ok = at(&c, 8, 3, 128, 0, 128, 55) &&
	     (expectExtend ? at(&c, 1, 3, 255, 0, 0, 8) &&
		     at(&c, 14, 3, 0, 0, 255, 8)
		   : at(&c, 1, 3, 255, 255, 255, 3) &&
		     at(&c, 14, 3, 255, 255, 255, 3));
	drop(&c);
	pGradientRelease(gradient);
	return ok;
}

static int gradient_under_mask(void)
{
	static unsigned char mask_bytes[W * H];
	Ref provider, mask, gradient;
	Canvas c;
	int ok = 0;

	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			mask_bytes[y * W + x] = x < 8 ? 0 : 255;

	provider = pProvider(0, mask_bytes, sizeof(mask_bytes), 0);
	mask = pMaskCreate(W, H, 8, 8, W, provider, 0, 0);
	pProviderRelease(provider);
	gradient = red_gradient();
	if (!mask || !gradient) {
		if (mask)
			pImageRelease(mask);
		if (gradient)
			pGradientRelease(gradient);
		return 0;
	}
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pDrawLinear(c.ctx, gradient, (P){0, H}, (P){W, 0}, 0);
	ok = at(&c, 2, 12, 255, 0, 0, 55) &&
	     at(&c, 12, 12, 255, 255, 255, 3);
	drop(&c);
	pGradientRelease(gradient);
	pImageRelease(mask);
	return ok;
}

static int colors_array_linear(void)
{
	static const double comps[3][4] = {
		{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}
	};
	static const double locs[] = {0.0, 0.5, 1.0};
	Ref colors[3], array, gradient;
	Canvas c;
	int ok = 0;

	for (int i = 0; i < 3; i++)
		colors[i] = pColorCreate(rgb, comps[i]);
	if (!colors[0] || !colors[1] || !colors[2]) {
		for (int i = 0; i < 3; i++)
			if (colors[i])
				pColorRelease(colors[i]);
		return 0;
	}
	array = pArrayCreate(0, (const void **) colors, 3, pArrayCallbacks);
	gradient = array ? pGradientCreateColors(rgb, array, locs) : 0;
	if (array)
		pCFRelease(array);
	for (int i = 0; i < 3; i++)
		pColorRelease(colors[i]);
	if (!gradient)
		return 0;
	c = canvas();
	pDrawLinear(c.ctx, gradient, (P){0, 12}, (P){16, 12}, 0);
	ok = at(&c, 1, 3, 255, 0, 0, 45) &&
	     at(&c, 8, 3, 0, 255, 0, 55) &&
	     at(&c, 15, 3, 0, 0, 255, 45);
	drop(&c);
	pGradientRelease(gradient);
	return ok;
}

static int colors_array_mismatch(void)
{
	static const double gray_comps[] = {0.5, 1.0};
	static const double rgb_comps[] = {1, 0, 0, 1};
	Ref space, gray, color, colors[2], array, gradient;
	int ok;

	space = pSpaceGray();
	if (!space)
		return 0;
	gray = pColorCreate(space, gray_comps);
	pSpaceRelease(space);
	color = pColorCreate(rgb, rgb_comps);
	if (!gray || !color) {
		if (gray)
			pColorRelease(gray);
		if (color)
			pColorRelease(color);
		return 0;
	}
	colors[0] = color;
	colors[1] = gray;
	array = pArrayCreate(0, (const void **) colors, 2, pArrayCallbacks);
	gradient = array ? pGradientCreateColors(rgb, array, 0) : 0;
	if (array)
		pCFRelease(array);
	pColorRelease(gray);
	pColorRelease(color);
	ok = gradient == 0;
	if (gradient)
		pGradientRelease(gradient);
	return ok;
}

/* 4x4, left half red and right half blue; the bottom half adds green */
static Ref tile_image(void)
{
	static unsigned char bytes[4 * 4 * 4];
	Ref provider, image;

	for (int y = 0; y < 4; y++) {
		for (int x = 0; x < 4; x++) {
			unsigned char *p = bytes + (y * 4 + x) * 4;

			p[0] = x < 2 ? 255 : 0;
			p[1] = y < 2 ? 0 : 255;
			p[2] = x < 2 ? 0 : 255;
			p[3] = 255;
		}
	}
	provider = pProvider(0, bytes, sizeof(bytes), 0);
	image = pImageCreate(4, 4, 8, 32, 16, rgb, PLAST, provider, 0, 0, 0);
	pProviderRelease(provider);
	return image;
}

/* the color of the tiling at user pixel x,y when a tile of size n starts at ox,oy */
static int tile_at(const Canvas *c, int x, int y, int ox, int oy, int n)
{
	int left = ((x - ox) % n + n) % n < n / 2;
	int bottom = ((y - oy) % n + n) % n < n / 2;

	return at(c, x, H - 1 - y, left ? 255 : 0, bottom ? 255 : 0, left ? 0 : 255, 8);
}

/* one tile lies inside the canvas, the copies reach every edge of it */
static int tiled_offset(void)
{
	Ref image = tile_image();
	Canvas c;
	int ok = 1;

	if (!image)
		return 0;
	c = canvas();
	pDrawTiled(c.ctx, (R){6, 5, 4, 4}, image);
	for (int y = 0; ok && y < H; y++)
		for (int x = 0; ok && x < W; x++)
			ok = tile_at(&c, x, y, 6, 5, 4);
	drop(&c);
	pImageRelease(image);
	return ok;
}

/* a clip cuts the tiling and does not move it */
static int tiled_in_clip(void)
{
	Ref image = tile_image();
	Canvas c;
	int ok = 1;

	if (!image)
		return 0;
	c = canvas();
	pClipRect(c.ctx, (R){5, 3, 7, 9});
	pDrawTiled(c.ctx, (R){2, 2, 4, 4}, image);
	for (int y = 0; ok && y < H; y++)
		for (int x = 0; ok && x < W; x++)
			ok = x >= 5 && x < 12 && y >= 3 && y < 12
			    ? tile_at(&c, x, y, 2, 2, 4)
			    : at(&c, x, H - 1 - y, 255, 255, 255, 3);
	drop(&c);
	pImageRelease(image);
	return ok;
}

/* the image is scaled to the tile; the middles of the quarters are away from the blended edges */
static int tiled_scaled(void)
{
	Ref image = tile_image();
	Canvas c;
	int ok = 1;

	if (!image)
		return 0;
	c = canvas();
	pDrawTiled(c.ctx, (R){0, 0, 8, 8}, image);
	for (int y = 1; ok && y < H; y += y % 4 == 1 ? 1 : 3)
		for (int x = 1; ok && x < W; x += x % 4 == 1 ? 1 : 3)
			ok = tile_at(&c, x, y, 0, 0, 8);
	drop(&c);
	pImageRelease(image);
	return ok;
}

static int tiled_one_pixel(void)
{
	static unsigned char pixel[4] = {255, 0, 0, 255};
	Ref provider, image;
	Canvas c;
	int ok = 0;

	provider = pProvider(0, pixel, sizeof(pixel), 0);
	image = pImageCreate(1, 1, 8, 32, 4, rgb, PLAST, provider, 0, 0, 0);
	pProviderRelease(provider);
	if (!image)
		return 0;
	c = canvas();
	pClipRect(c.ctx, (R){2, 2, 10, 10});
	pDrawTiled(c.ctx, (R){0, 0, 1, 1}, image);
	ok = at(&c, 1, 8, 255, 255, 255, 3) &&
	     at(&c, 2, 8, 255, 0, 0, 8) &&
	     at(&c, 8, 8, 255, 0, 0, 8) &&
	     at(&c, 11, 8, 255, 0, 0, 8) &&
	     at(&c, 12, 8, 255, 255, 255, 3) &&
	     at(&c, 8, 3, 255, 255, 255, 3) &&
	     at(&c, 8, 4, 255, 0, 0, 8) &&
	     at(&c, 8, 13, 255, 0, 0, 8) &&
	     at(&c, 8, 14, 255, 255, 255, 3);
	drop(&c);
	pImageRelease(image);
	return ok;
}

static int same_rect(const char *what, R got, R want)
{
	int ok = got.x == want.x && got.y == want.y && got.w == want.w && got.h == want.h;

	if (!ok)
		printf("CGGRAD   %s got %g %g %g %g want %g %g %g %g\n", what,
		       got.x, got.y, got.w, got.h, want.x, want.y, want.w, want.h);
	return ok;
}

static int clip_box(void)
{
	Canvas c = canvas();
	R empty;
	int ok;

	ok = same_rect("whole", pClipBox(c.ctx), (R){0, 0, W, H});
	pSave(c.ctx);
	pClipRect(c.ctx, (R){4, 2, 8, 6});
	ok &= same_rect("clipped", pClipBox(c.ctx), (R){4, 2, 8, 6});
	pClipRect(c.ctx, (R){6, 0, 10, 4});
	ok &= same_rect("narrowed", pClipBox(c.ctx), (R){6, 2, 6, 2});
	pTranslate(c.ctx, 6, 2);
	pScale(c.ctx, 2, 2);
	ok &= same_rect("scaled", pClipBox(c.ctx), (R){0, 0, 3, 1});
	pClipRect(c.ctx, (R){5, 5, 1, 1});
	empty = pClipBox(c.ctx);
	ok &= empty.w == 0 && empty.h == 0;
	pRestore(c.ctx);
	ok &= same_rect("restored", pClipBox(c.ctx), (R){0, 0, W, H});
	drop(&c);
	return ok;
}

static int rect_spaces(void)
{
	Canvas c = canvas();
	R device;
	int ok;

	pTranslate(c.ctx, 3, 1);
	pScale(c.ctx, 2, 4);
	device = pRectToDevice(c.ctx, (R){1, 0.5, 2, 1});
	ok = same_rect("device size", (R){0, 0, device.w, device.h}, (R){0, 0, 4, 4});
	ok &= same_rect("round trip", pRectToUser(c.ctx, device), (R){1, 0.5, 2, 1});
	drop(&c);
	return ok;
}

int main(void)
{
	void *cg = dlopen(CG_PATH, RTLD_NOW);
	void *cf = dlopen(CF_PATH, RTLD_NOW);

	if (!cg) {
		printf("PROBE-FAIL cg-gradients-probe cannot load: %s\n", dlerror());
		return 1;
	}
	if (!cf) {
		printf("PROBE-FAIL cg-gradients-probe cannot load CoreFoundation: %s\n", dlerror());
		return 1;
	}
#define LOAD(var, name)                                                          \
	*(void **) &var = dlsym(cg, #name);                                      \
	if (!var) {                                                              \
		printf("PROBE-FAIL cg-gradients-probe missing " #name "\n");      \
		return 1;                                                        \
	}
	LOAD(pCreate, CGBitmapContextCreate)
	LOAD(pRelease, CGContextRelease)
	LOAD(pSpaceRGB, CGColorSpaceCreateDeviceRGB)
	LOAD(pSpaceGray, CGColorSpaceCreateDeviceGray)
	LOAD(pSpaceRelease, CGColorSpaceRelease)
	LOAD(pGradientCreate, CGGradientCreateWithColorComponents)
	LOAD(pGradientCreateColors, CGGradientCreateWithColors)
	LOAD(pGradientRelease, CGGradientRelease)
	LOAD(pColorCreate, CGColorCreate)
	LOAD(pColorRelease, CGColorRelease)
	LOAD(pProvider, CGDataProviderCreateWithData)
	LOAD(pProviderRelease, CGDataProviderRelease)
	LOAD(pImageCreate, CGImageCreate)
	LOAD(pMaskCreate, CGImageMaskCreate)
	LOAD(pImageRelease, CGImageRelease)
	LOAD(pSetRGB, CGContextSetRGBFillColor)
	LOAD(pFill, CGContextFillRect)
	LOAD(pClipMask, CGContextClipToMask)
	LOAD(pDrawLinear, CGContextDrawLinearGradient)
	LOAD(pDrawRadial, CGContextDrawRadialGradient)
	LOAD(pDrawTiled, CGContextDrawTiledImage)
	LOAD(pClipRect, CGContextClipToRect)
	LOAD(pClipBox, CGContextGetClipBoundingBox)
	LOAD(pRectToDevice, CGContextConvertRectToDeviceSpace)
	LOAD(pRectToUser, CGContextConvertRectToUserSpace)
	LOAD(pSave, CGContextSaveGState)
	LOAD(pRestore, CGContextRestoreGState)
	LOAD(pTranslate, CGContextTranslateCTM)
	LOAD(pScale, CGContextScaleCTM)
#undef LOAD
	*(void **) &pArrayCreate = dlsym(cf, "CFArrayCreate");
	*(void **) &pCFRelease = dlsym(cf, "CFRelease");
	pArrayCallbacks = dlsym(cf, "kCFTypeArrayCallBacks");
	if (!pArrayCreate || !pCFRelease || !pArrayCallbacks) {
		printf("PROBE-FAIL cg-gradients-probe missing CoreFoundation symbols\n");
		return 1;
	}

	rgb = pSpaceRGB();
	if (!rgb) {
		printf("PROBE-FAIL cg-gradients-probe: no colour space\n");
		return 1;
	}

	check("linear-three-colors", linear_three_colors());
	check("radial-three-colors", radial_three_colors());
	check("linear-options-no-extend", linear_options(0, 0));
	check("linear-options-extend-both", linear_options(BEFORE | AFTER, 1));
	check("gradient-under-mask", gradient_under_mask());
	check("colors-array-three-colors", colors_array_linear());
	check("colors-array-mismatch", colors_array_mismatch());
	check("clip-box", clip_box());
	check("rect-spaces", rect_spaces());
	check("tiled-offset", tiled_offset());
	check("tiled-in-clip", tiled_in_clip());
	check("tiled-scaled", tiled_scaled());
	check("tiled-one-pixel", tiled_one_pixel());

	pSpaceRelease(rgb);
	if (failed)
		printf("PROBE-FAIL cg-gradients-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK cg-gradients-probe: %d cases\n", total);
	return failed != 0;
}
