/* transparency-layer-probe: pixel cases for transparency layers and CGLayer.
 * A transparency layer renders into its own compatible backing context and is
 * composited back on End; on the old tree that compatible context does not exist
 * for the bitmap/builtin classes, so the layer surface is nil and the first fill
 * between Begin/End faults on a null image. Each case compares the layered result
 * against the same drawing done directly, pixel by pixel.
 * Only libSystem is linked; CoreGraphics is loaded at run time.
 * Prints "LAYER <case> ok|FAIL" then "PROBE-OK ..." or "PROBE-FAIL ..."; exit 0/1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define CG_PATH "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"

typedef struct { double x, y, w, h; } R;     /* CGRect */
typedef struct { double x, y; } Pt;          /* CGPoint */
typedef struct { double width, height; } Sz; /* CGSize */
typedef void *Ref;

enum { PFIRST = 2, LITTLE32 = 0x2000 }; /* premultiplied first, 32-bit little-endian -> BGRA */
enum { SKIPFIRST = 6 }; /* kCGImageAlphaNoneSkipFirst: no alpha, first component skipped */
enum { PLAST = 1 };     /* kCGImageAlphaPremultipliedLast: alpha in the last byte */
enum { W = 16, H = 16 };

static Ref (*pCreate)(void *, size_t, size_t, size_t, size_t, Ref, unsigned);
static void (*pRelease)(Ref);
static Ref (*pDeviceRGB)(void);
static Ref (*pDeviceGray)(void);
static void (*pSetRGB)(Ref, double, double, double, double);
static void (*pFill)(Ref, R);
static void (*pBeginLayer)(Ref, Ref);
static void (*pEndLayer)(Ref);
static void (*pTranslate)(Ref, double, double);
static void (*pScale)(Ref, double, double);
static void (*pClip)(Ref, R);
static void (*pSetAlpha)(Ref, double);
static Ref (*pLayerCreate)(Ref, Sz, Ref);
static Ref (*pLayerContext)(Ref);
static Sz (*pLayerSize)(Ref);
static void (*pLayerRelease)(Ref);
static void (*pDrawAtPoint)(Ref, Pt, Ref);

static Ref rgb;
static int bad;

static void res(const char *name, int ok)
{
    printf("LAYER %s %s\n", name, ok ? "ok" : "FAIL");
    fflush(stdout);
    if (!ok)
        bad++;
}

static Ref newCtx(unsigned char *out)
{
    memset(out, 0, (size_t) W * H * 4);
    return pCreate(out, W, H, 8, W * 4, rgb, PFIRST | LITTLE32);
}

static void whiteBg(Ref c)
{
    pSetRGB(c, 1, 1, 1, 1);
    pFill(c, (R){0, 0, W, H});
}

/* all pixels of a vs b within tol per channel; badPx counts differing pixels */
static int sameBuf(const unsigned char *a, const unsigned char *b, int tol, int *badPx)
{
    int px, i, badc = 0;
    for (px = 0; px < W * H; px++) {
        int pbad = 0;
        for (i = 0; i < 4; i++) {
            int d = abs((int)a[px * 4 + i] - (int)b[px * 4 + i]);
            if (d > tol)
                pbad = 1;
        }
        if (pbad)
            badc++;
    }
    if (badPx)
        *badPx = badc;
    return badc == 0;
}

/* A filled rect in CG user space (origin bottom-left) occupies memory rows
   H-(y+h) .. H-y: buffer row 0 is the image top, so the vertical axis is
   flipped; columns are unchanged. */
static void fillMemRows(R u, int *my0, int *my1)
{
    *my0 = H - (int)(u.y + u.h);
    *my1 = H - (int)u.y;
}

/* compare one user-space rectangle [x0,x1)x[y0,y1) of two buffers */
static int regionMatch(const unsigned char *a, const unsigned char *b,
                       int x0, int y0, int x1, int y1, int tol, int *badPx)
{
    R u = {x0, y0, x1 - x0, y1 - y0};
    int my0, my1;
    fillMemRows(u, &my0, &my1);

    int x, y, badc = 0;
    for (y = my0; y < my1; y++)
        for (x = x0; x < x1; x++) {
            int px = (y * W + x) * 4, i, pbad = 0;
            for (i = 0; i < 4; i++)
                if (abs((int)a[px + i] - (int)b[px + i]) > tol)
                    pbad = 1;
            if (pbad)
                badc++;
        }
    if (badPx)
        *badPx = badc;
    return badc == 0;
}

