/* wayland-event-wake-probe: AppKit's event wait sleeps until there is something to do and wakes at once, whether
 * the news comes from the run loop (CFRunLoopWakeUp, a posted event) or from the compositor.
 * Needs a Wayland compositor: WAYLAND_DISPLAY and XDG_RUNTIME_DIR. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "WAKE <case> ok|FAIL (measure)" and then "PROBE-OK wayland-event-wake: N cases" or
 * "PROBE-FAIL wayland-event-wake: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/time.h>

#define FW "/System/Library/Frameworks/"
#define ROUNDS 25

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

typedef struct {
	long version;
	void *info;
	const void *(*retain)(const void *);
	void (*release)(const void *);
	void *describe;
	void *equal;
	void *hash;
	void (*schedule)(void *, void *, const void *);
	void (*cancel)(void *, void *, const void *);
	void (*perform)(void *);
} SourceContext;

static void *(*main_loop)(void);
static void *(*source_create)(const void *, long, SourceContext *);
static void (*source_add)(void *, void *, const void *);
static void (*source_signal)(void *);
static void (*loop_wake_up)(void *);
static const void *common_modes;

static void *(*marshal)(void *, uint32_t, const void *, uint32_t, uint32_t, void *);
static uint32_t (*proxy_version)(void *);
static int (*add_listener)(void *, const void *, void *);
static int (*flush)(void *);
static const void *callback_interface;

static id display, default_mode;
static void *wl_connection, *source;
static volatile double sent_at, woken_at;
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL wayland-event-wake: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static double now(void)
{
	struct timeval tv;
	gettimeofday(&tv, 0);
	return tv.tv_sec + tv.tv_usec * 1e-6;
}

static void res(const char *name, int ok, double measure, const char *unit)
{
	printf("WAKE %s %s (%.2f %s)\n", name, ok ? "ok" : "FAIL", measure, unit);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* one call of the display's wait, as -[NSApplication nextEventMatchingMask:...] makes it */
static long wait_once(double seconds, id mode)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), seconds);
	id event = SEND(id, unsigned long, id, id, signed char)(display,
			S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, mode, 1);
	return event ? (long)SEND(unsigned long)(event, S("type")) : -1;
}

static void pump(double seconds)
{
	double end = now() + seconds;
	while (now() < end) {
		void *pool = pool_push();
		wait_once(end - now(), default_mode);
		pool_pop(pool);
	}
}

static int by_value(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return x < y ? -1 : x > y;
}

static double median(double *values, int count)
{
	qsort(values, count, sizeof(*values), by_value);
	return values[count / 2];
}

/* --- the run loop wakes the wait ------------------------------------------------------------------------ */

static void performed(void *info)
{
	(void)info;
	woken_at = now();
}

static void *signal_later(void *delay)
{
	usleep((useconds_t)(uintptr_t)delay);
	sent_at = now();
	source_signal(source);
	loop_wake_up(main_loop());
	return 0;
}

/* the delays step through every phase of a 20 ms sleep */
static uintptr_t delay_of(int round) { return 30000 + (round * 1700) % 20000; }

static void source_case(void)
{
	double latency[ROUNDS];
	for (int i = 0; i < ROUNDS; i++) {
		pthread_t thread;
		woken_at = 0;
		pthread_create(&thread, 0, signal_later, (void *)delay_of(i));
		double end = now() + 2;
		while (woken_at == 0 && now() < end) {
			void *pool = pool_push();
			wait_once(1, default_mode);
			pool_pop(pool);
		}
		pthread_join(thread, 0);
		latency[i] = woken_at ? (woken_at - sent_at) * 1000 : 2000;
	}
	double middle = median(latency, ROUNDS);
	res("run-loop-wake-up", middle < 5, middle, "ms median");
}

/* --- an event posted by another thread ------------------------------------------------------------------ */

static id posted;

static void *post_later(void *delay)
{
	usleep((useconds_t)(uintptr_t)delay);
	void *pool = pool_push();
	sent_at = now();
	SEND(void, id, signed char)(display, S("postEvent:atStart:"), posted, 0);
	pool_pop(pool);
	return 0;
}

