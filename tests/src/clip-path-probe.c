/* clip-path-probe: a non-rectangular CGContextClip/CGContextEOClip contour multiplies
 * its antialiased coverage into the builtin context clip mask instead of clipping to
 * the contour's bounding rectangle. Axis-aligned rectangles keep the viewport path.
 *
 * START_CLIP_PATH_PROBE
 * MODULE: tests/src/clip-path-probe.c
 * PURPOSE: Onyx2D/O2ContextClipViewportToPath clipped every path to its bounding box,
 *   so rounded corners, circles and even-odd holes drew as rectangles.
 * INTERFACE: sh build-freebsd/guest-probe.sh clip-path-probe 60
 * PRINTS: CLIPPATH <case> ok|FAIL, then PROBE-OK clip-path-probe: N cases or
 *   PROBE-FAIL clip-path-probe: F of N cases failed; exit 0 / 1.
 * CONTRACT: each case checks pixels of a transparent RGBA bitmap after one fill or a
 *   save/clip/fill/restore sequence; the cases run in the guest against the patched Onyx2D.
 * END_CLIP_PATH_PROBE */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CG_PATH "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"

typedef void *Ref;
typedef struct { double x, y, w, h; } R;
typedef struct { double w, h; } Sz;

enum { PLAST = 1 };
enum { W = 16, H = 16 };

static Ref (*pCreate)(void *, size_t, size_t, size_t, size_t, Ref, unsigned);
static void (*pRelease)(Ref);
static Ref (*pSpaceRGB)(void);
static void (*pSpaceRelease)(Ref);
static void (*pSetRGB)(Ref, double, double, double, double);
static void (*pFill)(Ref, R);
static void (*pSave)(Ref);
static void (*pRestore)(Ref);
static void (*pBegin)(Ref);
static void (*pAddRect)(Ref, R);
static void (*pAddEllipse)(Ref, R);
static void (*pClip)(Ref);
static void (*pEOClip)(Ref);
static void (*pClipRect)(Ref, R);
static void (*pBeginLayer)(Ref, Ref);
static void (*pEndLayer)(Ref);
static void (*pSetShadow)(Ref, Sz, double);

static Ref rgb;
static int failed, total;

static void check(const char *name, int ok)
{
	printf("CLIPPATH %s %s\n", name, ok ? "ok" : "FAIL");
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
		printf("PROBE-FAIL clip-path-probe: no bitmap context\n");
		exit(1);
	}
	return c;
}

static void drop(Canvas *c)
{
	pRelease(c->ctx);
	free(c->bytes);
	c->ctx = 0;
	c->bytes = 0;
}

static unsigned char alpha_at(const Canvas *c, int x, int y)
{
	return c->bytes[((size_t) y * W + x) * 4 + 3];
}

static unsigned char red_at(const Canvas *c, int x, int y)
{
	return c->bytes[((size_t) y * W + x) * 4 + 0];
}

static int same_canvas(const Canvas *a, const Canvas *b, int tol)
{
	for (int i = 0; i < W * H * 4; i++)
		if (abs((int) a->bytes[i] - (int) b->bytes[i]) > tol)
			return 0;
	return 1;
}

static int at(const Canvas *c, int x, int y, int r, int g, int b, int a, int tol)
{
	const unsigned char *got = c->bytes + ((size_t) y * W + x) * 4;
	int ok = abs((int) got[0] - r) <= tol && abs((int) got[1] - g) <= tol &&
		 abs((int) got[2] - b) <= tol && abs((int) got[3] - a) <= tol;
	if (!ok)
		printf("CLIPPATH   at %d,%d got %u %u %u %u want %d %d %d %d tol %d\n", x, y, got[0], got[1],
		       got[2], got[3], r, g, b, a, tol);
	return ok;
}

static int smooth_pixels(const Canvas *c)
{
	int count = 0;
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			unsigned char a = alpha_at(c, x, y);
			if (a > 0 && a < 255)
				count++;
		}
	return count;
}

