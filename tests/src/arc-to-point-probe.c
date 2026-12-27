/* arc-to-point-probe: O2PathAddArcToPoint degenerate cases draw a straight
 * line to the first point instead of acos(0/0)=NaN / infinite offset that
 * silently dropped the contour.
 *
 * START_ARC_TO_POINT_PROBE
 * MODULE: tests/src/arc-to-point-probe.c
 * PURPOSE: O2PathAddArcToPoint divided by zero on radius 0, coincident points
 *   and collinear points; the arc was silently dropped.
 * INTERFACE: sh build-freebsd/guest-probe.sh arc-to-point-probe 60
 * PRINTS: ARCTP <case> lines N curves M cur=(x,y) seg=(x,y) ok|FAIL, then
 *   PROBE-OK arc-to-point-probe: N cases
 * PROBE-LINK: System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics
 * END_ARC_TO_POINT_PROBE */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

typedef struct { double x, y; } CGPoint;
typedef void *CGMutablePathRef;
typedef void *CGAffineTransformRef;

typedef enum {
    kCGPathElementMoveToPoint,
    kCGPathElementAddLineToPoint,
    kCGPathElementAddQuadCurveToPoint,
    kCGPathElementAddCurveToPoint,
    kCGPathElementCloseSubpath
} CGPathElementType;

typedef struct { CGPathElementType type; CGPoint points[3]; } CGPathElement;
typedef void (*CGPathApplierFunction)(void *, const CGPathElement *);

extern CGMutablePathRef CGPathCreateMutable(void);
extern void CGPathRelease(CGMutablePathRef);
extern void CGPathMoveToPoint(CGMutablePathRef, const CGAffineTransformRef, double, double);
extern void CGPathAddArcToPoint(CGMutablePathRef, const CGAffineTransformRef,
                                double, double, double, double, double);
extern void CGPathApply(CGMutablePathRef, void *, CGPathApplierFunction);
extern CGPoint CGPathGetCurrentPoint(CGMutablePathRef);

static int g_lines = 0, g_curves = 0;
static CGPoint g_line_pt;

static void apply(void *info, const CGPathElement *el)
{
    switch (el->type) {
    case kCGPathElementAddLineToPoint:
        g_lines++;
        g_line_pt = el->points[1];
        break;
    case kCGPathElementAddCurveToPoint:
        g_curves++;
        break;
    default:
        break;
    }
}

static int close_enough(double a, double b) { return fabs(a - b) < 1e-3; }

static int run_case(const char *name, double sx, double sy,
                    double tx1, double ty1, double tx2, double ty2, double r,
                    int expect_lines, int expect_curves,
                    double expect_seg_x, double expect_seg_y,
                    double expect_end_x, double expect_end_y)
{
    CGMutablePathRef p = CGPathCreateMutable();
    CGPathMoveToPoint(p, 0, sx, sy);
    CGPathAddArcToPoint(p, 0, tx1, ty1, tx2, ty2, r);
    g_lines = 0; g_curves = 0; g_line_pt.x = 0; g_line_pt.y = 0;
    CGPathApply(p, 0, apply);
    CGPoint cp = CGPathGetCurrentPoint(p);
    CGPathRelease(p);
    int ok = (g_lines == expect_lines) && (g_curves >= expect_curves);
    if (expect_lines)
        ok = ok && close_enough(g_line_pt.x, expect_seg_x)
                 && close_enough(g_line_pt.y, expect_seg_y);
    ok = ok && close_enough(cp.x, expect_end_x)
             && close_enough(cp.y, expect_end_y);
    ok = ok && isfinite(cp.x) && isfinite(cp.y);
    printf("ARCTP %s lines=%d curves=%d cur=(%.6f,%.6f) seg=(%.6f,%.6f) %s\n",
           name, g_lines, g_curves, cp.x, cp.y, g_line_pt.x, g_line_pt.y,
           ok ? "ok" : "FAIL");
    fflush(stdout);
    return ok ? 0 : 1;
}

int main(void)
{
    int failed = 0, total = 0;
#define CASE(n, sx, sy, a, b, c, d, rr, el, ec, sx_, sy_, ex_, ey_) \
    do { total++; if (!run_case(n, sx, sy, a, b, c, d, rr, el, ec, sx_, sy_, ex_, ey_)) failed++; } while (0)

    /* degenerate cases: exactly 1 segment, its point == p1 (tx1,ty1), current point finite */
    CASE("radius-zero",          0, 0, 10, 0, 10, 10, 0, 1, 0, 10, 0, 10, 0);
    CASE("start-equals-p1",      5, 5, 5, 5, 10, 10, 4, 1, 0, 5, 5, 5, 5);
    CASE("p1-equals-p2",         0, 0, 10, 0, 10, 0, 4, 1, 0, 10, 0, 10, 0);
    CASE("collinear",            0, 0, 10, 0, 20, 0, 4, 1, 0, 10, 0, 10, 0);
    /* normal case: a line to (5,0), arc end (10,5), tolerance 1e-3, curves >= 1 */
    CASE("normal",               0, 0, 10, 0, 10, 10, 5, 1, 1, 5, 0, 10, 5);

    if (failed == 0)
        printf("PROBE-OK arc-to-point-probe: %d cases\n", total);
    else
        printf("PROBE-FAIL arc-to-point-probe: %d of %d cases failed\n", failed, total);
    return failed ? 1 : 0;
}
#undef CASE
