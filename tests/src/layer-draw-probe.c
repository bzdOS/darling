/* layer-draw-probe: what a browser's software output needs from Core Animation on the Wayland backend, without a
 * browser. It is linked like one: the CA names come from QuartzCoreExtras.
 * Checks made before the window, reported as "LAYER-DRAW-PROBE CHECKS ok" or "... CHECKS failed=<names>,":
 *   names    each class and metaclass is the one the runtime knows by that name, the string constants read as on
 *            macOS, CACurrentMediaTime advances, the two CATransform3D values are real matrices;
 *   detach   no layer keeps a pointer to a layer context that has gone away or taken another layer;
 *   viewalpha the alpha of a view reaches its layer at once, with no animation of the opacity;
 *   groups   actions can be disabled for a transaction and every committed group is deallocated;
 *   usecount an IOSurface is in use exactly while a layer holds it;
 *   walk     what a walk over the sublayers holds stays alive when the layer is emptied during the walk, and a
 *            delegate that does this from -drawLayer:inContext: leaves the walk going over all the children.
 * The view tree is the one a browser builds for software output: a layer backed content view holding a view with
 * a hosted layer. The hosted layer gets contents (a solid #2040c0 CGImage), a sublayer with a #ff0000
 * background, a sublayer showing an IOSurface filled with #c0c020, and a geometry flipped container whose
 * picture (upper half #c02080, lower half #20c0c0, contentsScale 2, gravity top left) has to appear upright near
 * the top of the container. One second later only the contents are replaced (#20c040), with no -display call;
 * after that the same IOSurface is refilled with #ff8000 and only -setContentsChanged is sent. The #ff0000 square
 * starts to the right of its place and gets there at the end, moved by -setTransform: alone.
 * Then two changes that arrive while a display pass runs have to reach the screen with a pass of their own: the
 * drawRect: of an opaque view marks a sibling that has been drawn already (REMARK ok|lost|undrawn), and the delegate
 * of the last sublayer recolours a sublayer composited before it, from #804000 to #6000a0.
 * Runs the event loop until the host has taken its snapshot (DRAW_PROBE_TAKEN), without a host for
 * LAYER_DRAW_SECS (default 15) seconds.
 * Prints LAYER-DRAW-PROBE CHECKS, ALPHA, SURFACE, READY, CHANGED, REFILLED, MOVED, REMARK, INNER and DONE. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { double x, y, w, h; } R;
typedef struct { double m[16]; } T3; /* CATransform3D */
extern void *objc_getClass(const char *);
extern void *object_getClass(void *);
extern void *sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);
extern void *class_getMethodImplementation(void *, void *);
extern void *class_replaceMethod(void *, void *, void *, const char *);
extern void *objc_allocateClassPair(void *, const char *, unsigned long);
extern signed char class_addMethod(void *, void *, void *, const char *);
extern void objc_registerClassPair(void *);
extern void *CGColorSpaceCreateDeviceRGB(void);
extern int CFRunLoopRunInMode(void *, double, unsigned char);
extern void *CGColorCreate(void *, const double *);
extern void *CGBitmapContextCreate(void *, unsigned long, unsigned long, unsigned long, unsigned long, void *,
                                   unsigned int);
extern void CGContextSetRGBFillColor(void *, double, double, double, double);
extern void CGContextFillRect(void *, R);
extern void CGContextRelease(void *);
extern void *CGBitmapContextCreateImage(void *);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
extern int usleep(unsigned int);
extern void *objc_allocateClassPair(void *, const char *, unsigned long);
extern void objc_registerClassPair(void *);
extern signed char class_addMethod(void *, void *, void *, const char *);
extern int access(const char *, int);

extern double CACurrentMediaTime(void);
extern T3 CATransform3DMakeTranslation(double, double, double);
extern const T3 CATransform3DIdentity;
extern void *const kCAFilterLinear;
extern void *const kCAFilterNearest;
extern void *const kCAGravityTopLeft;
extern void *const kCATransactionDisableActions;
extern void *const CADynamicRangeHigh;
extern void *const CADynamicRangeStandard;
#define LINKED_CLASS(name) extern char class_##name __asm__("_OBJC_CLASS_$_" #name);
LINKED_CLASS(CAContext)
LINKED_CLASS(CAEDRMetadata)
LINKED_CLASS(CALayer)
LINKED_CLASS(CALayerHost)
LINKED_CLASS(CAMetalDisplayLink)
LINKED_CLASS(CAMetalLayer)
LINKED_CLASS(CAOpenGLLayer)
LINKED_CLASS(CAShapeLayer)
LINKED_CLASS(CATransaction)
LINKED_CLASS(CATransformLayer)
extern char metaclass_CAMetalLayer __asm__("_OBJC_METACLASS_$_CAMetalLayer");
extern char metaclass_CAOpenGLLayer __asm__("_OBJC_METACLASS_$_CAOpenGLLayer");