static void red_fill(Canvas *c)
{
	pSetRGB(c->ctx, 1, 0, 0, 1);
	pFill(c->ctx, (R){0, 0, W, H});
}

static void case_circle(void)
{
	Canvas c = canvas();
	int smooth;

	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){3, 3, 10, 10});
	pClip(c.ctx);
	red_fill(&c);
	smooth = smooth_pixels(&c);
	check("circle-clip", alpha_at(&c, 3, 3) == 0 && alpha_at(&c, 8, 8) >= 250 &&
				    red_at(&c, 8, 8) >= 250 && smooth > 0);
	drop(&c);
}

static void case_eo_ring(void)
{
	Canvas c = canvas();

	pBegin(c.ctx);
	pAddRect(c.ctx, (R){2, 2, 12, 12});
	pAddRect(c.ctx, (R){5, 5, 6, 6});
	pEOClip(c.ctx);
	red_fill(&c);
	check("eo-ring", alpha_at(&c, 3, 8) >= 250 && alpha_at(&c, 8, 8) == 0 &&
				    alpha_at(&c, 0, 8) == 0);
	drop(&c);
}

static void case_nested_paths(void)
{
	Canvas c = canvas();

	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){1, 3, 10, 10});
	pClip(c.ctx);
	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){5, 3, 10, 10});
	pClip(c.ctx);
	red_fill(&c);
	check("nested-clip-paths",
	      alpha_at(&c, 8, 8) >= 250 && alpha_at(&c, 2, 8) == 0 &&
		  alpha_at(&c, 14, 8) == 0 && alpha_at(&c, 5, 3) == 0 &&
		  smooth_pixels(&c) > 0);
	drop(&c);
}

static void case_nested_rect(void)
{
	Canvas c = canvas();

	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){3, 3, 10, 10});
	pClip(c.ctx);
	pClipRect(c.ctx, (R){8, 0, 8, 16});
	red_fill(&c);
	check("nested-clip-rect",
	      alpha_at(&c, 10, 8) >= 250 && alpha_at(&c, 6, 8) == 0 &&
		  alpha_at(&c, 3, 3) == 0);
	drop(&c);
}

static void case_restore_removes(void)
{
	Canvas c = canvas();

	pSave(c.ctx);
	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){4, 4, 8, 8});
	pClip(c.ctx);
	red_fill(&c);
	int clipped = alpha_at(&c, 8, 8) >= 250 && alpha_at(&c, 2, 2) == 0 &&
		      alpha_at(&c, 4, 4) == 0;
	pRestore(c.ctx);
	pSetRGB(c.ctx, 0, 0, 1, 1);
	/* the fill works in y-up user space, the pixel reads in top-first rows */
	pFill(c.ctx, (R){0, 12, 4, 4});
	check("restore-removes-clip",
	      clipped && at(&c, 1, 1, 0, 0, 255, 255, 3) &&
		  at(&c, 8, 8, 255, 0, 0, 255, 3));
	drop(&c);
}

static void case_clip_survives_restore(void)
{
	Canvas c = canvas();

	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){4, 4, 8, 8});
	pClip(c.ctx);
	pSave(c.ctx);
	pRestore(c.ctx);
	red_fill(&c);
	check("clip-before-save-survives",
	      alpha_at(&c, 8, 8) >= 250 && alpha_at(&c, 4, 4) == 0 &&
		  alpha_at(&c, 2, 2) == 0);
	drop(&c);
}

