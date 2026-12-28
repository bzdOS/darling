/* event-discard-probe: -[NSApp/NSWindow discardEventsMatchingMask:beforeEvent:] drops only the events of the asked
 * mask that came before the marker event, and a periodic tick keeps the button release that waits in the queue.
 * After every call the whole queue is read out and compared as a list of event types. Needs a compositor (NSApp).
 * Prints "DISCARD <case> ok|FAIL" and then "PROBE-OK event-discard: N cases" / "PROBE-FAIL event-discard: N of M
 * cases"; exit 0 / 1. Watchdog: alarm(45). */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <dlfcn.h>
#include <string.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;

enum { LEFT_UP = 2, APP_DEFINED = 15, PERIODIC = 16 };
#define MASK(type) (1UL << (type))

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static void *(*cf_run_loop_run_in_mode)(void *, double, signed char);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, window, default_mode, tracking_mode;
static int failed, total;

static void alarm_h(int s) { (void)s; printf("PROBE-FAIL event-discard: alarm\n"); fflush(stdout); _exit(1); }
static void die(const char *what) { const char *w = dlerror(); printf("PROBE-FAIL event-discard: %s: %s\n", what, w ? w : ""); fflush(stdout); exit(1); }
static void *need(void *lib, const char *name) { void *s = dlsym(lib, name); if (!s) die(name); return s; }

static void check(const char *name, int ok) {
    total++;
    printf("DISCARD %s %s\n", name, ok ? "ok" : "FAIL");
    fflush(stdout);
    if (!ok) failed++;
}

/* +[NSEvent otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:data1:data2:] */
static id make_event(unsigned long type, double when) {
    Point zero = {0.0, 0.0};
    return SEND(id, unsigned long, Point, unsigned long, double, long, id, unsigned long, long, long)(
        C("NSEvent"), S("otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:data1:data2:"),
        type, zero, 0ULL, when, 0L, (id)0, 0ULL, 0L, 0L);
}

static void post(id event) {
    void *pool = pool_push();
    SEND(void, id, signed char)(app, S("postEvent:atStart:"), event, 0);
    pool_pop(pool);
}

static void discard_app(unsigned long mask, id before) {
    void *pool = pool_push();
    SEND(void, unsigned long, id)(app, S("discardEventsMatchingMask:beforeEvent:"), mask, before);
    pool_pop(pool);
}

static void discard_window(unsigned long mask, id before) {
    void *pool = pool_push();
    SEND(void, unsigned long, id)(window, S("discardEventsMatchingMask:beforeEvent:"), mask, before);
    pool_pop(pool);
}

/* The queue read to its end: a letter for each event of the types used here, in order. */
static const char *drain(void) {
    static char seen[32];
    int n = 0;
    void *pool = pool_push();
    for (;;) {
        id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.0);
        id ev = SEND(id, unsigned long, id, id, signed char)(
            app, S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, default_mode, 1);
        if (!ev) break;
        unsigned long type = SEND(unsigned long)(ev, S("type"));
        char letter = type == LEFT_UP ? 'u' : type == APP_DEFINED ? 'a' : type == PERIODIC ? 'p' : 0;
        if (letter && n < (int)sizeof(seen) - 1) seen[n++] = letter;
    }
    seen[n] = 0;
    pool_pop(pool);
    return seen;
}

static void expect(const char *name, const char *want) {
    const char *got = drain();
    if (strcmp(got, want)) printf("DISCARD %s: the queue holds \"%s\", expected \"%s\"\n", name, got, want);
    check(name, !strcmp(got, want));
}

int main(void) {
    signal(SIGALRM, alarm_h);
    alarm(45);

    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
    void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
    void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
    void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
    if (!objc || !cf || !foundation || !appkit) die("cannot load the frameworks");

    msg = need(objc, "objc_msgSend");
    getClass = need(objc, "objc_getClass");
    selector = need(objc, "sel_registerName");
    pool_push = need(objc, "objc_autoreleasePoolPush");
    pool_pop = need(objc, "objc_autoreleasePoolPop");
    cf_run_loop_run_in_mode = need(cf, "CFRunLoopRunInMode");
    default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
    tracking_mode = *(id *)need(appkit, "NSEventTrackingRunLoopMode");

    pool_push();
    app = SEND(id)(C("NSApplication"), S("sharedApplication"));
    SEND(void, long)(app, S("setActivationPolicy:"), 0);
    SEND(void)(app, S("finishLaunching"));
    window = SEND(id)(SEND(id)(C("NSWindow"), S("alloc")), S("init"));

    drain();

    /* A release waits before the marker; its type is not asked for. */
    id marker = make_event(APP_DEFINED, 2.0);
    post(make_event(LEFT_UP, 1.0));
    post(marker);
    discard_app(MASK(APP_DEFINED), marker);
    expect("keeps-other-types", "ua");

    /* The asked type goes, the marker of another type stays. */
    marker = make_event(LEFT_UP, 2.0);
    post(make_event(APP_DEFINED, 1.0));
    post(marker);
    discard_app(MASK(APP_DEFINED), marker);
    expect("drops-asked-types", "u");

    marker = make_event(LEFT_UP, 1.0);
    post(marker);
    post(make_event(APP_DEFINED, 2.0));
    discard_app(MASK(APP_DEFINED), marker);
    expect("keeps-later", "ua");

    post(make_event(APP_DEFINED, 1.0));
    post(make_event(LEFT_UP, 2.0));
    post(make_event(APP_DEFINED, 3.0));
    discard_app(MASK(APP_DEFINED), 0);
    expect("nil-drops-all", "u");

    /* The marker has been taken off the queue already: its time decides. */
    post(make_event(LEFT_UP, 1.0));
    post(make_event(APP_DEFINED, 1.0));
    post(make_event(APP_DEFINED, 3.0));
    discard_app(MASK(APP_DEFINED), make_event(LEFT_UP, 2.0));
    expect("marker-off-the-queue", "ua");

    marker = make_event(LEFT_UP, 2.0);
    post(make_event(APP_DEFINED, 1.0));
    post(marker);
    discard_window(MASK(APP_DEFINED), marker);
    expect("window-forwards", "u");

    /* Periodic ticks come while the release waits. One tick is left in the queue to show that the timer did fire. */
    SEND(void, double, double)(C("NSEvent"), S("startPeriodicEventsAfterDelay:withPeriod:"), 0.0, 0.02);
    post(make_event(LEFT_UP, 1.0));
    for (int i = 0; i < 10; i++) {
        void *pool = pool_push();
        cf_run_loop_run_in_mode(tracking_mode, 0.05, 0);
        pool_pop(pool);
    }
    expect("periodic-keeps-release", "up");
    SEND(void)(C("NSEvent"), S("stopPeriodicEvents"));

    if (failed) {
        printf("PROBE-FAIL event-discard: %d of %d cases\n", failed, total);
        return 1;
    }
    printf("PROBE-OK event-discard: %d cases\n", total);
    fflush(stdout);
    return 0;
}
