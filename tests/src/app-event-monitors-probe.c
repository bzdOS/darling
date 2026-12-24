/* app-event-monitors-probe: local event monitors of NSEvent, without a compositor.
 * The probe is plain C: a handler is a struct with the layout of a global Block, and AppKit
 * is reached through objc_msgSend.
 * Events are built with +[NSEvent otherEventWithType:...] and dispatched straight to
 * +[NSEvent _eventAfterLocalMonitors:], which is what -[NSApplication sendEvent:] calls
 * before any window/backend work. Global monitors are registered but never delivered.
 *
 * Prints "MONITORS <case> ok|FAIL" and then
 * "PROBE-OK app-event-monitors: N cases" / "PROBE-FAIL app-event-monitors: <case>"; exit 0/1.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define C(name) getClass(name)
#define S(name) selector(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

#define APPDEFINED 15ULL
#define FULLMASK (~0UL)
#define KEYDOWNMASK (1ULL << 10)

struct block_descriptor { unsigned long reserved; unsigned long size; };
struct block {
	void *isa;
	int flags;
	int reserved;
	id (*invoke)(struct block *, id);
	struct block_descriptor *descriptor;
	int calls;
	id answer;
	int tag;
};

static struct block_descriptor desc = { 0, sizeof(struct block) };
static void *global_block_isa;
static id NSEvent;
static id g_event;
static id g_substitute;
static id g_self_monitor;
static int g_mode;
static struct block *g_late;  /* MODE_ADD installs it once, from inside a handler */
static id g_late_monitor;
static char g_order[16];
static int g_ordlen;

enum { MODE_PASS = 0, MODE_NIL = 1, MODE_SUBST = 2, MODE_SELFREMOVE = 3, MODE_ADD = 4 };

static id add_monitor(unsigned long mask, struct block *b, int global);

static void ord(char c)
{
	if (g_ordlen < (int)sizeof(g_order) - 1)
		g_order[g_ordlen++] = c;
	g_order[g_ordlen] = 0;
}

static id handler_invoke(struct block *b, id event)
{
	b->calls++;
	ord((char)('A' + b->tag));
	if (g_mode == MODE_NIL)
		return 0;
	if (g_mode == MODE_SUBST)
		return g_substitute ? g_substitute : event;
	if (g_mode == MODE_SELFREMOVE && g_self_monitor) {
		SEND(id, id)(NSEvent, S("removeMonitor:"), g_self_monitor);
		g_self_monitor = 0;
	}
	if (g_mode == MODE_ADD && !g_late_monitor)
		g_late_monitor = add_monitor(FULLMASK, g_late, 0);
	return event;
}

static struct block *make_block(int tag)
{
	static struct block pool[11];
	static int n;
	struct block *b;
	if (n >= 11) exit(2);
	b = &pool[n++];
	b->isa = global_block_isa;
	b->flags = 1 << 28; /* global block: never copied, calls/answer stay readable */
	b->reserved = 0;
	b->invoke = handler_invoke;
	b->descriptor = &desc;
	b->calls = 0;
	b->answer = 0;
	b->tag = tag;
	return b;
}

static id make_event(void)
{
	Point zero = { 0.0, 0.0 };
	/* otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:data1:data2: */
	return SEND(id, unsigned long, Point, unsigned long, double, long, id, unsigned long, long, long)(
	    NSEvent, S("otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:data1:data2:"),
	    APPDEFINED, zero, 0ULL, 0.0, 0L, (id)0, 0ULL, 0L, 0L);
}

static id add_monitor(unsigned long mask, struct block *b, int global)
{
	if (global)
		return SEND(id, unsigned long, void *)(NSEvent,
		    S("addGlobalMonitorForEventsMatchingMask:handler:"), mask, b);
	return SEND(id, unsigned long, void *)(NSEvent,
	    S("addLocalMonitorForEventsMatchingMask:handler:"), mask, b);
}

static id dispatch(id event)
{
	return SEND(id, id)(NSEvent, S("_eventAfterLocalMonitors:"), event);
}

static int failed, total;
static void check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("MONITORS %s ok\n", name);
	} else {
		failed++;
		printf("PROBE-FAIL app-event-monitors: %s\n", name);
	}
	fflush(stdout);
}