static void case_nested_save_restore(void)
{
	Canvas c = canvas();

	pSave(c.ctx);
	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){3, 3, 10, 10});
	pClip(c.ctx);
	pSave(c.ctx);
	pClipRect(c.ctx, (R){8, 0, 8, 16});
	red_fill(&c);
	pRestore(c.ctx);
	pSetRGB(c.ctx, 0, 0, 1, 1);
	pFill(c.ctx, (R){0, 0, 8, 16});
	int inner = at(&c, 10, 8, 255, 0, 0, 255, 3) && at(&c, 6, 8, 0, 0, 255, 255, 3);
	pRestore(c.ctx);
	pSetRGB(c.ctx, 0, 1, 0, 1);
	pFill(c.ctx, (R){0, 14, 2, 2});
	check("nested-save-restore",
	      inner && at(&c, 0, 0, 0, 255, 0, 255, 3) &&
		  at(&c, 8, 8, 255, 0, 0, 255, 3));
	drop(&c);
}

static void case_empty_clip(void)
{
	Canvas c = canvas();
	int blocked = 1;

	pSave(c.ctx);
	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){2, 2, 12, 12});
	pClip(c.ctx);
	pBegin(c.ctx);
	pClip(c.ctx);
	red_fill(&c);
	for (int i = 0; i < W * H * 4; i++)
		if (c.bytes[i])
			blocked = 0;
	pRestore(c.ctx);
	pSetRGB(c.ctx, 0, 0, 1, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("empty-clip-blocks-drawing",
	      blocked && at(&c, 8, 8, 0, 0, 255, 255, 3) &&
		  at(&c, 0, 0, 0, 0, 255, 255, 3));
	drop(&c);
}

static void case_empty_eo_clip(void)
{
	Canvas c = canvas();
	int blocked = 1;

	pSave(c.ctx);
	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){2, 2, 12, 12});
	pEOClip(c.ctx);
	pBegin(c.ctx);
	pEOClip(c.ctx);
	red_fill(&c);
	for (int i = 0; i < W * H * 4; i++)
		if (c.bytes[i])
			blocked = 0;
	pRestore(c.ctx);
	pSetRGB(c.ctx, 0, 1, 0, 1);
	pFill(c.ctx, (R){0, 0, W, H});
	check("empty-eo-clip-blocks-drawing",
	      blocked && at(&c, 8, 8, 0, 255, 0, 255, 3) &&
		  at(&c, 0, 0, 0, 255, 0, 255, 3));
	drop(&c);
}

static void case_path_before_layer(void)
{
	Canvas layered = canvas();
	Canvas direct = canvas();

	pSave(layered.ctx);
	pBegin(layered.ctx);
	pAddEllipse(layered.ctx, (R){2, 2, 12, 12});
	pClip(layered.ctx);
	pBeginLayer(layered.ctx, 0);
	red_fill(&layered);
	pEndLayer(layered.ctx);
	pRestore(layered.ctx);

	pSave(direct.ctx);
	pBegin(direct.ctx);
	pAddEllipse(direct.ctx, (R){2, 2, 12, 12});
	pClip(direct.ctx);
	red_fill(&direct);
	pRestore(direct.ctx);

	check("path-before-layer-applies-once",
	      alpha_at(&layered, 8, 8) >= 250 && red_at(&layered, 8, 8) >= 250 &&
		  alpha_at(&layered, 2, 2) == 0 &&
		  smooth_pixels(&layered) > 0 &&
		  same_canvas(&layered, &direct, 2));
	drop(&layered);
	drop(&direct);
}

static void case_rect_before_layer(void)
{
	Canvas layered = canvas();
	Canvas direct = canvas();

	pSave(layered.ctx);
	pClipRect(layered.ctx, (R){3, 3, 10, 10});
	pBeginLayer(layered.ctx, 0);
	red_fill(&layered);
	pEndLayer(layered.ctx);
	pRestore(layered.ctx);

	pSave(direct.ctx);
	pClipRect(direct.ctx, (R){3, 3, 10, 10});
	red_fill(&direct);
	pRestore(direct.ctx);

	check("rect-before-layer-applies-once",
	      alpha_at(&layered, 8, 8) >= 250 && alpha_at(&layered, 1, 1) == 0 &&
		  same_canvas(&layered, &direct, 2));
	drop(&layered);
	drop(&direct);
}