#define S(x) sel_registerName(x)
#define M(...) objc_msgSend(__VA_ARGS__)
#define C(x) objc_getClass(x)

static void *new_pool(void) { return M(M(C("NSAutoreleasePool"), S("alloc")), S("init")); }
static void drain(void *pool) { M(pool, S("drain")); }
static void *new_layer(void) { return M(M(C("CALayer"), S("alloc")), S("init")); }

static void set_rect(void *object, const char *selector, R rect)
{
    ((void (*)(void *, void *, R))objc_msgSend)(object, S(selector), rect);
}

static void set_double(void *object, const char *selector, double value)
{
    ((void (*)(void *, void *, double))objc_msgSend)(object, S(selector), value);
}

static void *new_view(R frame)
{
    return ((void *(*)(void *, void *, R))objc_msgSend)(M(C("NSView"), S("alloc")), S("initWithFrame:"), frame);
}

static int is_string(void *value, const char *expected)
{
    void *string = M(C("NSString"), S("stringWithUTF8String:"), expected);
    return value && ((signed char (*)(void *, void *, void *))objc_msgSend)(value, S("isEqualToString:"), string);
}

static void begin_without_actions(void)
{
    M(C("CATransaction"), S("begin"));
    M(C("CATransaction"), S("setValue:forKey:"), M(C("NSNumber"), S("numberWithBool:"), 1),
      kCATransactionDisableActions);
}

static int actions_disabled(void)
{
    return ((signed char (*)(void *, void *))objc_msgSend)(C("CATransaction"), S("disableActions")) != 0;
}

/* premultiplied BGRA: kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little */
static void *new_bitmap(void *space, int width, int height)
{
    return CGBitmapContextCreate(0, width, height, 8, width * 4, space, 2 | (2 << 12));
}

static void fill(void *bitmap, R rect, int red, int green, int blue)
{
    CGContextSetRGBFillColor(bitmap, red / 255.0, green / 255.0, blue / 255.0, 1.0);
    CGContextFillRect(bitmap, rect);
}

static void *solid_image(void *space, int red, int green, int blue)
{
    void *bitmap = new_bitmap(space, 400, 300);
    R all = {0, 0, 400, 300};
    fill(bitmap, all, red, green, blue);
    return CGBitmapContextCreateImage(bitmap);
}

static void *two_colour_image(void *space)
{
    void *bitmap = new_bitmap(space, 200, 160);
    R upper = {0, 80, 200, 80}, lower = {0, 0, 200, 80}; /* Core Graphics counts y from the bottom */
    fill(bitmap, upper, 0xc0, 0x20, 0x80);
    fill(bitmap, lower, 0x20, 0xc0, 0xc0);
    return CGBitmapContextCreateImage(bitmap);
}

/* The IOSurface functions are taken from the framework's own handle, so that the probe builds and runs on a tree
 * that has no working IOSurface; it gets no surface there. */
static void *(*surface_create)(void *);
static int (*surface_lock)(void *, unsigned int, unsigned int *);
static int (*surface_unlock)(void *, unsigned int, unsigned int *);
static unsigned char *(*surface_base)(void *);
static unsigned long (*surface_row_bytes)(void *);
static int (*surface_in_use)(void *);
static void **surface_width_key, **surface_height_key, **surface_format_key;