/* every pixel outside the user-space rectangle equals the given BGRA colour */
static int outsideColor(const unsigned char *buf, int rx0, int ry0, int rx1, int ry1,
                        unsigned char b, unsigned char g, unsigned char r, unsigned char a,
                        int tol, int *badPx)
{
    R u = {rx0, ry0, rx1 - rx0, ry1 - ry0};
    int my0, my1;
    fillMemRows(u, &my0, &my1);

    int x, y, badc = 0;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            if (x >= rx0 && x < rx1 && y >= my0 && y < my1)
                continue;
            int px = (y * W + x) * 4;
            if (abs(buf[px] - b) > tol || abs(buf[px + 1] - g) > tol ||
                abs(buf[px + 2] - r) > tol || abs(buf[px + 3] - a) > tol)
                badc++;
        }
    if (badPx)
        *badPx = badc;
    return badc == 0;
}

typedef void (*DrawFn)(Ref c, int layer);

/* run the same drawing direct (layer=0) and wrapped in a layer (layer=1), compare */
static void differential(const char *name, DrawFn draw, int tol)
{
    unsigned char ro[W * H * 4], lo[W * H * 4];
    Ref rc = newCtx(ro), lc = newCtx(lo);
    if (rc && lc) {
        draw(rc, 0);
        draw(lc, 1);
    }
    if (rc)
        pRelease(rc);
    if (lc)
        pRelease(lc);

    int badPx = 0;
    int ok = (rc && lc) && sameBuf(ro, lo, tol, &badPx);
    if (!ok)
        printf("LAYER   %s badpx=%d rc=%p lc=%p\n", name, badPx, (void *)rc, (void *)lc);
    res(name, ok);
}

/* (c) alpha set before Begin applies to the layer once, at composite */
static void drawAlpha(Ref c, int layer)
{
    whiteBg(c);
    pSetAlpha(c, 0.5);
    if (layer)
        pBeginLayer(c, NULL);
    pSetRGB(c, 1, 0, 0, 1);
    pFill(c, (R){3, 3, 8, 8});
    if (layer)
        pEndLayer(c);
}

/* (d) a shift and flip before Begin must not shift/flip the composited layer */
static void drawCTM(Ref c, int layer)
{
    whiteBg(c);
    pTranslate(c, 2, 0);
    pTranslate(c, 0, H);
    pScale(c, 1, -1);
    if (layer)
        pBeginLayer(c, NULL);
    pSetRGB(c, 0, 0, 1, 1);
    pFill(c, (R){1, 1, 5, 5});
    if (layer)
        pEndLayer(c);
}

/* (e) clip set before Begin still applies to layer drawing and composite */
static void drawClip(Ref c, int layer)
{
    whiteBg(c);
    pClip(c, (R){3, 3, 6, 6});
    if (layer)
        pBeginLayer(c, NULL);
    pSetRGB(c, 1, 0, 0, 1);
    pFill(c, (R){0, 0, W, H});
    if (layer)
        pEndLayer(c);
}

/* (f) nested layer: the inner layer composites into the outer, not the window */
static void drawNested(Ref c, int layer)
{
    whiteBg(c);
    if (layer)
        pBeginLayer(c, NULL);
    pSetRGB(c, 1, 0, 0, 1);
    pFill(c, (R){1, 1, 6, 6});
    if (layer)
        pBeginLayer(c, NULL);
    pSetRGB(c, 0, 1, 0, 1);
    pFill(c, (R){4, 4, 6, 6});
    if (layer) {
        pEndLayer(c);
        pEndLayer(c);
    }
}

/* (g) Begin/End with no drawing leaves the surface unchanged */
static void drawEmpty(Ref c, int layer)
{
    whiteBg(c);
    if (layer) {
        pBeginLayer(c, NULL);
        pEndLayer(c);
    }
}

