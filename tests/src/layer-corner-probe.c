/* layer-corner-probe: CALayer cornerRadius, rounded drawing, maskedCorners and stored properties.
 * Only libSystem is linked; QuartzCore, CoreGraphics, CoreFoundation, IOSurface and libobjc load at run time.
 * This probe runs in guest-contracts.txt: no windows and no compositor are needed.
 * Cases: corner-radius, rounded-draw, corner-minXminY, corner-maxXminY, corner-minXmaxY,
 * corner-maxXmaxY, masks-to-bounds, border-draw, null-colors, shadow-color-same,
 * copy-surface, stored-properties.
 * Prints "CHROME-LAYER <case> ok|FAIL: <measurements>" and
 * "PROBE-OK layer-corner: N cases" or "PROBE-FAIL layer-corner: F of N cases failed"; exit 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <dlfcn.h>

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Pt;
typedef struct { double w, h; } Sz;
typedef struct { Pt at; Sz size; } R;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);

#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int bad, total;

static void res(const char *name, int ok, const char *fmt, ...)
{
    va_list ap;
    printf("CHROME-LAYER %s %s: ", name, ok ? "ok" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    total++;
    if (!ok)
        bad++;
}

static id str(const char *s)
{
    return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

static R rect(double x, double y, double w, double h)
{
    R r;
    r.at.x = x; r.at.y = y; r.size.w = w; r.size.h = h;
    return r;
}

static void *need(void *lib, const char *name)
{
    void *p = dlsym(lib, name);
    if (!p) {
        printf("PROBE-FAIL layer-corner: %s: %s\n", name, dlerror());
        exit(1);
    }
    return p;
}

static void *rgb;
static void *(*pCreate)(void *, size_t, size_t, size_t, size_t, void *, unsigned);
static void (*pRelease)(void *);
static void *(*pDeviceRGB)(void);
static void *(*pColorCreate)(void *, const double *);
static void (*pColorRelease)(void *);
static int (*pColorEqual)(void *, void *);
static const double *(*pColorComponents)(void *);

static unsigned int (*pSurfaceUseCount)(void *);
static void *(*pSurfaceCreate)(void *);
static void *(*pDictCreateMutable)(void *, unsigned long, const void *, const void *);
static void (*pDictSetValue)(void *, const void *, const void *);
static void *(*pNumberCreate)(void *, int, const void *);
static void (*pCFRelease)(void *);
static const void *pDictKeys, *pDictValues, *kWidth, *kHeight, *kBytesPerElement;

/* PFIRST|LITTLE32 is BGRA in memory, so blue is byte 0 and red is byte 2.
   From transparency-layer-probe.c: memory row 0 is the image top = layer y = H-1
   (the vertical axis is flipped); bitmap-order-probe fixes byte order, not row order.
   Thus kCALayerMinXMinYCorner is pixel (0, H-1) in these memory rows. */
enum { W = 32, H = 32, PFIRST = 2, LITTLE32 = 0x2000 };

static unsigned char *pixels;
static void *bitmap;

static void clear_bitmap(void)
{
    memset(pixels, 0, (size_t) W * H * 4);
}

static unsigned char alpha_at(int x, int y)
{
    return pixels[(y * W + x) * 4 + 3];
}

static unsigned char red_at(int x, int y)
{
    return pixels[(y * W + x) * 4 + 2];
}

static unsigned char blue_at(int x, int y)
{
    return pixels[(y * W + x) * 4 + 0];
}

static void draw_layer(id layer)
{
    clear_bitmap();
    SEND(void, void *)(layer, S("renderInContext:"), bitmap);
}