static int load_surface_functions(void)
{
    void *h = dlopen("/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface", 1 /* RTLD_LAZY */);
    if (!h) return 0;
    surface_create = (void *)dlsym(h, "IOSurfaceCreate");
    surface_lock = (void *)dlsym(h, "IOSurfaceLock");
    surface_unlock = (void *)dlsym(h, "IOSurfaceUnlock");
    surface_base = (void *)dlsym(h, "IOSurfaceGetBaseAddress");
    surface_row_bytes = (void *)dlsym(h, "IOSurfaceGetBytesPerRow");
    surface_in_use = (void *)dlsym(h, "IOSurfaceIsInUse");
    surface_width_key = dlsym(h, "kIOSurfaceWidth");
    surface_height_key = dlsym(h, "kIOSurfaceHeight");
    surface_format_key = dlsym(h, "kIOSurfacePixelFormat");
    return surface_create && surface_lock && surface_unlock && surface_base && surface_row_bytes && surface_in_use &&
           surface_width_key && surface_height_key && surface_format_key;
}

/* 100x80 pixels of one colour */
static int fill_surface(void *surface, int red, int green, int blue)
{
    int x, y;
    if (!surface || surface_lock(surface, 0, 0) != 0) return 0;
    unsigned char *pixels = surface_base(surface);
    for (y = 0; pixels && y < 80; y++) {
        unsigned char *p = pixels + y * surface_row_bytes(surface);
        for (x = 0; x < 100; x++, p += 4) {
            p[0] = blue;
            p[1] = green;
            p[2] = red;
            p[3] = 0xff;
        }
    }
    surface_unlock(surface, 0, 0);
    return pixels != 0;
}

static void *solid_surface(int red, int green, int blue)
{
    if (!surface_create) return 0;
    void *properties = M(C("NSMutableDictionary"), S("dictionary"));
    M(properties, S("setObject:forKey:"), M(C("NSNumber"), S("numberWithInt:"), 100), *surface_width_key);
    M(properties, S("setObject:forKey:"), M(C("NSNumber"), S("numberWithInt:"), 80), *surface_height_key);
    M(properties, S("setObject:forKey:"), M(C("NSNumber"), S("numberWithInt:"), (int)'BGRA'), *surface_format_key);

    void *surface = surface_create(properties);
    return fill_surface(surface, red, green, blue) ? surface : 0;
}

static int check_names(void)
{
    static const struct { const char *name; void *symbol; } classes[] = {
        {"CAContext", &class_CAContext},         {"CAEDRMetadata", &class_CAEDRMetadata},
        {"CALayer", &class_CALayer},             {"CALayerHost", &class_CALayerHost},
        {"CAMetalLayer", &class_CAMetalLayer},   {"CAMetalDisplayLink", &class_CAMetalDisplayLink},
        {"CAOpenGLLayer", &class_CAOpenGLLayer}, {"CAShapeLayer", &class_CAShapeLayer},
        {"CATransaction", &class_CATransaction}, {"CATransformLayer", &class_CATransformLayer},
    };
    /* volatile: the references must reach the linker although nothing depends on the values */
    static const void *volatile referenced[] = {&CADynamicRangeHigh, &CADynamicRangeStandard};
    int ok = referenced[0] && referenced[1];
    unsigned i;

    for (i = 0; i < sizeof classes / sizeof *classes; i++)
        if (C(classes[i].name) != classes[i].symbol) {
            printf("LAYER-DRAW-PROBE class %s is not the linked one\n", classes[i].name);
            ok = 0;
        }
    if (object_getClass(C("CAMetalLayer")) != (void *)&metaclass_CAMetalLayer ||
        object_getClass(C("CAOpenGLLayer")) != (void *)&metaclass_CAOpenGLLayer) {
        printf("LAYER-DRAW-PROBE a metaclass is not the linked one\n");
        ok = 0;
    }
    if (!is_string(kCAFilterLinear, "linear") || !is_string(kCAFilterNearest, "nearest") ||
        !is_string(kCAGravityTopLeft, "topLeft") || !kCATransactionDisableActions) {
        printf("LAYER-DRAW-PROBE a string constant is wrong\n");
        ok = 0;
    }

    double before = CACurrentMediaTime();
    usleep(50000);
    double after = CACurrentMediaTime();
    if (!(before > 0 && after - before > 0.04 && after - before < 5)) {
        printf("LAYER-DRAW-PROBE media time %f then %f\n", before, after);
        ok = 0;
    }

    T3 t = CATransform3DMakeTranslation(3, 4, 5), one = CATransform3DIdentity;
    if (!(t.m[0] == 1 && t.m[5] == 1 && t.m[10] == 1 && t.m[15] == 1 && t.m[12] == 3 && t.m[13] == 4 && t.m[14] == 5 &&
          one.m[0] == 1 && one.m[5] == 1 && one.m[10] == 1 && one.m[15] == 1 && one.m[12] == 0)) {
        printf("LAYER-DRAW-PROBE a transform is wrong\n");
        ok = 0;
    }
    return ok;
}