static void post_case(void)
{
	double latency[ROUNDS];
	for (int i = 0; i < ROUNDS; i++) {
		Point zero = { 0, 0 };
		posted = SEND(id, unsigned long, Point, unsigned long, id)(SEND(id)(C("NSEvent"), S("alloc")),
				S("initWithType:location:modifierFlags:window:"), 15 /* NSApplicationDefined */, zero, 0, 0);
		pthread_t thread;
		double got = 0;
		pthread_create(&thread, 0, post_later, (void *)delay_of(i));
		double end = now() + 2;
		while (got == 0 && now() < end) {
			void *pool = pool_push();
			if (wait_once(1, default_mode) == 15)
				got = now();
			pool_pop(pool);
		}
		pthread_join(thread, 0);
		latency[i] = got ? (got - sent_at) * 1000 : 2000;
	}
	double middle = median(latency, ROUNDS);
	res("posted-event", middle < 5, middle, "ms median");
}

/* --- the compositor wakes the wait ---------------------------------------------------------------------- */

static void on_done(void *data, void *callback, uint32_t serial)
{
	(void)data;
	(void)callback;
	(void)serial;
	woken_at = now();
}

static const struct { void (*done)(void *, void *, uint32_t); } callback_listener = { on_done };

/* asks the compositor to answer on the application's own connection, while the main thread sleeps */
static void *sync_later(void *unused)
{
	(void)unused;
	union { uint32_t n; void *o; } args[1];
	usleep(200000);
	args[0].o = 0;
	void *callback = marshal(wl_connection, 0 /* wl_display.sync */, callback_interface,
			proxy_version(wl_connection), 0, args);
	add_listener(callback, &callback_listener, 0);
	sent_at = now();
	flush(wl_connection);
	return 0;
}

static void compositor_case(const char *name, id mode)
{
	pthread_t thread;
	woken_at = 0;
	pthread_create(&thread, 0, sync_later, 0);
	double end = now() + 3;
	while (woken_at == 0 && now() < end) {
		void *pool = pool_push();
		wait_once(1, mode);
		pool_pop(pool);
	}
	pthread_join(thread, 0);
	double latency = woken_at ? (woken_at - sent_at) * 1000 : 3000;
	res(name, latency < 100, latency, "ms");
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !cf || !foundation || !appkit)
		die("cannot load the frameworks");
	/* the behaviour library of the product, which takes part in the wait */
	dlopen("/usr/lib/AppKitExtras.dylib", RTLD_NOW | RTLD_GLOBAL);
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	default_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	main_loop = need(cf, "CFRunLoopGetMain");
	source_create = need(cf, "CFRunLoopSourceCreate");
	source_add = need(cf, "CFRunLoopAddSource");
	source_signal = need(cf, "CFRunLoopSourceSignal");
	loop_wake_up = need(cf, "CFRunLoopWakeUp");
	common_modes = *(const void **)need(cf, "kCFRunLoopCommonModes");
	id (*string_create)(void *, const char *, uint32_t) = need(cf, "CFStringCreateWithCString");

	pool_push();
	id app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));
	display = SEND(id)(C("NSDisplay"), S("currentDisplay"));
	if (!display || !SEND(signed char, SEL)(display, S("respondsToSelector:"), S("waylandDisplay")))
		die("not the Wayland backend");
	wl_connection = SEND(void *)(display, S("waylandDisplay"));

	void *wl = dlopen("/usr/lib/native/libwayland-client.dylib", RTLD_NOW);
	if (!wl)
		die("libwayland-client");
	marshal = need(wl, "wl_proxy_marshal_array_flags");
	proxy_version = need(wl, "wl_proxy_get_version");
	add_listener = need(wl, "wl_proxy_add_listener");
	flush = need(wl, "wl_display_flush");
	callback_interface = need(wl, "wl_callback_interface");

	SourceContext context = { 0, 0, 0, 0, 0, 0, 0, 0, 0, performed };
	source = source_create(0, 0, &context);
	source_add(main_loop(), source, common_modes);

	pump(1);

	/* nothing happens: the wait must not come back over and over */
	double start = now();
	int returns = 0;
	while (now() - start < 1) {
		void *pool = pool_push();
		wait_once(start + 1 - now(), default_mode);
		pool_pop(pool);
		returns++;
	}
	res("idle-wait-sleeps", returns <= 10, returns, "returns in 1 s");

	source_case();
	post_case();
	compositor_case("compositor-event", default_mode);
	/* a mode nobody added sources to */
	compositor_case("compositor-event-private-mode", string_create(0, "DarlingWakeProbeMode", 0x08000100));

	if (failed)
		printf("PROBE-FAIL wayland-event-wake: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK wayland-event-wake: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