/* (a)+(b) a fill inside a layer is composited after End; outside it the bg is whole */
static void caseFill(void)
{
    unsigned char ro[W * H * 4], lo[W * H * 4];
    Ref rc = newCtx(ro), lc = newCtx(lo);
    if (rc && lc) {
        whiteBg(rc);
        pSetRGB(rc, 0, 0, 1, 1);
        pFill(rc, (R){2, 2, 6, 6});

        whiteBg(lc);
        pBeginLayer(lc, NULL);
        pSetRGB(lc, 0, 0, 1, 1);
        pFill(lc, (R){2, 2, 6, 6});
        pEndLayer(lc);
    }
    if (rc)
        pRelease(rc);
    if (lc)
        pRelease(lc);

    int inBad = 0, outBad = 0;
    int inside = regionMatch(ro, lo, 2, 2, 8, 8, 3, &inBad);
    int outside = outsideColor(lo, 2, 2, 8, 8, 255, 255, 255, 255, 3, &outBad);

    /* the compared region must hold the blue fill itself, not white==white */
    int fy0, fy1, fx, fy, fpx, blue = 0;
    fillMemRows((R){2, 2, 6, 6}, &fy0, &fy1);
    for (fy = fy0; fy < fy1; fy++)
        for (fx = 2; fx < 8; fx++) {
            fpx = (fy * W + fx) * 4;
            if (lo[fpx] > 200 && lo[fpx + 1] < 80 && lo[fpx + 2] < 80)
                blue++;
        }
    int blueOk = (blue == 36);

    if (!inside)
        printf("LAYER   fill-visible badpx=%d\n", inBad);
    if (!blueOk)
        printf("LAYER   fill-not-blue blue=%d/36\n", blue);
    res("fill-in-layer-visible-after-end", inside && blueOk && rc && lc);
    if (!outside)
        printf("LAYER   outside-intact badpx=%d\n", outBad);
    res("outside-fill-background-intact", outside && rc && lc);
}

/* (h) CGLayerCreateWithContext + DrawLayerAtPoint places drawn content; size via GetSize */
static void caseCGLayer(void)
{
    unsigned char ro[W * H * 4], lo[W * H * 4];
    Ref rc = newCtx(ro), lc = newCtx(lo);
    int sizeOk = 0, ctxOk = 0, pxOk = 0, badPx = 0;
    Ref layer = NULL;
    Sz got = {0, 0};
    Ref lctx = NULL;

    if (rc && lc) {
        whiteBg(rc);
        pSetRGB(rc, 0, 1, 0, 1);
        pFill(rc, (R){4, 4, 6, 6});

        whiteBg(lc);
        Sz want = {6, 6};
        layer = pLayerCreate(lc, want, NULL);
        if (layer) {
            got = pLayerSize(layer);
            lctx = pLayerContext(layer);
            sizeOk = got.width >= 5.9 && got.width <= 6.1 &&
                     got.height >= 5.9 && got.height <= 6.1;
            ctxOk = (lctx != NULL);
            if (lctx) {
                pSetRGB(lctx, 0, 1, 0, 1);
                pFill(lctx, (R){0, 0, 6, 6});
            }
            pDrawAtPoint(lc, (Pt){4, 4}, layer);
            pLayerRelease(layer);
        }
        pxOk = sameBuf(ro, lo, 3, &badPx);
        if (!pxOk)
            printf("LAYER   cglayer badpx=%d layer=%p lctx=%p size=%.1fx%.1f\n",
                   badPx, (void *)layer, (void *)lctx, got.width, got.height);
    }
    if (rc)
        pRelease(rc);
    if (lc)
        pRelease(lc);

    res("cglayer-draw-at-point", pxOk && sizeOk && ctxOk && rc && lc);
}

/* (i) a zero-size layer creation fails to NULL; NULL queries and draw are no-ops */
static void caseNullLayer(void)
{
    unsigned char buf[W * H * 4];
    unsigned char before[W * H * 4];
    Ref ctx = newCtx(buf);
    Sz zero = {0, 0};
    Sz got = {0, 0};
    Ref layer = NULL;
    Ref lctx = NULL;
    int createNull = 0, sizeZero = 0, ctxNull = 0, pxSame = 0;

    if (ctx) {
        whiteBg(ctx);

        layer = pLayerCreate(ctx, zero, NULL);
        createNull = (layer == NULL);

        got = pLayerSize(NULL);
        sizeZero = (got.width == 0.0 && got.height == 0.0);

        lctx = pLayerContext(NULL);
        ctxNull = (lctx == NULL);

        memcpy(before, buf, sizeof(buf));
        pDrawAtPoint(ctx, (Pt){4, 4}, NULL);
        pxSame = (memcmp(before, buf, sizeof(buf)) == 0);

        pRelease(ctx);
    }

    if (!createNull)
        printf("LAYER   null-layer create returned %p\n", (void *)layer);
    if (!pxSame)
        printf("LAYER   null-layer draw changed pixels\n");
    res("null-layer-is-harmless",
        createNull && sizeZero && ctxNull && pxSame && ctx != NULL);
}

/* (j) a NoneSkipFirst parent has no alpha, but its layer must: the partially
   painted layer composites with transparent outside, leaving the parent
   background intact instead of opaque black */