static void *context_of(void *layer) { return M(layer, S("_context")); }

static unsigned long retain_count(void *object)
{
    return ((unsigned long (*)(void *, void *))objc_msgSend)(object, S("retainCount"));
}

/* Only the pointers are compared: a stale one is not followed. */
static int check_detach(void)
{
    R bounds = {0, 0, 40, 30};
    int ok = 1;
    void *layer = new_layer(), *child = new_layer(), *old = new_layer(), *now = new_layer();
    void *pool = new_pool();
    void *view = new_view(bounds);

    /* a hosted layer that its owner keeps longer than the view */
    M(layer, S("addSublayer:"), child);
    M(view, S("setLayer:"), layer);
    M(view, S("setWantsLayer:"), 1);
    if (!context_of(layer) || !context_of(child)) {
        printf("LAYER-DRAW-PROBE a hosted layer got no context\n");
        ok = 0;
    }
    M(view, S("release"));
    drain(pool);
    if (retain_count(layer) != 1 || context_of(layer) || context_of(child)) {
        printf("LAYER-DRAW-PROBE after the view: retain %lu context %p %p\n", retain_count(layer), context_of(layer),
               context_of(child));
        ok = 0;
    }

    /* another layer given to the same view */
    pool = new_pool();
    view = new_view(bounds);
    M(view, S("setLayer:"), old);
    M(view, S("setWantsLayer:"), 1);
    M(view, S("setLayer:"), now);
    if (context_of(old) || !context_of(now)) {
        printf("LAYER-DRAW-PROBE after -setLayer: context old %p new %p\n", context_of(old), context_of(now));
        ok = 0;
    }
    M(view, S("release"));
    drain(pool);
    if (context_of(now)) {
        printf("LAYER-DRAW-PROBE after the second view: context %p\n", context_of(now));
        ok = 0;
    }
    M(layer, S("release"));
    M(child, S("release"));
    M(old, S("release"));
    M(now, S("release"));
    return ok;
}

/* the layer has this opacity already and no animation is on its way to it */
static int opacity_settled(const char *when, void *layer, double want)
{
    void *key = M(C("NSString"), S("stringWithUTF8String:"), "opacity");
    void *number = M(layer, S("valueForKey:"), key), *animation = M(layer, S("animationForKey:"), key);
    double got = number ? ((double (*)(void *, void *))objc_msgSend)(number, S("doubleValue")) : -1;
    if (got == want && !animation) return 1;
    printf("LAYER-DRAW-PROBE view alpha %s: opacity %g want %g animation %p\n", when, got, want, animation);
    return 0;
}

static int check_view_alpha(void)
{
    R bounds = {0, 0, 40, 30};
    void *pool = new_pool();
    void *view = new_view(bounds), *first = new_layer(), *second = new_layer();

    set_double(view, "setAlphaValue:", 0.5);
    M(view, S("setLayer:"), first);
    M(view, S("setWantsLayer:"), 1);
    int ok = opacity_settled("given before the layer", first, 0.5);
    set_double(view, "setAlphaValue:", 0.25);
    ok &= opacity_settled("changed", first, 0.25);
    M(view, S("setLayer:"), second);
    ok &= opacity_settled("under another layer", second, 0.25);
    M(view, S("release"));
    /* a changed layer has queued a redraw, which keeps the view until the main run loop has made it */
    CFRunLoopRunInMode(M(C("NSString"), S("stringWithUTF8String:"), "kCFRunLoopDefaultMode"), 0, 0);
    drain(pool);
    if (retain_count(first) != 1 || retain_count(second) != 1) {
        printf("LAYER-DRAW-PROBE view alpha after the view: retain %lu %lu\n", retain_count(first),
               retain_count(second));
        ok = 0;
    }
    M(first, S("release"));
    M(second, S("release"));
    return ok;
}

static int dead_groups;
static void (*group_dealloc)(void *, void *);

static void counting_dealloc(void *self, void *cmd)
{
    dead_groups++;
    group_dealloc(self, cmd);
}

