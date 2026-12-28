/* event-queue-keeps-probe: a request for events of one mask takes the event of that mask and leaves the others in the
 * queue, in their order; the wait for an event that is not there sleeps and ends at its deadline.
 * After every request the whole queue is read out and compared as a list of event types. Needs a compositor (NSApp).
 * PROBE-TRUNK: the events in front of the asked one are deleted, and a window asked with a due deadline never returns
 * Prints "KEEPS <case> ok|FAIL" and then "PROBE-OK event-queue-keeps: N cases" / "PROBE-FAIL event-queue-keeps: N of
 * M cases"; exit 0 / 1. Watchdog: alarm(45). */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <dlfcn.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>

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
static double (*cf_now)(void);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id app, window, default_mode, tracking_mode;
static int failed, total;
static volatile int timer_fired;

static void alarm_h(int s) { (void)s; printf("PROBE-FAIL event-queue-keeps: alarm\n"); fflush(stdout); _exit(1); }
static void die(const char *what) { const char *w = dlerror(); printf("PROBE-FAIL event-queue-keeps: %s: %s\n", what, w ? w : ""); fflush(stdout); exit(1); }
static void *need(void *lib, const char *name) { void *s = dlsym(lib, name); if (!s) die(name); return s; }

static void check(const char *name, int ok) {
    total++;
    printf("KEEPS %s %s\n", name, ok ? "ok" : "FAIL");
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

static id after(double seconds) {
    return SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), seconds);
}

static id next(id from, unsigned long mask, id until, id mode, signed char dequeue) {
    return SEND(id, unsigned long, id, id, signed char)(
        from, S("nextEventMatchingMask:untilDate:inMode:dequeue:"), mask, until, mode, dequeue);
}

static unsigned long type_of(id event) { return event ? SEND(unsigned long)(event, S("type")) : 0; }

/* The queue read to its end: a letter for each event of the types used here, in order. */
static const char *drain(void) {
    static char seen[32];
    int n = 0;
    void *pool = pool_push();
    id event;
    while ((event = next(app, ~0UL, after(0.0), default_mode, 1))) {
        unsigned long type = type_of(event);
        char letter = type == LEFT_UP ? 'u' : type == APP_DEFINED ? 'a' : 0;
        if (letter && n < (int)sizeof(seen) - 1) seen[n++] = letter;
    }
    seen[n] = 0;
    pool_pop(pool);
    return seen;
}

/* What the request gave, and what it left in the queue. */
static void expect(const char *name, unsigned long got_type, unsigned long want_type, const char *want_left) {
    const char *left = drain();
    int ok = got_type == want_type && !strcmp(left, want_left);
    if (!ok)
        printf("KEEPS %s: got type %lu, expected %lu; the queue holds \"%s\", expected \"%s\"\n", name, got_type,
               want_type, left, want_left);
    check(name, ok);
}

static double cpu_seconds(void) {
    struct rusage use;
    getrusage(RUSAGE_SELF, &use);
    return use.ru_utime.tv_sec + use.ru_stime.tv_sec + (use.ru_utime.tv_usec + use.ru_stime.tv_usec) / 1e6;
}

static void post_release(void *timer, void *info) {
    (void)timer; (void)info;
    timer_fired = 1;
    post(make_event(LEFT_UP, 3.0));
}