static void caseSkipFirst(void)
{
    unsigned char parent[W * H * 4];
    unsigned char before[W * H * 4];
    Ref pc;
    int outsideOk = 0, drewOk = 0, outBad = 0, inRed = 0;
    int x, y, i, px, differs, my0, my1;

    memset(parent, 0, sizeof(parent));
    pc = pCreate(parent, W, H, 8, W * 4, rgb, SKIPFIRST | LITTLE32);

    if (pc) {
        whiteBg(pc);
        memcpy(before, parent, sizeof(parent));

        pBeginLayer(pc, NULL);
        pSetRGB(pc, 1, 0, 0, 1);
        pFill(pc, (R){3, 3, 8, 8});
        pEndLayer(pc);

        /* fill {3,3,8,8} lands in memory rows 5..12, cols 3..10 */
        fillMemRows((R){3, 3, 8, 8}, &my0, &my1);

        for (y = 0; y < H; y++) {
            for (x = 0; x < W; x++) {
                int inside = (x >= 3 && x < 11 && y >= my0 && y < my1);
                px = (y * W + x) * 4;
                if (inside) {
                    /* opaque red sample: B low, G low, R high */
                    if (parent[px] < 80 && parent[px + 1] < 80 &&
                        parent[px + 2] > 200)
                        inRed++;
                } else {
                    differs = 0;
                    for (i = 0; i < 4; i++) {
                        if (abs((int)parent[px + i] - (int)before[px + i]) > 3)
                            differs = 1;
                    }
                    outBad += differs;
                }
            }
        }
        outsideOk = (outBad == 0);
        drewOk = (inRed == 64);

        if (!outsideOk)
            printf("LAYER   skip-first outside changed badpx=%d\n", outBad);
        if (!drewOk)
            printf("LAYER   skip-first red=%d/64\n", inRed);
        pRelease(pc);
    }

    res("skip-first-parent-keeps-background", outsideOk && drewOk && pc != NULL);
}

/* (k) a gray (DeviceGray, alpha-none) parent layers in premultiplied RGB and
   composites back through the gray writer: an alpha-0.5 fill through a layer on
   white matches the same fill drawn directly, and the compared zone holds the
   blend itself rather than white==white. */
static void caseGrayLayer(void)
{
    unsigned char direct[W * H], layered[W * H];
    Ref dc = NULL, lc = NULL, gray = NULL;
    int badPx = 0, fillPx = 0, same = 1, my0, my1, y, x, g;

    gray = pDeviceGray ? pDeviceGray() : NULL;
    if (gray) {
        memset(direct, 0, sizeof(direct));
        memset(layered, 0, sizeof(layered));
        dc = pCreate(direct, W, H, 8, W, gray, 0);
        lc = pCreate(layered, W, H, 8, W, gray, 0);
    }

    if (dc && lc) {
        whiteBg(dc);
        pSetAlpha(dc, 0.5);
        pSetRGB(dc, 1, 0, 0, 1);
        pFill(dc, (R){3, 3, 8, 8});

        whiteBg(lc);
        pSetAlpha(lc, 0.5);
        pBeginLayer(lc, NULL);
        pSetRGB(lc, 1, 0, 0, 1);
        pFill(lc, (R){3, 3, 8, 8});
        pEndLayer(lc);
    }

    if (dc)
        pRelease(dc);
    if (lc)
        pRelease(lc);

    if (dc && lc) {
        for (y = 0; y < W * H; y++)
            if (abs((int)direct[y] - (int)layered[y]) > 10) {
                same = 0;
                badPx++;
            }

        /* fill {3,3,8,8} -> memory rows 5..12, cols 3..10, 64 gray samples */
        fillMemRows((R){3, 3, 8, 8}, &my0, &my1);
        for (y = my0; y < my1; y++)
            for (x = 3; x < 11; x++) {
                g = layered[y * W + x];
                /* the alpha blend is mid-gray: not white (255), not opaque dark */
                if (g < 245 && g >= 80)
                    fillPx++;
            }

        printf("LAYER   gray-layer-values fill=%d/64 direct=%d layered=%d outside=%d badpx=%d\n",
               fillPx, direct[my0 * W + 5], layered[my0 * W + 5], layered[0], badPx);
    }

    res("gray-layer-matches-direct", same && fillPx == 64 && dc && lc && gray);
}

/* (l) gray+alpha (two bytes per pixel, premultiplied) honors global alpha both
   directly and through a transparency layer, with the same mid-gray blend. */