static int check_groups(void)
{
    void *group = C("CATransactionGroup"), *transaction = C("CATransaction");
    if (!group) return 0;
    group_dealloc = class_getMethodImplementation(group, S("dealloc"));
    class_replaceMethod(group, S("dealloc"), (void *)counting_dealloc, "v16@0:8");
    M(transaction, S("commit")); /* an implicit group that earlier calls may have left */

    void *pool = new_pool();
    dead_groups = 0;
    M(transaction, S("begin"));
    M(transaction, S("begin"));
    M(transaction, S("commit"));
    M(transaction, S("commit"));
    drain(pool);
    int nested = dead_groups;

    pool = new_pool();
    begin_without_actions();
    int inside = actions_disabled();
    M(transaction, S("commit"));
    int outside = actions_disabled(); /* this makes an implicit group */
    M(transaction, S("commit"));
    drain(pool);

    if (nested == 2 && inside && !outside && dead_groups == 4) return 1;
    printf("LAYER-DRAW-PROBE transaction groups freed %d then %d, actions disabled inside %d after %d\n", nested,
           dead_groups, inside, outside);
    return 0;
}

static int check_usecount(void)
{
    void *surface = solid_surface(0, 0, 0);
    if (!surface) return 0;
    void *layer = new_layer(), *other = new_layer();
    void *pool = new_pool();
    int before = surface_in_use(surface);
    M(layer, S("setContents:"), surface);
    int held = surface_in_use(surface);
    M(other, S("setContents:"), surface);
    M(layer, S("setContents:"), 0);
    int held_by_other = surface_in_use(surface);
    M(other, S("release"));
    drain(pool);
    int after_dealloc = surface_in_use(surface);
    M(layer, S("setContents:"), surface);
    M(layer, S("setContents:"), surface);
    M(layer, S("setContents:"), 0);
    int after_reset = surface_in_use(surface);
    M(layer, S("release"));

    if (!before && held && held_by_other && !after_dealloc && !after_reset) return 1;
    printf("LAYER-DRAW-PROBE in use: %d %d %d %d %d\n", before, held, held_by_other, after_dealloc, after_reset);
    return 0;
}

static int dead_layers, walk_draws, walk_deaths;
static void *walk_parent;
static void (*layer_dealloc)(void *, void *);

static void counting_layer_dealloc(void *self, void *cmd)
{
    dead_layers++;
    layer_dealloc(self, cmd);
}

/* The delegate of each child: the first one drawn empties the parent. */
static void walk_draw(void *self, void *cmd, void *layer, void *context)
{
    (void)self, (void)cmd, (void)layer, (void)context;
    if (++walk_draws == 1) {
        M(walk_parent, S("setSublayers:"), 0);
        walk_deaths = dead_layers;
    }
}

/* A layer whose only owner is the parent's sublayer list. */
static void *add_owned_child(void *parent)
{
    R bounds = {0, 0, 10, 10};
    void *child = new_layer();
    set_rect(child, "setBounds:", bounds);
    M(parent, S("addSublayer:"), child);
    M(child, S("release"));
    return child;
}

static int check_walk(void *space)
{
    void *layer_class = C("CALayer");
    layer_dealloc = (void *)class_getMethodImplementation(layer_class, S("dealloc"));
    class_replaceMethod(layer_class, S("dealloc"), (void *)counting_layer_dealloc, "v16@0:8");

    /* adding a layer autoreleases it: the pool is drained before anything is measured */
    void *pool = new_pool();
    void *parent = new_layer();
    add_owned_child(parent);
    drain(pool);

    pool = new_pool();
    M(parent, S("sublayers")); /* what a walk holds */
    dead_layers = 0;
    M(parent, S("setSublayers:"), 0);
    int held = dead_layers == 0;
    drain(pool);
    M(parent, S("release"));
    if (!held) {
        /* the walk below would go over freed memory */
        printf("LAYER-DRAW-PROBE a sublayer died under a walk\n");
        class_replaceMethod(layer_class, S("dealloc"), (void *)layer_dealloc, "v16@0:8");
        return 0;
    }

    void *delegate_class = objc_allocateClassPair(C("NSObject"), "LayerDrawProbeWalkDelegate", 0);
    class_addMethod(delegate_class, S("drawLayer:inContext:"), (void *)walk_draw, "v32@0:8@16^v24");
    objc_registerClassPair(delegate_class);
    void *delegate = M(M(delegate_class, S("alloc")), S("init"));

    pool = new_pool();
    R bounds = {0, 0, 40, 30};
    int i;
    parent = new_layer();
    set_rect(parent, "setBounds:", bounds);
    for (i = 0; i < 3; i++)
        M(add_owned_child(parent), S("setDelegate:"), delegate);
    drain(pool);

    pool = new_pool();
    walk_parent = parent;
    dead_layers = walk_draws = walk_deaths = 0;
    M(parent, S("renderInContext:"), new_bitmap(space, 40, 30));
    drain(pool);
    M(parent, S("release"));
    M(delegate, S("release"));
    class_replaceMethod(layer_class, S("dealloc"), (void *)layer_dealloc, "v16@0:8");

    if (walk_draws == 3 && walk_deaths == 0) return 1;
    printf("LAYER-DRAW-PROBE walk: %d of 3 children drawn, %d died during it\n", walk_draws, walk_deaths);
    return 0;
}

