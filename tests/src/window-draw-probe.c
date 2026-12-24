/* window-draw-probe: an NSWindow with a solid red background on the Wayland backend, no Chrome.
 * Orders the window front and runs the event loop until the host has taken its snapshot (DRAW_PROBE_TAKEN), without a
 * host for WINDOW_DRAW_SECS (default 15) seconds.
 * During the first seconds it also goes through the life of a window:
 *   miniaturized  a window asked to miniaturize that stays on screen still draws;
 *   menu-pointer  a second window closed with the pointer over it leaves no pointer to it in the input code;
 * and last it orders the window out and front again and draws nothing after that: the window has to come back with its
 * last frame by itself, which the runner sees in the compositor's tree and in the snapshot.
 * Prints WINDOW-DRAW-PROBE READY once it is ordered front, then WINDOW-DRAW-PROBE CHECKS ok or
 * ... CHECKS failed=<names>, and WINDOW-DRAW-PROBE DONE at the end. */
#include <stdio.h>
#include <stdlib.h>
typedef struct { double x, y, w, h; } R;
extern void *objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);
extern int access(const char *, int);
extern void *objc_allocateClassPair(void *, const char *, unsigned long);
extern void objc_registerClassPair(void *);
extern int class_addMethod(void *, void *, void *, const char *);
extern void *object_getInstanceVariable(void *, const char *, void **);
#define S(x) sel_registerName(x)
#define M(...) objc_msgSend(__VA_ARGS__)
#define C(x) objc_getClass(x)
/* the window is up until the host has taken its snapshot, which it reports by creating the file named in
 * DRAW_PROBE_TAKEN; without a host to wait for the probe goes on for secs */
static int keep_running(int turn, int secs)
{
    const char *taken = getenv("DRAW_PROBE_TAKEN");
    return taken ? access(taken, 0) != 0 : turn < secs * 5;
}

static int drawn;

static void marker_draw(void *self, void *cmd, R dirty)
{
    (void)self, (void)cmd, (void)dirty;
    drawn++;
}

