/* clip-mask-probe: CGContextClipToMask multiplies the rasterized coverage of every
 * drawing path in a bitmap context. A CGImageMask paints where its sample is 0 and
 * not where it is 255; a gray image's brightness is the coverage. Several masks
 * multiply, a mask outside its rect paints nothing, and RestoreGState removes a
 * mask added after SaveGState while a mask set before SaveGState survives.
 *
 * START_CLIP_MASK_PROBE
 * MODULE: tests/src/clip-mask-probe.c
 * PURPOSE: Onyx2D/O2Context_builtin.m ignored O2ClipPhaseMask in -clipToState:, so
 *   fills, strokes, images and gradients through a mask painted unmasked.
 * INTERFACE: sh build-freebsd/guest-probe.sh clip-mask-probe 60
 * PRINTS: CLIPMASK <case> ok|FAIL, then PROBE-OK clip-mask-probe: N cases or
 *   PROBE-FAIL clip-mask-probe: F of N cases failed; exit 0 / 1.
 * CONTRACT: each case compares pixels of a white RGBA bitmap after one drawing call;
 *   the mask cases run in the guest against the patched Onyx2D.
 * END_CLIP_MASK_PROBE */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CG_PATH "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"

typedef void *Ref;
typedef struct { double x, y, w, h; } R;
typedef struct { double x, y; } P;
typedef struct { double a, b, c, d, tx, ty; } X;
typedef struct {
	unsigned version;
	void (*evaluate)(void *, const double *, double *);
	void (*releaseInfo)(void *);
} ShadingFunctionCallbacks;

enum { PLAST = 1 };
enum { W = 16, H = 16 };

static Ref (*pCreate)(void *, size_t, size_t, size_t, size_t, Ref, unsigned);
static void (*pRelease)(Ref);
static Ref (*pSpaceRGB)(void);
static Ref (*pSpaceGray)(void);
static void (*pSpaceRelease)(Ref);
static Ref (*pProvider)(void *, const void *, size_t, void *);
static void (*pProviderRelease)(Ref);
static Ref (*pImageCreate)(size_t, size_t, size_t, size_t, size_t, Ref, unsigned, Ref, const double *, _Bool, int);
static Ref (*pMaskCreate)(size_t, size_t, size_t, size_t, size_t, Ref, const double *, _Bool);
static void (*pImageRelease)(Ref);
static void (*pSetRGB)(Ref, double, double, double, double);
static void (*pSetStroke)(Ref, double, double, double, double);
static void (*pSetWidth)(Ref, double);
static void (*pFill)(Ref, R);
static void (*pStrokeRect)(Ref, R);
static void (*pDrawImage)(Ref, R, Ref);
static void (*pClipMask)(Ref, R, Ref);
static void (*pSave)(Ref);
static void (*pRestore)(Ref);
static void (*pTranslate)(Ref, double, double);
static void (*pScale)(Ref, double, double);
static void (*pRotate)(Ref, double);
static void (*pBeginLayer)(Ref, Ref);
static void (*pEndLayer)(Ref);
static Ref (*pShadingCreateAxial)(Ref, P, P, Ref, _Bool, _Bool);
static void (*pShadingRelease)(Ref);
static void (*pDrawShading)(Ref, Ref);
static Ref (*pFunctionCreate)(void *, size_t, const double *, size_t,
			     const double *, const ShadingFunctionCallbacks *);
static void (*pFunctionRelease)(Ref);
static void (*pBeginPath)(Ref);
static void (*pAddEllipse)(Ref, R);
static void (*pClip)(Ref);
static void (*pSelectFont)(Ref, const char *, double, int);
static void (*pShowTextAtPoint)(Ref, double, double, const char *, unsigned);
static void (*pSetCTM)(Ref, X);

static Ref rgb, gray;
static int failed, total;

