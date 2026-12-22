/* layer-draw-probe: layer contents on the Wayland backend, no Chrome.
 * The view tree is the one a browser builds for software output: a layer backed content view holding a view
 * with a hosted layer. The hosted layer gets contents (a solid #2040c0 CGImage), a sublayer with a
 * #ff0000 background and a sublayer whose contents is an IOSurface filled with #c0c020; one second later only
 * the contents are replaced (#20c040), with no -display call, so the second colour is on screen only if a
 * layer change by itself repaints the window.
 * Runs the event loop for LAYER_DRAW_SECS (default 15) seconds.
 * Prints LAYER-DRAW-PROBE SURFACE, READY, CHANGED and DONE. */
#include <stdio.h>
#include <stdlib.h>
typedef struct { double x, y, w, h; } R;
extern void *objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);
extern void *CGColorSpaceCreateDeviceRGB(void);
extern void *CGColorCreate(void *, const double *);
extern void *CGBitmapContextCreate(void *, unsigned long, unsigned long, unsigned long, unsigned long, void *,
                                   unsigned int);
extern void CGContextSetRGBFillColor(void *, double, double, double, double);
extern void CGContextFillRect(void *, R);
extern void *CGBitmapContextCreateImage(void *);
extern void *dlopen(const char *, int);
extern void *dlsym(void *, const char *);
#define S(x) sel_registerName(x)
#define M(...) objc_msgSend(__VA_ARGS__)
#define C(x) objc_getClass(x)

/* premultiplied BGRA: kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little */
static void *solid_image(void *space, int red, int green, int blue)
{
    void *bitmap = CGBitmapContextCreate(0, 400, 300, 8, 400 * 4, space, 2 | (2 << 12));
    R all = {0, 0, 400, 300};
    CGContextSetRGBFillColor(bitmap, red / 255.0, green / 255.0, blue / 255.0, 1.0);
    CGContextFillRect(bitmap, all);
    return CGBitmapContextCreateImage(bitmap);
}

/* A 100x80 IOSurface of one colour. The functions are taken from the framework's own handle, so that the probe
 * builds and runs on a tree that has no working IOSurface; it returns 0 there. */
static void *solid_surface(int red, int green, int blue)
{
    void *h = dlopen("/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface", 1 /* RTLD_LAZY */);
    if (!h) return 0;
    void *(*create)(void *) = (void *)dlsym(h, "IOSurfaceCreate");
    int (*lock)(void *, unsigned int, unsigned int *) = (void *)dlsym(h, "IOSurfaceLock");
    int (*unlock)(void *, unsigned int, unsigned int *) = (void *)dlsym(h, "IOSurfaceUnlock");
    unsigned char *(*base)(void *) = (void *)dlsym(h, "IOSurfaceGetBaseAddress");
    unsigned long (*row_bytes)(void *) = (void *)dlsym(h, "IOSurfaceGetBytesPerRow");
    void **width_key = dlsym(h, "kIOSurfaceWidth"), **height_key = dlsym(h, "kIOSurfaceHeight");
    void **format_key = dlsym(h, "kIOSurfacePixelFormat");
    if (!create || !lock || !unlock || !base || !row_bytes || !width_key || !height_key || !format_key) return 0;

    void *properties = M(C("NSMutableDictionary"), S("dictionary"));
    M(properties, S("setObject:forKey:"), M(C("NSNumber"), S("numberWithInt:"), 100), *width_key);
    M(properties, S("setObject:forKey:"), M(C("NSNumber"), S("numberWithInt:"), 80), *height_key);
    M(properties, S("setObject:forKey:"), M(C("NSNumber"), S("numberWithInt:"), (int)'BGRA'), *format_key);

    void *surface = create(properties);
    if (!surface || lock(surface, 0, 0) != 0) return 0;
    unsigned char *pixels = base(surface);
    int x, y;
    for (y = 0; pixels && y < 80; y++) {
        unsigned char *p = pixels + y * row_bytes(surface);
        for (x = 0; x < 100; x++, p += 4) {
            p[0] = blue;
            p[1] = green;
            p[2] = red;
            p[3] = 0xff;
        }
    }
    unlock(surface, 0, 0);
    return pixels ? surface : 0;
}

int main(void)
{
    void *(*msg_rect)(void *, void *, R) = (void *)objc_msgSend;
    void *(*msg_window)(void *, void *, R, unsigned long, unsigned long, char) = (void *)objc_msgSend;
    void *(*msg_double)(void *, void *, double) = (void *)objc_msgSend;
    void *(*msg_event)(void *, void *, unsigned long, void *, void *, char) = (void *)objc_msgSend;
    const char *e = getenv("LAYER_DRAW_SECS");
    int i, secs = e ? atoi(e) : 15;
    void *pool = M(M(C("NSAutoreleasePool"), S("alloc")), S("init"));
    void *app = M(C("NSApplication"), S("sharedApplication"));
    void *mode = M(C("NSString"), S("stringWithUTF8String:"), "kCFRunLoopDefaultMode");
    R frame = {100, 100, 400, 300}, bounds = {0, 0, 400, 300}, box = {50, 50, 100, 80};
    R surface_box = {250, 150, 100, 80};
    void *space = CGColorSpaceCreateDeviceRGB();
    const double red[4] = {1.0, 0.0, 0.0, 1.0};
    void *first = solid_image(space, 0x20, 0x40, 0xc0);
    void *second = solid_image(space, 0x20, 0xc0, 0x40);
    void *win = msg_window(M(C("NSWindow"), S("alloc")), S("initWithContentRect:styleMask:backing:defer:"), frame,
                           15UL, 2UL, 0);
    void *root = msg_rect(M(C("NSView"), S("alloc")), S("initWithFrame:"), bounds);
    void *host = msg_rect(M(C("NSView"), S("alloc")), S("initWithFrame:"), bounds);
    void *layer = M(C("CALayer"), S("layer"));
    void *square = M(C("CALayer"), S("layer"));
    void *framed = M(C("CALayer"), S("layer"));
    void *surface = solid_surface(0xc0, 0xc0, 0x20);

    M(host, S("setLayer:"), layer);
    M(host, S("setWantsLayer:"), 1);
    M(host, S("setAutoresizingMask:"), 18UL); /* width and height */
    M(root, S("addSubview:"), host);
    M(root, S("setWantsLayer:"), 1);
    M(win, S("setContentView:"), root);

    M(layer, S("setContents:"), first);
    msg_rect(square, S("setFrame:"), box);
    M(square, S("setBackgroundColor:"), CGColorCreate(space, red));
    M(layer, S("addSublayer:"), square);
    msg_rect(framed, S("setFrame:"), surface_box);
    if (surface) M(framed, S("setContents:"), surface);
    M(layer, S("addSublayer:"), framed);
    printf("LAYER-DRAW-PROBE SURFACE %p\n", surface);

    M(win, S("makeKeyAndOrderFront:"), 0);
    M(win, S("display"));
    printf("LAYER-DRAW-PROBE READY win=%p\n", win);
    fflush(stdout);
    for (i = 0; i < secs * 5; i++) {
        void *ev = msg_event(app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL,
                             msg_double(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.2), mode, 1);
        if (ev) M(app, S("sendEvent:"), ev);
        if (i == 5) {
            M(layer, S("setContents:"), second);
            printf("LAYER-DRAW-PROBE CHANGED\n");
            fflush(stdout);
        }
    }
    printf("LAYER-DRAW-PROBE DONE\n");
    fflush(stdout);
    return 0;
}