static void caseGrayAlphaLayer(void)
{
    unsigned char direct[W * H * 2], layered[W * H * 2];
    Ref dc = NULL, lc = NULL, gray = NULL;
    int badPx = 0, fillPx = 0, same = 1, my0, my1, y, x, gi;

    gray = pDeviceGray ? pDeviceGray() : NULL;
    if (gray) {
        memset(direct, 0, sizeof(direct));
        memset(layered, 0, sizeof(layered));
        dc = pCreate(direct, W, H, 8, W * 2, gray, PLAST);
        lc = pCreate(layered, W, H, 8, W * 2, gray, PLAST);
    }

    if (dc && lc) {
        whiteBg(dc);
        pSetAlpha(dc, 0.5);
        pSetRGB(dc, 1, 0, 0, 1);
        pFill(dc, (R){3, 3, 8, 8});

        whiteBg(lc);
        pSetAlpha(lc, 0.5);
        pBeginLayer(lc, NULL);
        pSetRGB(lc, 1, 0, 0, 1);
        pFill(lc, (R){3, 3, 8, 8});
        pEndLayer(lc);
    }

    if (dc)
        pRelease(dc);
    if (lc)
        pRelease(lc);

    if (dc && lc) {
        for (y = 0; y < W * H * 2; y++)
            if (abs((int)direct[y] - (int)layered[y]) > 10) {
                same = 0;
                badPx++;
            }

        fillMemRows((R){3, 3, 8, 8}, &my0, &my1);
        for (y = my0; y < my1; y++)
            for (x = 3; x < 11; x++) {
                gi = (y * W + x) * 2;
                if (layered[gi] < 245 && layered[gi] >= 80 && layered[gi + 1] >= 245)
                    fillPx++;
            }

        printf("LAYER   gray-alpha-values fill=%d/64 direct=%d/%d layered=%d/%d outside=%d/%d badpx=%d\n",
               fillPx, direct[(my0 * W + 5) * 2], direct[(my0 * W + 5) * 2 + 1],
               layered[(my0 * W + 5) * 2], layered[(my0 * W + 5) * 2 + 1],
               layered[0], layered[1], badPx);
    }

    res("gray-alpha-layer-matches-direct", same && fillPx == 64 && dc && lc && gray);
}

int main(void)
{
    void *cg = dlopen(CG_PATH, RTLD_NOW);
    if (!cg) {
        printf("PROBE-FAIL transparency-layer cannot load: %s\n", dlerror());
        return 1;
    }

#define LOAD(lib, var, name)                                                                       \
    *(void **)&var = dlsym(lib, #name);                                                            \
    if (!var) {                                                                                    \
        printf("PROBE-FAIL transparency-layer missing %s\n", #name);                               \
        return 1;                                                                                  \
    }

    LOAD(cg, pDeviceRGB, CGColorSpaceCreateDeviceRGB)
    LOAD(cg, pDeviceGray, CGColorSpaceCreateDeviceGray)
    LOAD(cg, pCreate, CGBitmapContextCreate)
    LOAD(cg, pRelease, CGContextRelease)
    LOAD(cg, pSetRGB, CGContextSetRGBFillColor)
    LOAD(cg, pFill, CGContextFillRect)
    LOAD(cg, pBeginLayer, CGContextBeginTransparencyLayer)
    LOAD(cg, pEndLayer, CGContextEndTransparencyLayer)
    LOAD(cg, pTranslate, CGContextTranslateCTM)
    LOAD(cg, pScale, CGContextScaleCTM)
    LOAD(cg, pClip, CGContextClipToRect)
    LOAD(cg, pSetAlpha, CGContextSetAlpha)
    LOAD(cg, pLayerCreate, CGLayerCreateWithContext)
    LOAD(cg, pLayerContext, CGLayerGetContext)
    LOAD(cg, pLayerSize, CGLayerGetSize)
    LOAD(cg, pLayerRelease, CGLayerRelease)
    LOAD(cg, pDrawAtPoint, CGContextDrawLayerAtPoint)

    rgb = pDeviceRGB();

    caseFill();
    differential("alpha-before-begin-applied-once", drawAlpha, 3);
    differential("translate-flip-before-begin-no-shift", drawCTM, 3);
    differential("clip-before-begin-applies", drawClip, 3);
    differential("nested-layer-inner-into-outer", drawNested, 3);
    differential("empty-begin-end-unchanged", drawEmpty, 3);
    caseCGLayer();
    caseNullLayer();
    caseSkipFirst();
    caseGrayLayer();
    caseGrayAlphaLayer();

    printf("%s transparency-layer fail=%d\n", bad ? "PROBE-FAIL" : "PROBE-OK", bad);
    fflush(stdout);
    return bad != 0;
}
