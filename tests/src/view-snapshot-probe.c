/* view-snapshot-probe: -[NSView bitmapImageRepForCachingDisplayInRect:] and
 * -[NSView cacheDisplayInRect:toBitmapImageRep:] render a view and its subviews into a bitmap image
 * rep. Four solid-colour subviews sit at known places in a non-flipped content view; pixels are read
 * with colorAtX:y: (row 0 is the picture top, so a view y-up point vy reads at row H-1-vy). One named
 * check per requirement 1-6. On an unimplemented trunk the first method returns nil; the probe survives
 * that, records every case as a failure and exits 1 (red, not dead). With the fix all cases are green.
 * The only link dependency is libSystem; every framework symbol is loaded with dlopen/dlsym/objc_msgSend.
 * Prints "VIEW-SNAPSHOT <case> ok|FAIL (...)" then "PROBE-OK view-snapshot: N cases" or
 * "PROBE-FAIL view-snapshot: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { Point at; Size size; } Rect;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static void die(const char *what) {
    const char *why = dlerror();
    printf("PROBE-FAIL view-snapshot: %s: %s\n", what, why ? why : "");
    exit(1);
}
static void *need(void *lib, const char *name) {
    void *s = dlsym(lib, name);
    if (!s)
        die(name);
    return s;
}

static int failed, total;
static void res(const char *name, int ok, const char *detail) {
    printf("VIEW-SNAPSHOT %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
    fflush(stdout);
    total++;
    if (!ok)
        failed++;
}

/* START_VIEW_SNAPSHOT_COLOR_VIEW */
/* ---------- ColorView: an NSView whose drawRect: fills its dirty rect with a colour ---------- */
#define MAXCV 8
static id cv_views[MAXCV];
static id cv_colors[MAXCV];
static int cv_n;
static void (*nsrectfill_fn)(Rect);

static void colorview_register(id view, id color) {
    if (cv_n < MAXCV) {
        cv_views[cv_n] = view;
        cv_colors[cv_n] = color;
        cv_n++;
    }
}

static id colorview_color_for(id view) {
    int i;
    for (i = 0; i < cv_n; i++)
        if (cv_views[i] == view)
            return cv_colors[i];
    return NULL;
}

static void colorview_setcolor(id self, SEL cmd, id color) {
    colorview_register(self, color);
}

static void colorview_draw(id self, SEL cmd, Rect rect) {
    id color = colorview_color_for(self);
    if (color)
        SEND(void)(color, S("set"));
    nsrectfill_fn(rect);
}
/* END_VIEW_SNAPSHOT_COLOR_VIEW */

/* START_VIEW_SNAPSHOT_FLIPPED_BANDS */
/* ---------- FlippedBandsView: a flipped view drawing a red top band and a green bottom band ---------- */
static id g_band_red, g_band_green;

static signed char flipped_is_flipped(id self, SEL cmd) {
    (void)self;
    (void)cmd;
    return 1;
}

static void flipped_draw(id self, SEL cmd, Rect rect) {
    (void)self;
    (void)cmd;
    (void)rect;
    SEND(void)(g_band_red, S("set"));
    nsrectfill_fn((Rect) { { 0, 0 }, { 200, 100 } });
    SEND(void)(g_band_green, S("set"));
    nsrectfill_fn((Rect) { { 0, 100 }, { 200, 100 } });
}
/* END_VIEW_SNAPSHOT_FLIPPED_BANDS */

static id make_color(double r, double g, double b, double a) {
    return SEND(id, double, double, double, double)(C("NSColor"), S("colorWithRed:green:blue:alpha:"), r, g, b, a);
}

static id g_content;

static id make_color_view(Rect frame, id color) {
    id v = SEND(id, Rect)(SEND(id)(C("ColorView"), S("alloc")), S("initWithFrame:"), frame);
    SEND(void, id)(v, S("setColor:"), color);
    SEND(void, id)(g_content, S("addSubview:"), v);
    return v;
}