/* the window is up until the host has taken its snapshot, which it reports by creating the file named in
 * DRAW_PROBE_TAKEN; without a host to wait for the probe goes on for secs */
static int keep_running(int turn, int secs)
{
    const char *taken = getenv("DRAW_PROBE_TAKEN");
    return taken ? access(taken, 0) != 0 : turn < secs * 5;
}

static void *mark_layer, *mark_after;
static int mark_armed;

/* drawLayer:inContext: of the delegate: the layers below have been composited by now */
static void draw_and_recolour(void *self, void *cmd, void *layer, void *context)
{
    if (!mark_armed) return;
    mark_armed = 0;
    M(mark_layer, S("setBackgroundColor:"), mark_after);
    printf("LAYER-DRAW-PROBE INNER\n");
    fflush(stdout);
}

static void *early_view, *late_view;
static int early_draws, remark_armed;

/* drawRect: of both views: the later one marks the earlier one, which this pass has left behind */
static void draw_and_remark(void *self, void *cmd, R rect)
{
    if (self == early_view) early_draws++;
    if (self == late_view && remark_armed) {
        remark_armed = 0;
        M(early_view, S("setNeedsDisplay:"), 1);
    }
}

/* an opaque view is displayed on its own, after the siblings before it */
static signed char only_the_later_is_opaque(void *self, void *cmd) { return self == late_view; }