static void check(const char *name, int ok)
{
	printf("CLIPMASK %s %s\n", name, ok ? "ok" : "FAIL");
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
		printf("PROBE-FAIL clip-mask-probe: no bitmap context\n");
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

/* the pixel at row y from the top of the bitmap */
static int at(const Canvas *c, int x, int y, int r, int g, int b, int a, int tol)
{
	const unsigned char *got = c->bytes + ((size_t) y * W + x) * 4;
	int ok = abs((int) got[0] - r) <= tol && abs((int) got[1] - g) <= tol &&
		 abs((int) got[2] - b) <= tol && abs((int) got[3] - a) <= tol;
	if (!ok)
		printf("CLIPMASK   at %d,%d got %u %u %u %u want %d %d %d %d tol %d\n", x, y, got[0], got[1],
		       got[2], got[3], r, g, b, a, tol);
	return ok;
}

static Ref gray_image(Ref space, int wide, int high, const unsigned char *pixels)
{
	Ref provider = pProvider(0, pixels, (size_t) wide * high, 0);
	Ref image = pImageCreate((size_t) wide, (size_t) high, 8, 8, (size_t) wide, space, 0, provider, 0, 0, 0);
	pProviderRelease(provider);
	return image;
}

static Ref mask_image(Ref space, int wide, int high, const unsigned char *pixels)
{
	Ref provider = pProvider(0, pixels, (size_t) wide * high, 0);
	Ref image = pMaskCreate((size_t) wide, (size_t) high, 8, 8, (size_t) wide, provider, 0, 0);
	pProviderRelease(provider);
	return image;
}

static void build_left_mask(unsigned char *bytes)
{
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			bytes[y * W + x] = x < 8 ? 0 : 255;
}

/* a constant-red shading: the same paint the all-red two-stop gradient had */
static const double shade_domain[2] = {0, 1};
static const double shade_range[8] = {0, 1, 0, 1, 0, 1, 0, 1};

static void shade_evaluate(void *info, const double *in, double *out)
{
	(void) info;
	(void) in;
	out[0] = 1;
	out[1] = 0;
	out[2] = 0;
	out[3] = 1;
}

static void case_gray_gradient(void)
{
	unsigned char grad[W];
	Canvas c;
	Ref mask;

	for (int x = 0; x < W; x++)
		grad[x] = (unsigned char) (x * 17);
	mask = gray_image(gray, W, 1, grad);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("gray-mask-gradient",
	      at(&c, 0, 8, 255, 255, 255, 255, 3) && at(&c, 15, 8, 255, 0, 0, 255, 3) &&
		  at(&c, 8, 8, 255, 119, 119, 255, 4));
	drop(&c);
	pImageRelease(mask);
}

static void case_image_mask(void)
{
	unsigned char bytes[W * H];
	Canvas c;
	Ref mask;

	build_left_mask(bytes);
	mask = mask_image(gray, W, H, bytes);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("image-mask-inverted",
	      at(&c, 4, 8, 255, 0, 0, 255, 3) && at(&c, 12, 8, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(mask);
}

static void case_flipped_ctm(void)
{
	unsigned char bytes[W * H];
	Canvas c;
	Ref mask;

	build_left_mask(bytes);
	mask = mask_image(gray, W, H, bytes);
	c = canvas();
	pTranslate(c.ctx, 0, H);
	pScale(c.ctx, 1, -1);
	pClipMask(c.ctx, (R){2, 2, 12, 12}, mask);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("flipped-ctm-mask-rect",
	      at(&c, 4, 10, 255, 0, 0, 255, 3) && at(&c, 10, 10, 255, 255, 255, 255, 3) &&
		  at(&c, 1, 1, 255, 255, 255, 255, 3) && at(&c, 4, 15, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(mask);
}

static void case_rotated_ctm(void)
{
	unsigned char bytes[W * H];
	Canvas c;
	Ref mask;

	build_left_mask(bytes);
	mask = mask_image(gray, W, H, bytes);
	c = canvas();
	pTranslate(c.ctx, 8, 8);
	pRotate(c.ctx, 1.57079632679489661923);
	pClipMask(c.ctx, (R){-4, -4, 8, 8}, mask);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){-16, -16, 48, 48});
	check("rotated-ctm-mask",
	      at(&c, 8, 10, 255, 0, 0, 255, 3) && at(&c, 8, 6, 255, 255, 255, 255, 3) &&
		  at(&c, 1, 1, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(mask);
}

static void case_nested_masks(void)
{
	unsigned char left[W * H], top[W * H], half[W * H];
	Canvas c;
	Ref a, b;

	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			left[y * W + x] = x < 8 ? 255 : 0;
			top[y * W + x] = y < 8 ? 255 : 0;
			half[y * W + x] = 128;
		}

	a = gray_image(gray, W, H, left);
	b = gray_image(gray, W, H, top);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, a);
	pClipMask(c.ctx, (R){0, 0, W, H}, b);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("nested-masks-intersect",
	      at(&c, 4, 4, 255, 0, 0, 255, 3) && at(&c, 12, 4, 255, 255, 255, 255, 3) &&
		  at(&c, 4, 12, 255, 255, 255, 255, 3) && at(&c, 12, 12, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(a);
	pImageRelease(b);

	a = gray_image(gray, W, H, half);
	b = gray_image(gray, W, H, half);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, a);
	pClipMask(c.ctx, (R){0, 0, W, H}, b);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("nested-masks-multiply", at(&c, 8, 8, 255, 191, 191, 255, 4));
	drop(&c);
	pImageRelease(a);
	pImageRelease(b);
}

static void case_layer_mask(void)
{
	unsigned char half[W * H];
	Canvas c;
	Ref mask;

	for (int i = 0; i < W * H; i++)
		half[i] = 128;
	mask = gray_image(gray, W, H, half);
	c = canvas();
	pBeginLayer(c.ctx, 0);
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	pEndLayer(c.ctx);
	check("mask-inside-transparency-layer",
	      at(&c, 8, 8, 255, 127, 127, 255, 4) && at(&c, 2, 2, 255, 127, 127, 255, 4));
	drop(&c);
	pImageRelease(mask);
}

static void case_mask_before_layer(void)
{
	unsigned char half[W * H];
	Canvas c;
	Ref mask;

	for (int i = 0; i < W * H; i++)
		half[i] = 128;
	mask = gray_image(gray, W, H, half);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pBeginLayer(c.ctx, 0);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	pEndLayer(c.ctx);
	check("mask-before-layer-applies-once",
	      at(&c, 8, 8, 255, 127, 127, 255, 4) && at(&c, 2, 2, 255, 127, 127, 255, 4));
	drop(&c);
	pImageRelease(mask);
}

static void case_nested_layer_masks(void)
{
	unsigned char half[W * H];
	Canvas c;
	Ref mask_a, mask_b;

	for (int i = 0; i < W * H; i++)
		half[i] = 128;
	mask_a = gray_image(gray, W, H, half);
	mask_b = gray_image(gray, W, H, half);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask_a);
	pBeginLayer(c.ctx, 0);
	pBeginLayer(c.ctx, 0);
	pClipMask(c.ctx, (R){0, 0, W, H}, mask_b);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	pEndLayer(c.ctx);
	pEndLayer(c.ctx);
	check("nested-layer-masks-multiply", at(&c, 8, 8, 255, 191, 191, 255, 4));
	drop(&c);
	pImageRelease(mask_a);
	pImageRelease(mask_b);
}

static void case_mask_after_layer(void)
{
	unsigned char half[W * H];
	Canvas c;
	Ref mask;

	for (int i = 0; i < W * H; i++)
		half[i] = 128;
	mask = gray_image(gray, W, H, half);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pBeginLayer(c.ctx, 0);
	pEndLayer(c.ctx);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("mask-after-layer-applies", at(&c, 8, 8, 255, 127, 127, 255, 4));
	drop(&c);
	pImageRelease(mask);
}

static void case_mask_one_bit(void)
{
	unsigned char bits[H * 2];
	Canvas c;
	Ref mask, provider;

	for (int y = 0; y < H; y++) {
		bits[y * 2] = 0x07;
		bits[y * 2 + 1] = 0xFF;
	}
	provider = pProvider(0, bits, sizeof(bits), 0);
	mask = pMaskCreate(W, H, 1, 1, 2, provider, 0, 0);
	pProviderRelease(provider);
	c = canvas();
	if (mask) {
		pClipMask(c.ctx, (R){0, 0, W, H}, mask);
		pSetRGB(c.ctx, 1, 0, 0, 1);
		pFill(c.ctx, (R){0, 0, W, H});
	}
	check("mask-one-bit-off-boundary",
	      mask && at(&c, 4, 8, 255, 0, 0, 255, 3) && at(&c, 5, 8, 255, 255, 255, 255, 3) &&
		  at(&c, 12, 8, 255, 255, 255, 255, 3));
	drop(&c);
	if (mask)
		pImageRelease(mask);
}

static void case_mask_one_bit_decode(void)
{
	unsigned char bits[H * 2];
	double decode[2] = {1.0, 0.0};
	Canvas c;
	Ref mask, provider;

	for (int y = 0; y < H; y++) {
		bits[y * 2] = 0x07;
		bits[y * 2 + 1] = 0xFF;
	}
	provider = pProvider(0, bits, sizeof(bits), 0);
	mask = pMaskCreate(W, H, 1, 1, 2, provider, decode, 0);
	pProviderRelease(provider);
	c = canvas();
	if (mask) {
		pClipMask(c.ctx, (R){0, 0, W, H}, mask);
		pSetRGB(c.ctx, 1, 0, 0, 1);
		pFill(c.ctx, (R){0, 0, W, H});
	}
	check("mask-one-bit-decode-inverted",
	      mask && at(&c, 4, 8, 255, 255, 255, 255, 3) && at(&c, 5, 8, 255, 0, 0, 255, 3) &&
		  at(&c, 12, 8, 255, 0, 0, 255, 3));
	drop(&c);
	if (mask)
		pImageRelease(mask);
}

static void case_mask_singular_transform(void)
{
	unsigned char white[W * H];
	X singular = {1, 1, 0, 0, 0, 0};
	X identity = {1, 0, 0, 1, 0, 0};
	Canvas c;
	Ref mask;

	for (int i = 0; i < W * H; i++)
		white[i] = 255;
	mask = gray_image(gray, W, H, white);
	c = canvas();
	pSetCTM(c.ctx, singular);
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pSetCTM(c.ctx, identity);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("mask-singular-transform", at(&c, 8, 8, 255, 255, 255, 255, 3) &&
					 at(&c, 0, 0, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(mask);
}

static void case_text_under_round_clip(void)
{
	Canvas c;
	int x, y, inside = 0, outside = 0;

	c = canvas();
	pBeginPath(c.ctx);
	pAddEllipse(c.ctx, (R){4, 4, 8, 8});
	pClip(c.ctx);
	pSetRGB(c.ctx, 0, 0, 0, 1);
	pSelectFont(c.ctx, "Helvetica", 16, 1);
	for (y = -24; y <= 24; y++)
		for (x = -24; x <= 24; x++)
			pShowTextAtPoint(c.ctx, x, y, "M", 1);

	for (y = 0; y < H; y++) {
		for (x = 0; x < W; x++) {
			const unsigned char *p = c.bytes + ((size_t) y * W + x) * 4;
			int dark = p[0] < 128 && p[1] < 128 && p[2] < 128;
			double dx = x + 0.5 - 8.0, dy = y + 0.5 - 8.0;
			double d2 = dx * dx + dy * dy;

			if (dark && d2 > 4.5 * 4.5)
				outside++;
			if (dark && d2 < 3.0 * 3.0)
				inside++;
		}
	}
	printf("CLIPMASK   text-under-round-clip inside=%d outside=%d\n", inside, outside);
	check("text-under-round-clip", inside > 0 && outside == 0);
	drop(&c);
}

static void case_mask_4x4_stretched(void)
{
	unsigned char small[4 * 4];
	Canvas c;
	Ref mask;

	for (int y = 0; y < 4; y++)
		for (int x = 0; x < 4; x++)
			small[y * 4 + x] = x < 2 ? 0 : 255;
	mask = mask_image(gray, 4, 4, small);
	c = canvas();
	if (mask) {
		pClipMask(c.ctx, (R){0, 0, W, H}, mask);
		pSetRGB(c.ctx, 1, 0, 0, 1);
		pFill(c.ctx, (R){0, 0, W, H});
	}
	check("mask-image-4x4-stretched",
	      mask && at(&c, 4, 8, 255, 0, 0, 255, 3) && at(&c, 7, 8, 255, 0, 0, 255, 3) &&
		  at(&c, 8, 8, 255, 255, 255, 255, 3) && at(&c, 12, 8, 255, 255, 255, 255, 3));
	drop(&c);
	if (mask)
		pImageRelease(mask);
}

static void case_restore_mask(void)
{
	unsigned char bytes[W * H];
	Canvas c;
	Ref mask;

	build_left_mask(bytes);
	mask = mask_image(gray, W, H, bytes);
	c = canvas();
	pSave(c.ctx);
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	int before = at(&c, 4, 8, 255, 0, 0, 255, 3) && at(&c, 12, 8, 255, 255, 255, 255, 3);
	pRestore(c.ctx);
	pSetRGB(c.ctx, 0, 0, 1, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("mask-restore-removes", before && at(&c, 4, 8, 0, 0, 255, 255, 3) &&
					at(&c, 12, 8, 0, 0, 255, 255, 3));
	drop(&c);

	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pSave(c.ctx);
	pRestore(c.ctx);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("mask-before-save-survives",
	      at(&c, 4, 8, 255, 0, 0, 255, 3) && at(&c, 12, 8, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(mask);
}

static void case_outside_rect(void)
{
	unsigned char white[8 * 8];
	Canvas c;
	Ref mask;

	for (int i = 0; i < 64; i++)
		white[i] = 255;
	mask = gray_image(gray, 8, 8, white);
	c = canvas();
	pClipMask(c.ctx, (R){4, 4, 8, 8}, mask);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("mask-outside-rect",
	      at(&c, 8, 8, 255, 0, 0, 255, 3) && at(&c, 2, 2, 255, 255, 255, 255, 3) &&
		  at(&c, 14, 14, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(mask);
}

static void case_draw_paths(void)
{
	unsigned char bytes[W * H];
	unsigned char green_bytes[W * H * 4];
	ShadingFunctionCallbacks shade_callbacks = {0, shade_evaluate, 0};
	Canvas c;
	Ref mask, green_image, provider, shading, function;

	build_left_mask(bytes);
	mask = mask_image(gray, W, H, bytes);

	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pSetStroke(c.ctx, 1, 0, 0, 1);
	pSetWidth(c.ctx, 2);
	pStrokeRect(c.ctx, (R){4, 4, 8, 8});
	check("mask-on-stroke",
	      at(&c, 4, 8, 255, 0, 0, 255, 3) && at(&c, 12, 8, 255, 255, 255, 255, 3));
	drop(&c);

	for (int i = 0; i < W; i++) {
		green_bytes[i * 4 + 0] = 0;
		green_bytes[i * 4 + 1] = 255;
		green_bytes[i * 4 + 2] = 0;
		green_bytes[i * 4 + 3] = 255;
	}
	for (int y = 1; y < H; y++)
		memcpy(green_bytes + y * W * 4, green_bytes, W * 4);
	provider = pProvider(0, green_bytes, sizeof(green_bytes), 0);
	green_image = pImageCreate(W, H, 8, 32, W * 4, rgb, PLAST, provider, 0, 0, 0);
	pProviderRelease(provider);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pDrawImage(c.ctx, (R){0, 0, W, H}, green_image);
	check("mask-on-image",
	      at(&c, 4, 8, 0, 255, 0, 255, 3) && at(&c, 12, 8, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(green_image);

	/* the linear-gradient draw call is a stub in CoreGraphics; the same masked
	 * paint goes through the shading path the framework implements */
	function = pFunctionCreate(0, 1, shade_domain, 4, shade_range, &shade_callbacks);
	shading = pShadingCreateAxial(rgb, (P){0, H}, (P){W, 0}, function, 0, 0);
	c = canvas();
	pClipMask(c.ctx, (R){0, 0, W, H}, mask);
	pDrawShading(c.ctx, shading);
	check("mask-on-gradient",
	      at(&c, 4, 8, 255, 0, 0, 255, 3) && at(&c, 12, 8, 255, 255, 255, 255, 3));
	drop(&c);
	pShadingRelease(shading);
	pFunctionRelease(function);
	pImageRelease(mask);
}

static void case_mask_with_shifted_path_clip(void)
{
	unsigned char bytes[W * H];
	Canvas c;
	Ref mask;

	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			bytes[y * W + x] = x < 8 ? 0 : 255;
	mask = gray_image(gray, W, H, bytes);
	c = canvas();
	pSave(c.ctx);
	pClipMask(c.ctx, (R){4, 4, 8, 8}, mask);
	pTranslate(c.ctx, 4, 0);
	pBeginPath(c.ctx);
	pAddEllipse(c.ctx, (R){4, 4, 8, 8});
	pClip(c.ctx);
	pSetRGB(c.ctx, 1, 0, 0, 1);
	pFill(c.ctx, (R){-16, -16, 48, 48});
	pRestore(c.ctx);
	check("mask-with-shifted-path-clip",
	      at(&c, 9, 8, 255, 0, 0, 255, 3) &&
		  at(&c, 8, 11, 255, 255, 255, 255, 3) &&
		  at(&c, 7, 8, 255, 255, 255, 255, 3) &&
		  at(&c, 14, 8, 255, 255, 255, 255, 3) &&
		  at(&c, 9, 2, 255, 255, 255, 255, 3));
	drop(&c);
	pImageRelease(mask);
}

int main(void)
{
	void *cg = dlopen(CG_PATH, RTLD_NOW);
	if (!cg) {
		printf("PROBE-FAIL clip-mask-probe cannot load: %s\n", dlerror());
		return 1;
	}
#define LOAD(var, name)                                                          \
	*(void **) &var = dlsym(cg, #name);                                      \
	if (!var) {                                                              \
		printf("PROBE-FAIL clip-mask-probe missing " #name "\n");         \
		return 1;                                                        \
	}
	LOAD(pCreate, CGBitmapContextCreate)
	LOAD(pRelease, CGContextRelease)
	LOAD(pSpaceRGB, CGColorSpaceCreateDeviceRGB)
	LOAD(pSpaceGray, CGColorSpaceCreateDeviceGray)
	LOAD(pSpaceRelease, CGColorSpaceRelease)
	LOAD(pProvider, CGDataProviderCreateWithData)
	LOAD(pProviderRelease, CGDataProviderRelease)
	LOAD(pImageCreate, CGImageCreate)
	LOAD(pMaskCreate, CGImageMaskCreate)
	LOAD(pImageRelease, CGImageRelease)
	LOAD(pSetRGB, CGContextSetRGBFillColor)
	LOAD(pSetStroke, CGContextSetRGBStrokeColor)
	LOAD(pSetWidth, CGContextSetLineWidth)
	LOAD(pFill, CGContextFillRect)
	LOAD(pStrokeRect, CGContextStrokeRect)
	LOAD(pDrawImage, CGContextDrawImage)
	LOAD(pClipMask, CGContextClipToMask)
	LOAD(pSave, CGContextSaveGState)
	LOAD(pRestore, CGContextRestoreGState)
	LOAD(pTranslate, CGContextTranslateCTM)
	LOAD(pScale, CGContextScaleCTM)
	LOAD(pRotate, CGContextRotateCTM)
	LOAD(pBeginLayer, CGContextBeginTransparencyLayer)
	LOAD(pEndLayer, CGContextEndTransparencyLayer)
	LOAD(pDrawShading, CGContextDrawShading)
	LOAD(pShadingCreateAxial, CGShadingCreateAxial)
	LOAD(pShadingRelease, CGShadingRelease)
	LOAD(pFunctionCreate, CGFunctionCreate)
	LOAD(pFunctionRelease, CGFunctionRelease)
	LOAD(pBeginPath, CGContextBeginPath)
	LOAD(pAddEllipse, CGContextAddEllipseInRect)
	LOAD(pClip, CGContextClip)
	LOAD(pSelectFont, CGContextSelectFont)
	LOAD(pShowTextAtPoint, CGContextShowTextAtPoint)
	LOAD(pSetCTM, CGContextSetCTM)
#undef LOAD

	rgb = pSpaceRGB();
	gray = pSpaceGray();
	if (!rgb || !gray) {
		printf("PROBE-FAIL clip-mask-probe: no colour space\n");
		return 1;
	}

	case_gray_gradient();
	case_image_mask();
	case_flipped_ctm();
	case_rotated_ctm();
	case_nested_masks();
	case_layer_mask();
	case_mask_before_layer();
	case_nested_layer_masks();
	case_mask_after_layer();
	case_mask_one_bit();
	case_mask_one_bit_decode();
	case_mask_singular_transform();
	case_text_under_round_clip();
	case_mask_4x4_stretched();
	case_restore_mask();
	case_outside_rect();
	case_draw_paths();
	case_mask_with_shifted_path_clip();

	pSpaceRelease(rgb);
	pSpaceRelease(gray);
	if (failed)
		printf("PROBE-FAIL clip-mask-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK clip-mask-probe: %d cases\n", total);
	return failed ? 1 : 0;
}