/* START_VIEW_SNAPSHOT_HELPERS */
/* ---------- snapshot calls and pixel reading ---------- */
static id draw_full(id view, Rect rect) {
    return SEND(id, Rect)(view, S("bitmapImageRepForCachingDisplayInRect:"), rect);
}
static void paint(id view, Rect rect, id rep) {
    SEND(void, Rect, id)(view, S("cacheDisplayInRect:toBitmapImageRep:"), rect, rep);
}
static id pixel_color(id rep, int x, int y) {
    return SEND(id, long, long)(rep, S("colorAtX:y:"), (long)x, (long)y);
}
static int close_to(double a, double b) {
    double d = a - b;
    if (d < 0)
        d = -d;
    return d <= 0.08; /* solid 8-bit fills are exact; tolerate colour-space conversion */
}
static int pixel_is(id rep, int x, int y, double r, double g, double b, double a) {
    id c = pixel_color(rep, x, y);
    double cr, cg, cb, ca;
    if (c == NULL)
        return 0;
    cr = SEND(double)(c, S("redComponent"));
    cg = SEND(double)(c, S("greenComponent"));
    cb = SEND(double)(c, S("blueComponent"));
    ca = SEND(double)(c, S("alphaComponent"));
    return close_to(cr, r) && close_to(cg, g) && close_to(cb, b) && close_to(ca, a);
}
static int pixel_clear(id rep, int x, int y) {
    id c = pixel_color(rep, x, y);
    if (c == NULL)
        return 0;
    return SEND(double)(c, S("alphaComponent")) <= 0.08;
}
/* END_VIEW_SNAPSHOT_HELPERS */

/* START_VIEW_SNAPSHOT_TRUNK_GATE */
/* On trunk the first snapshot method is unimplemented and returns nil; survive it and fail every case. */
static int trunk_unimplemented(id content, Rect full) {
    id gate = draw_full(content, full);
    if (gate != NULL)
        return 0;
    res("size-and-format", 0, "bitmapImageRepForCachingDisplayInRect: returned nil (unimplemented on trunk)");
    res("descendants-at-their-places", 0, "no bitmap rep: the snapshot method is unimplemented on trunk");
    res("flipped-view-not-flipped", 0, "no bitmap rep: the snapshot method is unimplemented on trunk");
    res("part-of-the-view", 0, "no bitmap rep: the snapshot method is unimplemented on trunk");
    res("transparent-stays-transparent", 0, "no bitmap rep: the snapshot method is unimplemented on trunk");
    res("view-without-window", 0, "no bitmap rep: the snapshot method is unimplemented on trunk");
    return 1;
}
/* END_VIEW_SNAPSHOT_TRUNK_GATE */

