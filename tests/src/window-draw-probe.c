/* window-draw-probe: an NSWindow with a solid red background on the Wayland backend, no Chrome.
 * Orders the window front and runs the event loop until the host has taken its snapshot (DRAW_PROBE_TAKEN), without a
 * host for WINDOW_DRAW_SECS (default 15) seconds.
 * Prints WINDOW-DRAW-PROBE READY once it is ordered front and WINDOW-DRAW-PROBE DONE at the end. */
#include <stdio.h>
#include <stdlib.h>
typedef struct { double x, y, w, h; } R;
extern void *objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);
extern int access(const char *, int);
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
    M(win, S("makeKeyAndOrderFront:"), 0);
    printf("WINDOW-DRAW-PROBE READY win=%p\n", win);
    fflush(stdout);
    for (i = 0; keep_running(i, secs); i++) {
        void *ev = nxt(app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.2), mode, 1);
        if (ev) M(app, S("sendEvent:"), ev);
        M(win, S("display"));
    }
    printf("WINDOW-DRAW-PROBE DONE\n");
    fflush(stdout);
    return 0;
}