static void note_timer(void *timer, void *info) {
    (void)timer; (void)info;
    timer_fired = 1;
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
    cf_now = need(cf, "CFAbsoluteTimeGetCurrent");
    void *(*timer_create)(void *, double, double, unsigned long, long, void (*)(void *, void *), void *) =
        need(cf, "CFRunLoopTimerCreate");
    void (*timer_add)(void *, void *, void *) = need(cf, "CFRunLoopAddTimer");
    void (*timer_stop)(void *) = need(cf, "CFRunLoopTimerInvalidate");
    void *(*current_loop)(void) = need(cf, "CFRunLoopGetCurrent");
    default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
    tracking_mode = *(id *)need(appkit, "NSEventTrackingRunLoopMode");

    pool_push();
    app = SEND(id)(C("NSApplication"), S("sharedApplication"));
    SEND(void, long)(app, S("setActivationPolicy:"), 0);
    SEND(void)(app, S("finishLaunching"));
    window = SEND(id)(SEND(id)(C("NSWindow"), S("alloc")), S("init"));

    drain();

    post(make_event(APP_DEFINED, 1.0));
    post(make_event(LEFT_UP, 2.0));
    post(make_event(APP_DEFINED, 3.0));
    unsigned long type = type_of(next(app, MASK(LEFT_UP), after(0.0), tracking_mode, 1));
    expect("mask-keeps-others", type, LEFT_UP, "aa");

    post(make_event(APP_DEFINED, 1.0));
    post(make_event(LEFT_UP, 2.0));
    post(make_event(APP_DEFINED, 3.0));
    type = type_of(next(app, MASK(LEFT_UP), after(0.0), tracking_mode, 0));
    expect("peek-keeps-all", type, LEFT_UP, "aua");

    post(make_event(APP_DEFINED, 1.0));
    post(make_event(APP_DEFINED, 2.0));
    type = type_of(next(app, MASK(LEFT_UP), after(0.0), tracking_mode, 1));
    expect("no-match-keeps-all", type, 0, "aa");

    /* An event of another type lies in the queue: the wait lasts its half a second and spends no processor time. */
    post(make_event(APP_DEFINED, 1.0));
    double cpu = cpu_seconds(), start = cf_now();
    type = type_of(next(app, MASK(LEFT_UP), after(0.5), tracking_mode, 1));
    double waited = cf_now() - start;
    cpu = cpu_seconds() - cpu;
    printf("KEEPS wait-sleeps: waited %.3f s, processor %.3f s\n", waited, cpu);
    int slept = waited >= 0.45 && cpu < 0.1;
    expect("wait-sleeps", slept ? type : ~0UL, 0, "a");

    /* The same wait is ended by the event it asks for, long before its deadline. */
    post(make_event(APP_DEFINED, 1.0));
    timer_fired = 0;
    void *timer = timer_create(0, cf_now() + 0.1, 0.0, 0, 0, post_release, 0);
    timer_add(current_loop(), timer, tracking_mode);
    start = cf_now();
    type = type_of(next(app, MASK(LEFT_UP), after(5.0), tracking_mode, 1));
    waited = cf_now() - start;
    timer_stop(timer);
    printf("KEEPS later-post-wakes: waited %.3f s, timer fired %d\n", waited, timer_fired);
    expect("later-post-wakes", waited < 2.0 ? type : ~0UL, LEFT_UP, "a");

    /* A caller that polls while the asked event is ready does not starve the timers of the mode. */
    post(make_event(LEFT_UP, 1.0));
    timer_fired = 0;
    timer = timer_create(0, cf_now() + 0.05, 0.0, 0, 0, note_timer, 0);
    timer_add(current_loop(), timer, tracking_mode);
    for (int i = 0; i < 50 && !timer_fired; i++) {
        void *pool = pool_push();
        type = type_of(next(app, MASK(LEFT_UP), after(0.0), tracking_mode, 0));
        pool_pop(pool);
        usleep(10000);
    }
    timer_stop(timer);
    expect("ready-event-keeps-timers", timer_fired ? type : ~0UL, LEFT_UP, "u");

    /* The last one: without an end at the deadline this call never returns, and the watchdog reports it. */
    printf("KEEPS window-deadline: asking\n");
    fflush(stdout);
    type = type_of(next(window, MASK(LEFT_UP), after(0.0), tracking_mode, 1));
    expect("window-deadline", type, 0, "");

    if (failed) {
        printf("PROBE-FAIL event-queue-keeps: %d of %d cases\n", failed, total);
        return 1;
    }
    printf("PROBE-OK event-queue-keeps: %d cases\n", total);
    fflush(stdout);
    return 0;
}