/* A view that draws nothing and counts how often it is asked to. */
static void *add_marker(void *win)
{
    R bounds = {0, 0, 1, 1};
    void *cls = objc_allocateClassPair(C("NSView"), "WindowDrawMarker", 0);
    class_addMethod(cls, S("drawRect:"), (void *)marker_draw, "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
    objc_registerClassPair(cls);
    void *view = ((void *(*)(void *, void *, R))objc_msgSend)(M(cls, S("alloc")), S("initWithFrame:"), bounds);
    M(M(win, S("contentView")), S("addSubview:"), view);
    return view;
}

static int check_miniaturized(void *win, void *marker)
{
    M(marker, S("setNeedsDisplay:"), 1);
    M(win, S("displayIfNeeded"));
    int shown = drawn;
    M(win, S("miniaturize:"), 0);
    M(marker, S("setNeedsDisplay:"), 1);
    M(win, S("displayIfNeeded"));
    int miniaturized = drawn;
    M(win, S("deminiaturize:"), 0);
    if (shown > 0 && miniaturized > shown)
        return 1;
    printf("WINDOW-DRAW-PROBE miniaturized: drawn %d then %d\n", shown, miniaturized);
    return 0;
}

/* The pointer enters the menu as the compositor would report it; the menu is then closed and its backend window torn
 * down, which is what releasing the NSWindow does. The pointers are compared, never followed. */
static int check_menu_pointer(void *menu)
{
    void *display = M(C("NSDisplay"), S("currentDisplay"));
    void *platform = M(menu, S("platformWindow"));
    void *input = 0, *target = 0, *moved = 0;

    object_getInstanceVariable(display, "_input", &input);
    void *surface = M(platform, S("surface"));
    if (!input || !surface) {
        printf("WINDOW-DRAW-PROBE menu-pointer: input %p surface %p\n", input, surface);
        M(menu, S("close"));
        return 0;
    }
    ((void (*)(void *, void *, void *, double, double))objc_msgSend)(
        input, S("waylandPointerEnter:surfaceX:surfaceY:"), surface, 5.0, 5.0);
    object_getInstanceVariable(input, "_currentPointerTarget", &target);
    int over = target == platform;

    M(menu, S("close"));
    M(platform, S("invalidate"));
    object_getInstanceVariable(input, "_currentPointerTarget", &target);
    object_getInstanceVariable(input, "_lastMotionTarget", &moved);
    if (over && !target && !moved)
        return 1;
    printf("WINDOW-DRAW-PROBE menu-pointer: entered %d, after close target %p last motion %p (window %p)\n", over,
           target, moved, platform);
    return 0;
}

int main(void)
{
    void *(*mc)(void *, void *, double, double, double, double) = (void *)objc_msgSend;
    void *(*mw)(void *, void *, R, unsigned long, unsigned long, char) = (void *)objc_msgSend;
    void *(*until)(void *, void *, double) = (void *)objc_msgSend;
    void *(*nxt)(void *, void *, unsigned long, void *, void *, char) = (void *)objc_msgSend;
    const char *e = getenv("WINDOW_DRAW_SECS");
    int i, secs = e ? atoi(e) : 15;
    void *pool = M(M(C("NSAutoreleasePool"), S("alloc")), S("init"));
    void *app = M(C("NSApplication"), S("sharedApplication"));
    R r = {100, 100, 400, 300};
    void *win = mw(M(C("NSWindow"), S("alloc")), S("initWithContentRect:styleMask:backing:defer:"), r, 15UL, 2UL, 0);
    void *mode = M(C("NSString"), S("stringWithUTF8String:"), "kCFRunLoopDefaultMode");
    M(win, S("setBackgroundColor:"), mc(C("NSColor"), S("colorWithCalibratedRed:green:blue:alpha:"), 1.0, 0.0, 0.0, 1.0));
    if (getenv("WINDOW_DRAW_ALERT")) {
        /* the Chrome profile-error path: a modal NSAlert, blocks until dismissed (the run is cut by the harness) */
        void *al = M(M(C("NSAlert"), S("alloc")), S("init"));
        M(al, S("setMessageText:"), M(C("NSString"), S("stringWithUTF8String:"), "window-draw alert"));
        M(al, S("addButtonWithTitle:"), M(C("NSString"), S("stringWithUTF8String:"), "OK"));
        printf("WINDOW-DRAW-PROBE READY alert\n");
        fflush(stdout);
        M(al, S("runModal"));
    }
    void *marker = add_marker(win), *menu = 0;
    R menu_frame = {600, 100, 100, 80};
    int miniaturized_ok = 0, menu_ok = 0;
    M(win, S("makeKeyAndOrderFront:"), 0);
    printf("WINDOW-DRAW-PROBE READY win=%p\n", win);
    fflush(stdout);
    for (i = 0; keep_running(i, secs); i++) {
        void *ev = nxt(app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.2), mode, 1);
        if (ev) M(app, S("sendEvent:"), ev);
        if (i == 3)
            miniaturized_ok = check_miniaturized(win, marker);
        if (i == 6) {
            menu = mw(M(C("NSWindow"), S("alloc")), S("initWithContentRect:styleMask:backing:defer:"), menu_frame, 0UL,
                      2UL, 0);
            M(menu, S("orderFront:"), 0);
        }
        if (i == 10)
            menu_ok = check_menu_pointer(menu);
        if (i == 13)
            M(win, S("orderOut:"), 0);
        if (i == 18) {
            M(win, S("makeKeyAndOrderFront:"), 0);
            printf("WINDOW-DRAW-PROBE CHECKS %s%s%s\n", miniaturized_ok && menu_ok ? "ok" : "failed=",
                   miniaturized_ok ? "" : "miniaturized,", menu_ok ? "" : "menu-pointer,");
            fflush(stdout);
        }
        /* nothing is drawn from the moment the window goes away */
        if (i < 13)
            M(win, S("display"));
    }
    printf("WINDOW-DRAW-PROBE DONE\n");
    fflush(stdout);
    return 0;
}
