/* cg-rect-geometry-probe: the rectangle arithmetic of CoreGraphics that a browser leans on when it places a
 * frame: transformed rectangles, the null and infinite rectangles, negative and empty sizes.
 * The only link dependency is libSystem; CoreFoundation and CoreGraphics are loaded at run time.
 * Prints "GEOM <step> ok|FAIL" and then "PROBE-OK ..." or "PROBE-FAIL ..."; exit code 0 / 1. */
#include <stdio.h>
#include <stdbool.h>
#include <dlfcn.h>

#ifndef CG_PATH
#define CG_PATH "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"
#define CF_PATH "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
#endif

typedef struct { double x, y; } P;
typedef struct { double x, y, w, h; } R;
typedef struct { double a, b, c, d, tx, ty; } T;

static int bad;
static void res(const char *name, int ok)
{
	printf("GEOM %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	if (!ok)
		bad++;
}

static int same(R r, double x, double y, double w, double h)
{
	return r.x == x && r.y == y && r.w == w && r.h == h;
}

int main(void)
{
	void *cg = dlopen(CG_PATH, RTLD_NOW), *cf = dlopen(CF_PATH, RTLD_NOW);
	if (!cg || !cf) {
		printf("PROBE-FAIL cg-rect-geometry cannot load: %s\n", dlerror());
		return 1;
	}
#define LOAD(ret, name, args) \
	ret(*name) args = (ret(*) args)dlsym(cg, #name); \
	if (!name) { printf("PROBE-FAIL cg-rect-geometry missing " #name "\n"); return 1; }
	LOAD(R, CGRectApplyAffineTransform, (R, T))
	LOAD(R, CGRectIntersection, (R, R))
	LOAD(R, CGRectIntegral, (R))
	LOAD(R, CGRectInset, (R, double, double))
	LOAD(bool, CGRectIsNull, (R))
	LOAD(bool, CGRectIsEmpty, (R))
	LOAD(bool, CGRectIsInfinite, (R))
	LOAD(bool, CGRectIntersectsRect, (R, R))
	LOAD(bool, CGRectContainsPoint, (R, P))
	LOAD(bool, CGRectContainsRect, (R, R))
	LOAD(double, CGRectGetMinX, (R))
	LOAD(double, CGRectGetMaxY, (R))
	LOAD(double, CGRectGetWidth, (R))
	LOAD(double, CGRectGetMidX, (R))
	LOAD(double, CGRectGetMidY, (R))
	LOAD(double, CGRectGetMaxX, (R))
	LOAD(bool, CGPointMakeWithDictionaryRepresentation, (void *, P *))
	const R *infinite = (const R *)dlsym(cg, "CGRectInfinite");
	const R *null = (const R *)dlsym(cg, "CGRectNull");
	R (*standardize)(R) = (R(*)(R))dlsym(cg, "CGRectStandardize");

	R r = {1, 2, 3, 4};
	res("scale", same(CGRectApplyAffineTransform(r, (T){2, 0, 0, 3, 0, 0}), 2, 6, 6, 12));
	res("translate", same(CGRectApplyAffineTransform(r, (T){1, 0, 0, 1, 10, 20}), 11, 22, 3, 4));
	res("flip", same(CGRectApplyAffineTransform((R){0, 10, 5, 5}, (T){1, 0, 0, -1, 0, 100}), 0, 85, 5, 5));
	res("rotate", same(CGRectApplyAffineTransform(r, (T){0, 1, -1, 0, 0, 0}), -6, 1, 4, 3));
	res("transform-null", CGRectIsNull(CGRectApplyAffineTransform(*null, (T){2, 0, 0, 2, 1, 1})));
	res("transform-infinite",
	    CGRectIsInfinite(CGRectApplyAffineTransform(*infinite, (T){2, 0, 0, 2, 1, 1})));

	res("infinite-holds-negative", CGRectContainsPoint(*infinite, (P){-1e9, -1e9}));
	res("infinite-is-not-null", !CGRectIsNull(*infinite) && !CGRectIsEmpty(*infinite));
	res("null-by-origin", CGRectIsNull((R){null->x, null->y, 5, 5}));
	res("intersect-with-null", CGRectIsNull(CGRectIntersection(*null, r)));
	res("intersect-disjoint", CGRectIsNull(CGRectIntersection(r, (R){100, 100, 1, 1})) &&
	    !CGRectIntersectsRect(r, (R){100, 100, 1, 1}));
	res("intersect-overlap", same(CGRectIntersection(r, (R){2, 3, 10, 10}), 2, 3, 2, 3));
	res("negative-size", CGRectGetMinX((R){10, 10, -4, -4}) == 6 && CGRectGetWidth((R){10, 10, -4, -4}) == 4 &&
	    CGRectGetMaxY((R){10, 10, -4, -4}) == 10);
	res("standardize", standardize && same(standardize((R){10, 10, -4, -2}), 6, 8, 4, 2));
	res("empty-one-side", CGRectIsEmpty((R){0, 0, 0, 5}) && CGRectIsEmpty(*null) && !CGRectIsEmpty(r));
	res("upper-edge-outside", CGRectContainsPoint(r, (P){1, 2}) && !CGRectContainsPoint(r, (P){4, 3}));
	res("contains-null", CGRectContainsRect(r, *null));
	res("inset-too-far", CGRectIsNull(CGRectInset(r, 2, 0)));
	res("integral", same(CGRectIntegral((R){0.5, 0.5, 1, 1}), 0, 0, 2, 2) &&
	    CGRectIsNull(CGRectIntegral(*null)));

	res("middle", CGRectGetMidX((R){10, 20, -4, 6}) == 8 && CGRectGetMidY((R){10, 20, -4, 6}) == 23);
	res("middle-of-null", __builtin_isinf(CGRectGetMidX(*null)) && __builtin_isinf(CGRectGetMidY(*null)));
	res("edges-of-null", __builtin_isinf(CGRectGetMinX(*null)) && __builtin_isinf(CGRectGetMaxX(*null)));

	/* last: a missing key used to crash */
	void *(*dictionaryCreate)(void *, const void **, const void **, long, const void *, const void *) =
	    (void *(*)(void *, const void **, const void **, long, const void *, const void *))dlsym(cf, "CFDictionaryCreate");
	void *empty = dictionaryCreate ? dictionaryCreate(0, 0, 0, 0, dlsym(cf, "kCFTypeDictionaryKeyCallBacks"),
	    dlsym(cf, "kCFTypeDictionaryValueCallBacks")) : 0;
	P p;
	printf("GEOM dictionary-missing-key start\n");
	fflush(stdout);
	res("dictionary-missing-key", empty && !CGPointMakeWithDictionaryRepresentation(empty, &p));

	printf("%s cg-rect-geometry fail=%d\n", bad ? "PROBE-FAIL" : "PROBE-OK", bad);
	fflush(stdout);
	return bad != 0;
}