int main(void)
{
	void *rt;
	dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW | RTLD_GLOBAL);
	rt = dlopen(0, RTLD_NOW | RTLD_GLOBAL);
	if (!rt) { printf("PROBE-FAIL app-event-monitors: dlopen\n"); return 1; }
	msg = dlsym(rt, "objc_msgSend");
	getClass = (id (*)(const char *))dlsym(rt, "objc_getClass");
	selector = (SEL (*)(const char *))dlsym(rt, "sel_registerName");
	global_block_isa = dlsym(rt, "_NSConcreteGlobalBlock");
	if (!msg || !getClass || !selector || !global_block_isa) {
		printf("PROBE-FAIL app-event-monitors: runtime symbols\n");
		return 1;
	}
	NSEvent = C("NSEvent");
	if (!NSEvent) { printf("PROBE-FAIL app-event-monitors: NSEvent class\n"); return 1; }

	g_event = make_event();
	g_substitute = make_event();
	if (!g_event) { printf("PROBE-FAIL app-event-monitors: event build\n"); return 1; }

	/* 1. two monitors, both run in install order and the event passes through */
	{
		struct block *a = make_block(0), *b = make_block(1);
		id ma = add_monitor(FULLMASK, a, 0);
		id mb = add_monitor(FULLMASK, b, 0);
		g_mode = MODE_PASS; g_ordlen = 0; g_order[0] = 0;
		id out = dispatch(g_event);
		check("two-monitor-order", ma && mb && a->calls == 1 && b->calls == 1 &&
			strcmp(g_order, "AB") == 0 && out == g_event);
		SEND(id, id)(NSEvent, S("removeMonitor:"), ma);
		SEND(id, id)(NSEvent, S("removeMonitor:"), mb);
	}

	/* 2. a mask that does not match the event type does not call the handler */
	{
		struct block *c = make_block(2);
		id mc = add_monitor(KEYDOWNMASK, c, 0);
		g_mode = MODE_PASS; g_ordlen = 0; g_order[0] = 0;
		(void)dispatch(g_event);
		check("nonmatching-mask-skipped", mc && c->calls == 0);
		SEND(id, id)(NSEvent, S("removeMonitor:"), mc);
	}

	/* 3. nil from a monitor stops both the later monitor and delivery */
	{
		struct block *a = make_block(3), *b = make_block(4);
		id ma = add_monitor(FULLMASK, a, 0);
		id mb = add_monitor(FULLMASK, b, 0);
		g_mode = MODE_NIL; g_ordlen = 0; g_order[0] = 0;
		id out = dispatch(g_event);
		check("nil-stops-monitors-and-delivery", a->calls == 1 && b->calls == 0 && out == 0);
		SEND(id, id)(NSEvent, S("removeMonitor:"), ma);
		SEND(id, id)(NSEvent, S("removeMonitor:"), mb);
	}

	/* 4. a returned replacement event reaches the next monitor and the caller */
	{
		struct block *a = make_block(5), *b = make_block(6);
		id ma = add_monitor(FULLMASK, a, 0);
		id mb = add_monitor(FULLMASK, b, 0);
		g_mode = MODE_SUBST; g_ordlen = 0; g_order[0] = 0;
		id out = dispatch(g_event);
		check("substituted-event-passes", a->calls == 1 && b->calls == 1 &&
			strcmp(g_order, "FG") == 0 && out == g_substitute);
		SEND(id, id)(NSEvent, S("removeMonitor:"), ma);
		SEND(id, id)(NSEvent, S("removeMonitor:"), mb);
	}

	/* 5. removal inside the handler: the self-removed monitor is not called again;
	 *    removing a foreign object and a double removal are safe no-ops, no exception.
	 *    The removal gives the monitor up, so the probe holds it for the calls that follow. */
	{
		struct block *a = make_block(7);
		id ma = add_monitor(FULLMASK, a, 0);
		SEND(id)(ma, S("retain"));
		g_self_monitor = ma;
		g_mode = MODE_SELFREMOVE; g_ordlen = 0; g_order[0] = 0;
		(void)dispatch(g_event);
		int self_removed = (g_self_monitor == 0);
		g_self_monitor = 0;
		SEND(id, id)(NSEvent, S("removeMonitor:"), g_event);   /* foreign object */
		SEND(id, id)(NSEvent, S("removeMonitor:"), ma);        /* already removed */
		SEND(id, id)(NSEvent, S("removeMonitor:"), ma);        /* double removal */
		SEND(void)(ma, S("release"));
		check("self-foreign-double-removal-safe", a->calls == 1 && self_removed);
	}

	/* 6. a monitor added by a handler sees the next event, not the one being handled */
	{
		struct block *early = make_block(8);
		id me = add_monitor(FULLMASK, early, 0);
		g_late = make_block(9);
		g_mode = MODE_ADD; g_ordlen = 0; g_order[0] = 0;
		(void)dispatch(g_event);
		int during = g_late->calls;
		(void)dispatch(g_event);
		check("added-in-handler-sees-next-event", g_late_monitor != 0 && early->calls == 2 &&
			during == 0 && g_late->calls == 1);
		SEND(id, id)(NSEvent, S("removeMonitor:"), me);
		SEND(id, id)(NSEvent, S("removeMonitor:"), g_late_monitor);
	}

	/* 7. global monitors are registered but never delivered local events */
	{
		struct block *g = make_block(10);
		id mg = add_monitor(FULLMASK, g, 1);
		g_mode = MODE_PASS; g_ordlen = 0; g_order[0] = 0;
		(void)dispatch(g_event);
		check("global-monitor-not-called", mg != 0 && g->calls == 0);
		SEND(id, id)(NSEvent, S("removeMonitor:"), mg);
	}

	if (failed) {
		printf("PROBE-FAIL app-event-monitors: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK app-event-monitors: %d cases\n", total);
	return 0;
}