static void case_path_inside_layer(void)
{
	Canvas c = canvas();

	pBeginLayer(c.ctx, 0);
	pBegin(c.ctx);
	pAddEllipse(c.ctx, (R){3, 3, 10, 10});
	pClip(c.ctx);
	red_fill(&c);
	pEndLayer(c.ctx);
	pSetRGB(c.ctx, 0, 0, 1, 1);
	/* the fill works in y-up user space, the pixel reads in top-first rows */
	pFill(c.ctx, (R){0, 14, 2, 2});
	check("path-inside-layer-applies",
	      at(&c, 8, 8, 255, 0, 0, 255, 3) &&
		  at(&c, 0, 0, 0, 0, 255, 255, 3));
	drop(&c);
}

static void case_layer_shadow_with_clip(void)
{
	Canvas c = canvas();
	int center, edge, outside;

	pSave(c.ctx);
	pClipRect(c.ctx, (R){4, 4, 8, 8});
	pSetShadow(c.ctx, (Sz){0, 0}, 1.5);
	pBeginLayer(c.ctx, 0);
	pSetRGB(c.ctx, 1, 0, 0, 0.5);
	pFill(c.ctx, (R){0, 0, W, H});
	pEndLayer(c.ctx);
	pRestore(c.ctx);

	center = alpha_at(&c, 8, 8);
	edge = alpha_at(&c, 4, 8);
	outside = alpha_at(&c, 2, 8);
	printf("CLIPPATH   layer-shadow center=%d edge=%d outside=%d\n", center, edge,
	       outside);
	check("layer-shadow-under-clip",
	      outside == 0 && center >= 140 && center <= 156 && edge >= 128 &&
		  edge <= 148 && center - edge >= 4);
	drop(&c);
}

int main(void)
{
	void *cg = dlopen(CG_PATH, RTLD_NOW);
	if (!cg) {
		printf("PROBE-FAIL clip-path-probe cannot load: %s\n", dlerror());
		return 1;
	}
#define LOAD(var, name)                                                          \
	*(void **) &var = dlsym(cg, #name);                                      \
	if (!var) {                                                              \
		printf("PROBE-FAIL clip-path-probe missing " #name "\n");         \
		return 1;                                                        \
	}
	LOAD(pCreate, CGBitmapContextCreate)
	LOAD(pRelease, CGContextRelease)
	LOAD(pSpaceRGB, CGColorSpaceCreateDeviceRGB)
	LOAD(pSpaceRelease, CGColorSpaceRelease)
	LOAD(pSetRGB, CGContextSetRGBFillColor)
	LOAD(pFill, CGContextFillRect)
	LOAD(pSave, CGContextSaveGState)
	LOAD(pRestore, CGContextRestoreGState)
	LOAD(pBegin, CGContextBeginPath)
	LOAD(pAddRect, CGContextAddRect)
	LOAD(pAddEllipse, CGContextAddEllipseInRect)
	LOAD(pClip, CGContextClip)
	LOAD(pEOClip, CGContextEOClip)
	LOAD(pClipRect, CGContextClipToRect)
	LOAD(pBeginLayer, CGContextBeginTransparencyLayer)
	LOAD(pEndLayer, CGContextEndTransparencyLayer)
	LOAD(pSetShadow, CGContextSetShadow)
#undef LOAD

	rgb = pSpaceRGB();
	if (!rgb) {
		printf("PROBE-FAIL clip-path-probe: no colour space\n");
		return 1;
	}

	case_circle();
	case_eo_ring();
	case_nested_paths();
	case_nested_rect();
	case_restore_removes();
	case_clip_survives_restore();
	case_nested_save_restore();
	case_empty_clip();
	case_empty_eo_clip();
	case_path_before_layer();
	case_rect_before_layer();
	case_path_inside_layer();
	case_layer_shadow_with_clip();

	pSpaceRelease(rgb);
	if (failed)
		printf("PROBE-FAIL clip-path-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK clip-path-probe: %d cases\n", total);
	return failed ? 1 : 0;
}