static void register_probe_classes(void)
{
    void *view = objc_allocateClassPair(C("NSView"), "LayerDrawProbeView", 0);
    class_addMethod(view, S("drawRect:"), (void *)draw_and_remark, "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
    class_addMethod(view, S("isOpaque"), (void *)only_the_later_is_opaque, "c16@0:8");
    objc_registerClassPair(view);

    void *delegate = objc_allocateClassPair(C("NSObject"), "LayerDrawProbeDelegate", 0);
    class_addMethod(delegate, S("drawLayer:inContext:"), (void *)draw_and_recolour, "v32@0:8@16^v24");
    objc_registerClassPair(delegate);
}

static void *new_probe_view(R frame)
{
    return ((void *(*)(void *, void *, R))objc_msgSend)(M(C("LayerDrawProbeView"), S("alloc")), S("initWithFrame:"),
                                                        frame);
}

/* START_LAYER_BACKGROUND_ALPHA_PROBE */
/* Contract: a layer background with alpha 0.5 over an empty bitmap must leave
 * pixel alpha 128 at opacity 1, 64 at opacity 0.5, and 64 under a parent layer
 * of opacity 0.5; the state alpha multiplies the colour alpha only once. */
static int background_alpha_case(const char *name, void *space, void *layer,
                                 void *superlayer, double opacity,
                                 double parent_opacity, const double *color,
                                 int want)
{
    unsigned char bytes[16 * 16 * 4];
    memset(bytes, 0, sizeof(bytes));
    void *ctx = CGBitmapContextCreate(bytes, 16, 16, 8, 16 * 4, space,
                                      2 | (2 << 12)); /* BGRA, alpha last */
    if (!ctx)
        return 0;

    begin_without_actions();
    set_rect(layer, "setFrame:", (R){0, 0, 16, 16});
    M(layer, S("setBackgroundColor:"), CGColorCreate(space, color));
    set_double(layer, "setOpacity:", opacity);
    if (superlayer) {
        set_rect(superlayer, "setFrame:", (R){0, 0, 16, 16});
        set_double(superlayer, "setOpacity:", parent_opacity);
        M(superlayer, S("addSublayer:"), layer);
    }
    M(superlayer ? superlayer : layer, S("_renderInContext:flipped:alpha:"), ctx,
      0, 1.0);
    M(C("CATransaction"), S("commit"));

    int got = bytes[(8 * 16 + 8) * 4 + 3];
    printf("LAYER-DRAW-PROBE ALPHA %s %d want %d\n", name, got, want);
    fflush(stdout);
    CGContextRelease(ctx);
    return abs(got - want) <= 2;
}

static int check_layer_background_alpha(void *space)
{
    const double half_red[4] = {1.0, 0.0, 0.0, 0.5};
    const double red[4] = {1.0, 0.0, 0.0, 1.0};
    int ok = 1;

    ok &= background_alpha_case("half-background-opacity-1", space, new_layer(), 0,
                                1.0, 1.0, half_red, 128);
    ok &= background_alpha_case("half-background-opacity-half", space, new_layer(), 0,
                                0.5, 1.0, half_red, 64);
    ok &= background_alpha_case("opaque-background-opacity-half", space, new_layer(), 0,
                                0.5, 1.0, red, 128);
    ok &= background_alpha_case("half-background-under-half-parent", space,
                                new_layer(), new_layer(), 1.0, 0.5, half_red, 64);
    return ok;
}
/* END_LAYER_BACKGROUND_ALPHA_PROBE */

int main(void)
{
    void *(*msg_window)(void *, void *, R, unsigned long, unsigned long, char) = (void *)objc_msgSend;
    void *(*msg_double)(void *, void *, double) = (void *)objc_msgSend;
    void *(*msg_event)(void *, void *, unsigned long, void *, void *, char) = (void *)objc_msgSend;
    const char *e = getenv("LAYER_DRAW_SECS");
    int i, secs = e ? atoi(e) : 15;
    void *pool = new_pool();
    void *app = M(C("NSApplication"), S("sharedApplication"));
    void *mode = M(C("NSString"), S("stringWithUTF8String:"), "kCFRunLoopDefaultMode");
    R frame = {100, 100, 400, 300}, bounds = {0, 0, 400, 300}, box = {250, 50, 100, 80};
    R surface_box = {250, 150, 100, 80}, picture_box = {40, 40, 120, 100};
    void *space = CGColorSpaceCreateDeviceRGB();
    const double red[4] = {1.0, 0.0, 0.0, 1.0};

    load_surface_functions();
    int names = check_names(), detach = check_detach(), groups = check_groups(), usecount = check_usecount();
    int walk = check_walk(space);
    int alpha = check_layer_background_alpha(space), viewalpha = check_view_alpha();
    if (names && detach && groups && usecount && walk && alpha && viewalpha)
        printf("LAYER-DRAW-PROBE CHECKS ok\n");
    else
        printf("LAYER-DRAW-PROBE CHECKS failed=%s%s%s%s%s%s%s\n", names ? "" : "names,", detach ? "" : "detach,",
               groups ? "" : "groups,", usecount ? "" : "usecount,", walk ? "" : "walk,",
               alpha ? "" : "alpha,", viewalpha ? "" : "viewalpha,");
    fflush(stdout);

    void *first = solid_image(space, 0x20, 0x40, 0xc0);
    void *second = solid_image(space, 0x20, 0xc0, 0x40);
    void *win = msg_window(M(C("NSWindow"), S("alloc")), S("initWithContentRect:styleMask:backing:defer:"), frame,
                           15UL, 2UL, 0);
    void *root = new_view(bounds);
    void *host = new_view(bounds);
    void *layer = M(C("CALayer"), S("layer"));
    void *square = M(C("CALayer"), S("layer"));
    void *framed = M(C("CALayer"), S("layer"));
    void *flipped = M(C("CALayer"), S("layer"));
    void *picture = M(C("CALayer"), S("layer"));
    void *surface = solid_surface(0xc0, 0xc0, 0x20);
    R mark_box = {180, 20, 40, 40}, drawer_box = {180, 70, 8, 8};
    R early_box = {230, 20, 8, 8}, late_box = {230, 40, 8, 8};
    const double brown[4] = {0x80 / 255.0, 0x40 / 255.0, 0.0, 1.0};
    const double purple[4] = {0x60 / 255.0, 0.0, 0xa0 / 255.0, 1.0};
    void *drawer = M(C("CALayer"), S("layer"));
    int before_remark = 0;

    register_probe_classes();
    early_view = new_probe_view(early_box);
    late_view = new_probe_view(late_box);
    mark_layer = M(C("CALayer"), S("layer"));
    mark_after = CGColorCreate(space, purple);
    M(host, S("setLayer:"), layer);
    M(host, S("setWantsLayer:"), 1);
    M(host, S("setAutoresizingMask:"), 18UL); /* width and height */
    M(root, S("addSubview:"), host);
    M(root, S("addSubview:"), early_view);
    M(root, S("addSubview:"), late_view);
    M(root, S("setWantsLayer:"), 1);
    M(win, S("setContentView:"), root);

    M(layer, S("setContents:"), first);
    set_rect(square, "setFrame:", box);
    M(square, S("setBackgroundColor:"), CGColorCreate(space, red));
    M(layer, S("addSublayer:"), square);
    set_rect(framed, "setFrame:", surface_box);
    if (surface) M(framed, S("setContents:"), surface);
    M(layer, S("addSublayer:"), framed);
    set_rect(flipped, "setFrame:", bounds);
    M(flipped, S("setGeometryFlipped:"), 1);
    set_rect(picture, "setFrame:", picture_box);
    set_double(picture, "setContentsScale:", 2.0);
    M(picture, S("setContentsGravity:"), kCAGravityTopLeft);
    M(picture, S("setContents:"), two_colour_image(space));
    M(flipped, S("addSublayer:"), picture);
    M(layer, S("addSublayer:"), flipped);
    set_rect(mark_layer, "setFrame:", mark_box);
    M(mark_layer, S("setBackgroundColor:"), CGColorCreate(space, brown));
    M(layer, S("addSublayer:"), mark_layer);
    set_rect(drawer, "setFrame:", drawer_box);
    M(drawer, S("setDelegate:"), M(M(C("LayerDrawProbeDelegate"), S("alloc")), S("init")));
    M(layer, S("addSublayer:"), drawer);
    printf("LAYER-DRAW-PROBE SURFACE %p\n", surface);

    M(win, S("makeKeyAndOrderFront:"), 0);
    M(win, S("display"));
    printf("LAYER-DRAW-PROBE READY win=%p\n", win);
    fflush(stdout);
    for (i = 0; keep_running(i, secs); i++) {
        void *ev = msg_event(app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL,
                             msg_double(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.2), mode, 1);
        if (ev) M(app, S("sendEvent:"), ev);
        if (i == 5) {
            begin_without_actions();
            M(layer, S("setContents:"), second);
            M(C("CATransaction"), S("commit"));
            printf("LAYER-DRAW-PROBE CHANGED\n");
            fflush(stdout);
        }
        if (i == 10 && surface) {
            begin_without_actions();
            fill_surface(surface, 0xff, 0x80, 0x00);
            M(framed, S("setContentsChanged"));
            M(C("CATransaction"), S("commit"));
            printf("LAYER-DRAW-PROBE REFILLED\n");
            fflush(stdout);
        }
        if (i == 15) {
            begin_without_actions();
            ((void (*)(void *, void *, T3))objc_msgSend)(square, S("setTransform:"),
                                                         CATransform3DMakeTranslation(-200, 0, 0));
            M(C("CATransaction"), S("commit"));
            printf("LAYER-DRAW-PROBE MOVED\n");
            fflush(stdout);
        }
        if (i == 20) {
            before_remark = early_draws;
            remark_armed = 1;
            M(late_view, S("setNeedsDisplay:"), 1);
        }
        if (i == 25) {
            printf("LAYER-DRAW-PROBE REMARK %s\n",
                   remark_armed ? "undrawn" : early_draws > before_remark ? "ok" : "lost");
            fflush(stdout);
        }
        /* last: any later display would composite the new colour whether or not the change was heard */
        if (i == 30) {
            mark_armed = 1;
            M(drawer, S("setNeedsDisplay"));
        }
    }
    printf("LAYER-DRAW-PROBE DONE\n");
    fflush(stdout);
    drain(pool);
    return 0;
}