static void *make_surface(unsigned int w, unsigned int h)
{
    void *dict = pDictCreateMutable(NULL, 0, pDictKeys, pDictValues);
    int32_t bpe = 4, w32 = (int32_t) w, h32 = (int32_t) h;
    void *nbpe = pNumberCreate(NULL, 3, &bpe);
    pDictSetValue(dict, kWidth, pNumberCreate(NULL, 3, &w32));
    pDictSetValue(dict, kHeight, pNumberCreate(NULL, 3, &h32));
    pDictSetValue(dict, kBytesPerElement, nbpe);
    void *surface = pSurfaceCreate(dict);
    pCFRelease(nbpe);
    pCFRelease(dict);
    if (surface == NULL) {
        printf("PROBE-FAIL layer-corner: IOSurfaceCreate returned NULL\n");
        exit(1);
    }
    return surface;
}

int main(void)
{
    void *quartz = dlopen("/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore", 2);
    void *cg = dlopen("/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics", 2);
    void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation", 2);
    void *surf_lib = dlopen("/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface", 2);
    void *lib = dlopen(NULL, 2);
    if (!quartz || !cg || !cf || !surf_lib || !lib) {
        printf("PROBE-FAIL layer-corner: dlopen\n");
        return 1;
    }
    msg = need(lib, "objc_msgSend");
    getClass = (id (*)(const char *))need(lib, "objc_getClass");
    selector = (SEL (*)(const char *))need(lib, "sel_registerName");

    pCreate = (void *(*)(void *, size_t, size_t, size_t, size_t, void *, unsigned))need(cg, "CGBitmapContextCreate");
    pRelease = (void (*)(void *))need(cg, "CGContextRelease");
    pDeviceRGB = (void *(*)(void))need(cg, "CGColorSpaceCreateDeviceRGB");
    pColorCreate = (void *(*)(void *, const double *))need(cg, "CGColorCreate");
    pColorRelease = (void (*)(void *))need(cg, "CGColorRelease");
    pColorEqual = (int (*)(void *, void *))need(cg, "CGColorEqualToColor");
    pColorComponents = (const double *(*)(void *))need(cg, "CGColorGetComponents");
    rgb = pDeviceRGB();
    pixels = (unsigned char *)calloc((size_t) W * H * 4, 1);
    bitmap = pCreate(pixels, W, H, 8, W * 4, rgb, PFIRST | LITTLE32);

    pSurfaceCreate = (void *(*)(void *))need(surf_lib, "IOSurfaceCreate");
    pSurfaceUseCount = (unsigned int (*)(void *))need(surf_lib, "IOSurfaceGetUseCount");
    pDictCreateMutable = (void *(*)(void *, unsigned long, const void *, const void *))need(cf, "CFDictionaryCreateMutable");
    pDictSetValue = (void (*)(void *, const void *, const void *))need(cf, "CFDictionarySetValue");
    pNumberCreate = (void *(*)(void *, int, const void *))need(cf, "CFNumberCreate");
    pCFRelease = (void (*)(void *))need(cf, "CFRelease");
    pDictKeys = need(cf, "kCFTypeDictionaryKeyCallBacks");
    pDictValues = need(cf, "kCFTypeDictionaryValueCallBacks");
    kWidth = *(const void **)need(surf_lib, "kIOSurfaceWidth");
    kHeight = *(const void **)need(surf_lib, "kIOSurfaceHeight");
    kBytesPerElement = *(const void **)need(surf_lib, "kIOSurfaceBytesPerElement");

    id pool = SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));

    id layer = SEND(id)(C("CALayer"), S("new"));
    SEND(void, double)(layer, S("setCornerRadius:"), 8.0);
    double radius = (double) SEND(double)(layer, S("cornerRadius"));
    double kvc_radius = -1;
    id kvc = SEND(id, id)(layer, S("valueForKey:"), str("cornerRadius"));
    if (kvc != NULL)
        kvc_radius = (double) SEND(double)(kvc, S("doubleValue"));
    SEND(void, id, id)(layer, S("setValue:forKey:"),
                       SEND(id, double)(C("NSNumber"), S("numberWithDouble:"), 6.0), str("cornerRadius"));
    double kvc_set = (double) SEND(double)(layer, S("cornerRadius"));
    id action = SEND(id, id)(layer, S("actionForKey:"), str("cornerRadius"));
    id shadow = SEND(id, id)(SEND(id)(C("CALayer"), S("alloc")), S("initWithLayer:"), layer);
    double shadow_radius = shadow != NULL ? (double) SEND(double)(shadow, S("cornerRadius")) : -1;
    res("corner-radius", radius == 8.0 && kvc_radius == 8.0 && kvc_set == 6.0 && action != NULL &&
        shadow_radius == 6.0,
        "radius=%g kvc=%g set=%g action=%d initWithLayer=%g",
        radius, kvc_radius, kvc_set, action != NULL, shadow_radius);

    void *red = pColorCreate(rgb, (const double[]){1, 0, 0, 1});
    void *blue = pColorCreate(rgb, (const double[]){0, 0, 1, 1});
    SEND(void, R)(layer, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, double)(layer, S("setCornerRadius:"), 8.0);
    SEND(void, void *)(layer, S("setBackgroundColor:"), red);
    draw_layer(layer);
    unsigned char corner = alpha_at(0, H - 1), center = alpha_at(16, 16),
                center_red = red_at(16, 16), smooth = 0;
    for (int k = 0; k <= 8; k++) {
        unsigned char a = alpha_at(k, H - 1 - k);
        if (a > 0 && a < 255)
            smooth++;
    }
    res("rounded-draw", corner == 0 && center == 255 && center_red > 200 && smooth > 0,
        "corner_alpha=%d center_alpha=%d center_red=%d smooth_pixels=%d",
        corner, center, center_red, smooth);

    struct { unsigned int bit; const char *name; int x, y; } corners[4] = {
        { 1U << 0, "corner-minXminY", 0, H - 1 },
        { 1U << 1, "corner-maxXminY", W - 1, H - 1 },
        { 1U << 2, "corner-minXmaxY", 0, 0 },
        { 1U << 3, "corner-maxXmaxY", W - 1, 0 }
    };
    for (int i = 0; i < 4; i++) {
        SEND(void, unsigned int)(layer, S("setMaskedCorners:"), corners[i].bit);
        unsigned int mask = (unsigned int) SEND(unsigned int)(layer, S("maskedCorners"));
        draw_layer(layer);
        unsigned char chosen = alpha_at(corners[i].x, corners[i].y);
        unsigned char other[3] = {0, 0, 0};
        int j = 0;
        for (int k = 0; k < 4; k++)
            if (k != i)
                other[j++] = alpha_at(corners[k].x, corners[k].y);
        res(corners[i].name, mask == corners[i].bit && chosen <= 2 &&
            other[0] >= 250 && other[1] >= 250 && other[2] >= 250,
            "bit=%u corner_alpha=%d others=%d,%d,%d",
            mask, chosen, other[0], other[1], other[2]);
    }
    SEND(void, unsigned int)(layer, S("setMaskedCorners:"), 0xFU);

    id clipped = SEND(id)(C("CALayer"), S("new"));
    SEND(void, R)(clipped, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, double)(clipped, S("setCornerRadius:"), 8.0);
    SEND(void, char)(clipped, S("setMasksToBounds:"), 1);
    SEND(void, void *)(clipped, S("setBackgroundColor:"), red);
    id child = SEND(id)(C("CALayer"), S("new"));
    SEND(void, R)(child, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, Pt)(child, S("setPosition:"), (Pt){W / 2, H / 2});
    SEND(void, void *)(child, S("setBackgroundColor:"), blue);
    SEND(void, id)(clipped, S("addSublayer:"), child);
    draw_layer(clipped);
    unsigned char clip_corner = alpha_at(0, H - 1), clip_blue = blue_at(16, 16);
    res("masks-to-bounds", clip_corner == 0 && clip_blue > 200,
        "corner_alpha=%d center_blue=%d", clip_corner, clip_blue);

    id bordered = SEND(id)(C("CALayer"), S("new"));
    SEND(void, R)(bordered, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, double)(bordered, S("setCornerRadius:"), 8.0);
    SEND(void, double)(bordered, S("setBorderWidth:"), 2.0);
    SEND(void, void *)(bordered, S("setBorderColor:"), blue);
    draw_layer(bordered);
    unsigned char b_center = alpha_at(16, 16), b_left = blue_at(0, 16),
                b_right = blue_at(W - 1, 16), b_corner = alpha_at(0, H - 1);
    res("border-draw", b_center == 0 && b_left > 0 && b_right > 0 && b_corner == 0,
        "center_alpha=%d left_blue=%d right_blue=%d corner_alpha=%d",
        b_center, b_left, b_right, b_corner);

    unsigned char snap[W * H * 4];
    id thick = SEND(id)(C("CALayer"), S("new"));
    SEND(void, R)(thick, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, double)(thick, S("setCornerRadius:"), 2.0);
    SEND(void, double)(thick, S("setBorderWidth:"), 8.0);
    SEND(void, unsigned int)(thick, S("setMaskedCorners:"), 0xFU);
    SEND(void, void *)(thick, S("setBackgroundColor:"), red);
    SEND(void, void *)(thick, S("setBorderColor:"), blue);
    SEND(void, char)(thick, S("setMasksToBounds:"), 0);
    draw_layer(thick);
    memcpy(snap, pixels, sizeof(snap));
    unsigned char u_corner = alpha_at(0, H - 1), u_corner_blue = blue_at(0, H - 1),
                u_left = blue_at(0, 16), u_bottom = blue_at(16, 0),
                u_center_red = red_at(16, 16), u_center_blue = blue_at(16, 16);
    res("border-thick-unmasked", u_corner >= 105 && u_corner <= 160 &&
        u_corner_blue >= 60 && u_corner_blue <= 105 &&
        u_left > 200 && u_bottom > 200 && u_center_red > 200 && u_center_blue == 0,
        "corner_alpha=%d corner_blue=%d left_blue=%d bottom_blue=%d center_red=%d center_blue=%d",
        u_corner, u_corner_blue, u_left, u_bottom, u_center_red, u_center_blue);
    SEND(void, char)(thick, S("setMasksToBounds:"), 1);
    draw_layer(thick);
    int same = memcmp(snap, pixels, sizeof(snap)) == 0;
    unsigned char m_corner = alpha_at(0, H - 1), m_corner_blue = blue_at(0, H - 1);
    res("border-thick-masked-same", same && m_corner >= 105 && m_corner <= 160 &&
        m_corner_blue >= 60 && m_corner_blue <= 105 &&
        blue_at(0, 16) > 200 && red_at(16, 16) > 200,
        "identical=%d corner_alpha=%d corner_blue=%d left_blue=%d center_red=%d",
        same, m_corner, m_corner_blue, blue_at(0, 16), red_at(16, 16));

    unsigned char full_snap[W * H * 4];
    id full = SEND(id)(C("CALayer"), S("new"));
    SEND(void, R)(full, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, double)(full, S("setCornerRadius:"), 2.0);
    SEND(void, double)(full, S("setBorderWidth:"), 16.0);
    SEND(void, unsigned int)(full, S("setMaskedCorners:"), 0xFU);
    SEND(void, void *)(full, S("setBackgroundColor:"), red);
    SEND(void, void *)(full, S("setBorderColor:"), blue);
    SEND(void, char)(full, S("setMasksToBounds:"), 0);
    draw_layer(full);
    memcpy(full_snap, pixels, sizeof(full_snap));
    unsigned char f_u_corner = alpha_at(0, H - 1);
    SEND(void, char)(full, S("setMasksToBounds:"), 1);
    draw_layer(full);
    int full_same = memcmp(full_snap, pixels, sizeof(full_snap)) == 0;
    unsigned char f_m_corner = alpha_at(0, H - 1);
    res("border-full-masked-same", full_same && f_u_corner >= 60 && f_m_corner >= 60,
        "identical=%d unmasked_corner=%d masked_corner=%d",
        full_same, f_u_corner, f_m_corner);

    id thin = SEND(id)(C("CALayer"), S("new"));
    SEND(void, R)(thin, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, double)(thin, S("setCornerRadius:"), 8.0);
    SEND(void, double)(thin, S("setBorderWidth:"), 2.0);
    SEND(void, unsigned int)(thin, S("setMaskedCorners:"), 0xFU);
    SEND(void, void *)(thin, S("setBorderColor:"), blue);
    draw_layer(thin);
    unsigned char t_center = alpha_at(16, 16), t_left = blue_at(0, 16),
                t_corner = alpha_at(0, H - 1), t_inner_ring = blue_at(3, H - 4),
                t_inner_hole = alpha_at(8, H - 9);
    res("border-thin-ring", t_center <= 2 && t_left > 0 && t_corner <= 2 &&
        t_inner_ring > 100 && t_inner_hole <= 2,
        "center_alpha=%d left_blue=%d corner_alpha=%d inner_ring_blue=%d inner_hole_alpha=%d",
        t_center, t_left, t_corner, t_inner_ring, t_inner_hole);

    id none = SEND(id)(C("CALayer"), S("new"));
    SEND(void, R)(none, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, double)(none, S("setCornerRadius:"), 2.0);
    SEND(void, double)(none, S("setBorderWidth:"), 0.0);
    SEND(void, unsigned int)(none, S("setMaskedCorners:"), 0xFU);
    SEND(void, void *)(none, S("setBackgroundColor:"), red);
    SEND(void, void *)(none, S("setBorderColor:"), blue);
    draw_layer(none);
    double zero_bw = (double) SEND(double)(none, S("borderWidth"));
    unsigned char z_corner = alpha_at(0, H - 1), z_corner_red = red_at(0, H - 1),
                z_corner_blue = blue_at(0, H - 1);
    res("border-zero-none", zero_bw == 0 && red_at(16, 16) > 200 &&
        red_at(0, 16) > 200 && blue_at(0, 16) == 0 && blue_at(16, 16) == 0 &&
        z_corner >= 60 && z_corner <= 105 && z_corner_red >= 60 && z_corner_blue == 0,
        "width=%g center_red=%d left_red=%d left_blue=%d center_blue=%d corner_alpha=%d corner_red=%d corner_blue=%d",
        zero_bw, red_at(16, 16), red_at(0, 16), blue_at(0, 16), blue_at(16, 16),
        z_corner, z_corner_red, z_corner_blue);

    id nulled = SEND(id)(C("CALayer"), S("new"));
    SEND(void, R)(nulled, S("setBounds:"), rect(0, 0, W, H));
    SEND(void, double)(nulled, S("setBorderWidth:"), 2.0);
    void *def_border = SEND(void *)(nulled, S("borderColor"));
    SEND(void, void *)(nulled, S("setBorderColor:"), NULL);
    void *got_null_border = SEND(void *)(nulled, S("borderColor"));
    SEND(void, void *)(nulled, S("setShadowColor:"), NULL);
    void *got_null_shadow = SEND(void *)(nulled, S("shadowColor"));
    draw_layer(nulled);
    unsigned char no_border = alpha_at(0, 16);
    SEND(void, void *)(nulled, S("setBorderColor:"), blue);
    void *restored_border = SEND(void *)(nulled, S("borderColor"));
    res("null-colors", def_border != NULL && got_null_border == NULL &&
        got_null_shadow == NULL && no_border == 0 && restored_border == blue,
        "default=%d border_null=%d shadow_null=%d drawn_alpha=%d restored=%d",
        def_border != NULL, got_null_border == NULL, got_null_shadow == NULL,
        no_border, restored_border == blue);

    id colored = SEND(id)(C("CALayer"), S("new"));
    const double *def = pColorComponents((void *)SEND(void *)(colored, S("borderColor")));
    const double *def_sh = pColorComponents((void *)SEND(void *)(colored, S("shadowColor")));
    Sz def_off = (Sz) SEND(Sz)(colored, S("shadowOffset"));
    double def_scale = (double) SEND(double)(colored, S("rasterizationScale"));
    char def_group = (char) SEND(char)(colored, S("allowsGroupOpacity"));
    SEND(void, void *)(colored, S("setShadowColor:"), red);
    SEND(void, void *)(colored, S("setShadowColor:"), red);
    const double *twice = pColorComponents((void *)SEND(void *)(colored, S("shadowColor")));
    int shadow_ok = def[0] == 0 && def[3] == 1 && def_sh[0] == 0 && def_sh[3] == 1 &&
                    def_off.w == 0 && def_off.h == -3 && def_scale == 1.0 && def_group != 0 &&
                    twice != NULL && twice[0] > 0.9 && twice[3] == 1;
    res("shadow-color-same", shadow_ok,
        "black=%g/%g off=(%g,%g) scale=%g group=%d twice=%g/%g",
        def[0], def[3], def_off.w, def_off.h, def_scale, def_group != 0,
        twice ? twice[0] : -1, twice ? twice[3] : -1);

    void *surface = make_surface(W, H);
    unsigned int before_use = pSurfaceUseCount(surface);
    id surf_layer = SEND(id)(C("CALayer"), S("new"));
    SEND(void, void *)(surf_layer, S("setContents:"), surface);
    unsigned int held_use = pSurfaceUseCount(surface);
    id surf_shadow = SEND(id, id)(SEND(id)(C("CALayer"), S("alloc")), S("initWithLayer:"), surf_layer);
    unsigned int after_use = pSurfaceUseCount(surface);
    id copied_contents = surf_shadow != NULL ? SEND(id)(surf_shadow, S("contents")) : NULL;
    SEND(void)(surf_shadow, S("release"));
    unsigned int dropped_use = pSurfaceUseCount(surface);
    SEND(void)(surf_layer, S("release"));
    unsigned int end_use = pSurfaceUseCount(surface);
    res("copy-surface", held_use == before_use + 1 && after_use == held_use + 1 &&
        copied_contents == surface && dropped_use == held_use && end_use == before_use,
        "before=%u held=%u initWithLayer=%u contents_match=%d dropped=%u end=%u",
        before_use, held_use, after_use, copied_contents == surface, dropped_use, end_use);
    pCFRelease(surface);

    SEND(void, double)(colored, S("setBorderWidth:"), 2.5);
    SEND(void, void *)(colored, S("setBorderColor:"), red);
    SEND(void, void *)(colored, S("setShadowColor:"), red);
    Sz off = { 3, -4 };
    SEND(void, Sz)(colored, S("setShadowOffset:"), off);
    SEND(void, double)(colored, S("setRasterizationScale:"), 2.0);
    SEND(void, char)(colored, S("setAllowsGroupOpacity:"), 0);
    double got_bw = (double) SEND(double)(colored, S("borderWidth"));
    void *got_bc = SEND(void *)(colored, S("borderColor"));
    void *got_sc = SEND(void *)(colored, S("shadowColor"));
    Sz got_off = (Sz) SEND(Sz)(colored, S("shadowOffset"));
    double got_scale = (double) SEND(double)(colored, S("rasterizationScale"));
    char got_group = (char) SEND(char)(colored, S("allowsGroupOpacity"));
    res("stored-properties", got_bw == 2.5 && pColorEqual(got_bc, red) && pColorEqual(got_sc, red) &&
        got_off.w == 3 && got_off.h == -4 && got_scale == 2.0 && got_group == 0,
        "border=%g border_color_match=%d shadow_color_match=%d off=(%g,%g) scale=%g group=%d",
        got_bw, pColorEqual(got_bc, red), pColorEqual(got_sc, red),
        got_off.w, got_off.h, got_scale, got_group != 0);

    pColorRelease(red);
    pColorRelease(blue);
    pRelease(bitmap);
    SEND(void)(pool, S("drain"));
    if (bad)
        printf("PROBE-FAIL layer-corner: %d of %d cases failed\n", bad, total);
    else
        printf("PROBE-OK layer-corner: %d cases\n", total);
    return bad != 0;
}