int main(void) {
    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
    void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
    void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
    if (!objc || !foundation || !appkit)
        die("cannot load the frameworks");
    dlopen("/usr/lib/AppKitExtras.dylib", RTLD_NOW | RTLD_GLOBAL); /* product behaviour library, if present */
    msg = need(objc, "objc_msgSend");
    getClass = need(objc, "objc_getClass");
    selector = need(objc, "sel_registerName");
    ((void (*)(void))need(objc, "objc_autoreleasePoolPush"))();
    nsrectfill_fn = need(appkit, "NSRectFill");

    id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
    signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
    void (*register_class)(id) = need(objc, "objc_registerClassPair");

    id colorview_class = allocate_class(C("NSView"), "ColorView", 0);
    add_method(colorview_class, S("setColor:"), (void *)colorview_setcolor, "v24@0:8@16");
    add_method(colorview_class, S("drawRect:"), (void *)colorview_draw, "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
    register_class(colorview_class);

    id flipped_class = allocate_class(C("NSView"), "FlippedBandsView", 0);
    add_method(flipped_class, S("isFlipped"), (void *)flipped_is_flipped, "c16@0:8");
    add_method(flipped_class, S("drawRect:"), (void *)flipped_draw, "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
    register_class(flipped_class);

    id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
    SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
    SEND(void)(app, S("finishLaunching"));

    Rect full = { { 0, 0 }, { 200, 200 } };
    id window = SEND(id, Rect, unsigned long, unsigned long, signed char)(
        SEND(id)(C("NSWindow"), S("alloc")),
        S("initWithContentRect:styleMask:backing:defer:"), full, 1 | 2 | 4 | 8, 2, 0);
    if (!window)
        die("no window");
    id content = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), full);
    SEND(void, id)(window, S("setContentView:"), content);
    g_content = content;

    id ref_red = make_color(1, 0, 0, 1);
    id ref_green = make_color(0, 1, 0, 1);
    id ref_blue = make_color(0, 0, 1, 1);
    id ref_yellow = make_color(1, 1, 0, 1);
    g_band_red = make_color(1, 0, 0, 1);
    g_band_green = make_color(0, 1, 0, 1);

    make_color_view((Rect) { { 10, 10 }, { 40, 40 } }, ref_red);
    make_color_view((Rect) { { 60, 10 }, { 40, 40 } }, ref_green);
    id blue = make_color_view((Rect) { { 10, 60 }, { 40, 40 } }, ref_blue);
    SEND(void, signed char)(blue, S("setHidden:"), 1);
    make_color_view((Rect) { { 60, 60 }, { 40, 40 } }, ref_yellow);

    if (trunk_unimplemented(content, full)) {
        printf("PROBE-FAIL view-snapshot: %d of %d cases failed\n", failed, total);
        fflush(stdout);
        return 1;
    }

    /* START_CASE_SIZE_FORMAT */
    /* 1: size is the view rect times the window scale, 8 bit / 4 channel / alpha; empty or out-of-view -> nil */
    {
        id rep = draw_full(content, full);
        int ok = (rep != NULL);
        if (ok) {
            int pw = SEND(int)(rep, S("pixelsWide"));
            int ph = SEND(int)(rep, S("pixelsHigh"));
            int bpp = SEND(int)(rep, S("bitsPerPixel"));
            int spp = SEND(int)(rep, S("samplesPerPixel"));
            signed char alpha = SEND(signed char)(rep, S("hasAlpha"));
            ok = (pw == 200 && ph == 200 && bpp == 32 && spp == 4 && alpha);
        }
        id repnil = draw_full(content, (Rect) { { 0, 0 }, { 0, 0 } });
        id repout = draw_full(content, (Rect) { { 300, 300 }, { 20, 20 } });
        ok = ok && (repnil == NULL) && (repout == NULL);
        res("size-and-format", ok, ok ? "200x200 8bit 4ch alpha, empty/out -> nil" : "nil or wrong format");
    }
    /* END_CASE_SIZE_FORMAT */

    /* START_CASE_DESCENDANTS */
    /* 2: descendants at their places; hidden descendant absent and its place transparent; a visible sibling in
     * the same band is the control that the band draws; nothing spills past a subview frame. Non-flipped content:
     * view y-up vy reads at picture row 199-vy. */
    {
        id rep = draw_full(content, full);
        paint(content, full, rep);
        int ok = pixel_is(rep, 30, 169, 1, 0, 0, 1);    /* red centre, view (30,30) */
        ok = ok && pixel_is(rep, 80, 169, 0, 1, 0, 1);  /* green centre, view (80,30) */
        ok = ok && pixel_is(rep, 80, 119, 1, 1, 0, 1);  /* yellow centre, view (80,80): visible control */
        ok = ok && !pixel_is(rep, 30, 119, 0, 0, 1, 1); /* hidden blue centre, view (30,80): not blue */
        ok = ok && pixel_clear(rep, 30, 119);           /* and its place stays transparent */
        ok = ok && pixel_clear(rep, 55, 169);           /* just right of red: red stays in its frame */
        res("descendants-at-their-places", ok, ok ? "red green yellow; hidden blue absent; no spill" : "wrong pixel");
    }
    /* END_CASE_DESCENDANTS */

    /* START_CASE_FLIPPED */
    /* 3: a flipped view is not flipped in the picture: its top is the picture top. The flipped root draws red
     * over its top half and green over its bottom half in y-down coordinates; rows 50 and 150. */
    {
        id flipped = SEND(id, Rect)(SEND(id)(C("FlippedBandsView"), S("alloc")), S("initWithFrame:"), full);
        id rep = draw_full(flipped, full);
        int ok = (rep != NULL);
        if (ok) {
            paint(flipped, full, rep);
            ok = pixel_is(rep, 100, 50, 1, 0, 0, 1) && pixel_is(rep, 100, 150, 0, 1, 0, 1);
        }
        res("flipped-view-not-flipped", ok, ok ? "top red bottom green" : "flipped or not drawn");
    }
    /* END_CASE_FLIPPED */

    /* START_CASE_PARTIAL_RECT */
    /* 4: a rectangle with a nonzero origin gives exactly that part. Green frame {60,10,40,40}; the 40x40 rep is
     * that block, all green, its origin mapping to the block's top-left. */
    {
        Rect part = (Rect) { { 60, 10 }, { 40, 40 } };
        id rep = draw_full(content, part);
        int ok = (rep != NULL) && SEND(int)(rep, S("pixelsWide")) == 40 && SEND(int)(rep, S("pixelsHigh")) == 40;
        if (ok) {
            paint(content, part, rep);
            ok = pixel_is(rep, 0, 0, 0, 1, 0, 1) && pixel_is(rep, 20, 20, 0, 1, 0, 1);
        }
        res("part-of-the-view", ok, ok ? "origin maps to the green block" : "wrong part or size");
    }
    /* END_CASE_PARTIAL_RECT */

    /* START_CASE_TRANSPARENT_ERASE */
    /* 5: a transparent place stays transparent and earlier contents are erased: after a full paint the red is
     * there; repainting a different empty rect into the same rep clears the whole bitmap first, so the old red
     * pixel is gone and transparent. */
    {
        id rep = draw_full(content, full);
        paint(content, full, rep);
        int first = pixel_is(rep, 30, 169, 1, 0, 0, 1);
        paint(content, (Rect) { { 150, 150 }, { 40, 40 } }, rep);
        int erased = !pixel_is(rep, 30, 169, 1, 0, 0, 1);
        int clear = pixel_clear(rep, 30, 169);
        res("transparent-stays-transparent", first && erased && clear,
            first ? "red then erased to clear" : "first paint had no red");
    }
    /* END_CASE_TRANSPARENT_ERASE */

    /* START_CASE_WINDOW_LESS */
    /* 6: a view without a window draws the same, and the current graphics context is restored. */
    {
        id before_ctx = SEND(id)(C("NSGraphicsContext"), S("currentContext"));
        id root = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), full);
        id rv = SEND(id, Rect)(SEND(id)(C("ColorView"), S("alloc")), S("initWithFrame:"),
                               (Rect) { { 10, 10 }, { 40, 40 } });
        SEND(void, id)(rv, S("setColor:"), ref_red);
        SEND(void, id)(root, S("addSubview:"), rv);
        id rep = draw_full(root, full);
        int ok = (rep != NULL) && SEND(int)(rep, S("pixelsWide")) == 200 && SEND(int)(rep, S("pixelsHigh")) == 200;
        if (ok) {
            paint(root, full, rep);
            ok = pixel_is(rep, 30, 169, 1, 0, 0, 1);
        }
        id after_ctx = SEND(id)(C("NSGraphicsContext"), S("currentContext"));
        ok = ok && (before_ctx == after_ctx);
        res("view-without-window", ok, ok ? "draws without a window; context restored" : "nil, wrong pixels or context");
    }
    /* END_CASE_WINDOW_LESS */

    if (failed)
        printf("PROBE-FAIL view-snapshot: %d of %d cases failed\n", failed, total);
    else
        printf("PROBE-OK view-snapshot: %d cases\n", total);
    fflush(stdout);
    return failed != 0;
}
