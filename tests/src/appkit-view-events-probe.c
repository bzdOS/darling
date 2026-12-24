/* appkit-view-events-probe: what a view is told when it enters, leaves and is hidden in a view tree, in which order and
 * what it can already see at that moment, and that sorting the subviews or placing one of them again orders their
 * layers too. An application that starts its work in -viewDidMoveToWindow or -viewDidHide depends on it.
 * Needs no compositor: the window is allocated and never initialised. The only link dependency is libSystem; everything
 * else is loaded at run time. Prints "VIEW-EVENTS <case> ok|FAIL [log]" and then "PROBE-OK view-events: N cases" or
 * "PROBE-FAIL view-events: F of N cases failed"; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

/* r is the root in the window; the rest enter and leave it */
enum { r, p, q, s, h, i, j, k, n, a, b, c, VIEWS };
static const char *const names = "rpqshijknabc";
static id views[VIEWS];
static char seen[4096];
static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL view-events: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static char name_of(id view)
{
	for (int v = 0; v < VIEWS; v++)
		if (view && views[v] == view)
			return names[v];
	return '-';
}

/* "<view>.<event><detail> " */
static void note(id view, const char *event, char detail)
{
	size_t used = strlen(seen);
	snprintf(seen + used, sizeof seen - used, "%c.%s%c ", name_of(view), event, detail);
}

static id superview_of(id view) { return SEND(id)(view, S("superview")); }
static void will_window(id self, SEL cmd, id window) { note(self, "wW", window ? '+' : '0'); }
/* the superview as it is when the view hears that it has moved */
static void did_window(id self, SEL cmd) { note(self, "dW", name_of(superview_of(self))); }
static void will_super(id self, SEL cmd, id view) { note(self, "wS", name_of(view)); }
static void did_super(id self, SEL cmd) { note(self, "dS", name_of(superview_of(self))); }
static void did_hide(id self, SEL cmd) { note(self, "hide", '.'); }
static void did_unhide(id self, SEL cmd) { note(self, "show", '.'); }
static void did_add(id self, SEL cmd, id view) { note(self, "add", name_of(view)); }
static void will_remove(id self, SEL cmd, id view) { note(self, "rm", name_of(view)); }
static void no_display(id self, SEL cmd, signed char flag) { }

static void res(const char *name, int ok)
{
	printf("VIEW-EVENTS %s %s [%s]\n", name, ok ? "ok" : "FAIL", seen);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
	seen[0] = 0;
}

static int was(const char *expected) { return !strcmp(seen, expected); }
static int has(const char *event) { return strstr(seen, event) != NULL; }
static void add(int parent, int child) { SEND(void, id)(views[parent], S("addSubview:"), views[child]); }
static void drop(int view) { SEND(void)(views[view], S("removeFromSuperview")); }
static void hide(int view, int flag) { SEND(void, signed char)(views[view], S("setHidden:"), flag); }

static int rank(id view) { return name_of(view); }
static long c_first(id left, id right, void *context) { return rank(right) - rank(left); }

/* the subviews of r, or the views of their layers, back to front */
static void order_of(char *out, int layers)
{
	id subviews = SEND(id)(views[r], S("subviews"));
	id sublayers = SEND(id)(SEND(id)(views[r], S("layer")), S("sublayers"));
	id list = layers ? sublayers : subviews;
	unsigned long count = SEND(unsigned long)(list, S("count")), at = 0;
	for (unsigned long x = 0; x < count && at < VIEWS; x++) {
		id item = SEND(id, unsigned long)(list, S("objectAtIndex:"), x);
		if (layers)
			for (int v = 0; v < VIEWS; v++)
				if (v != r && SEND(id)(views[v], S("layer")) == item)
					item = views[v];
		out[at++] = name_of(item);
	}
	out[at] = 0;
}

/* appends the order as it is now to what was seen, and tells whether it is the expected one for views and layers */
static int order_is(const char *expected)
{
	char order[VIEWS + 1], layers[VIEWS + 1];
	order_of(order, 0);
	order_of(layers, 1);
	size_t used = strlen(seen);
	snprintf(seen + used, sizeof seen - used, "views=%s layers=%s ", order, layers);
	return !strcmp(order, expected) && !strcmp(layers, expected);
}

/* NSWindowAbove is 1, NSWindowBelow -1; a relative of -1 stands for nil */
static void place(int view, long ordering, int relative)
{
	seen[0] = 0;
	SEND(void, id, long, id)(views[r], S("addSubview:positioned:relativeTo:"), views[view], ordering,
			relative < 0 ? 0 : views[relative]);
}

static void replace(int old, int view)
{
	seen[0] = 0;
	SEND(void, id, id)(views[r], S("replaceSubview:with:"), views[old], views[view]);
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	id (*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	pool_push();

	/* a class is realized by its first message, and the runtime refuses to subclass it before that */
	SEND(id)(C("NSView"), S("class"));
	SEND(id)(C("NSWindow"), S("class"));
	id view_class = allocate_class(C("NSView"), "EventProbeView", 0);
	add_method(view_class, S("viewWillMoveToWindow:"), (void *)will_window, "v24@0:8@16");
	add_method(view_class, S("viewDidMoveToWindow"), (void *)did_window, "v16@0:8");
	add_method(view_class, S("viewWillMoveToSuperview:"), (void *)will_super, "v24@0:8@16");
	add_method(view_class, S("viewDidMoveToSuperview"), (void *)did_super, "v16@0:8");
	add_method(view_class, S("viewDidHide"), (void *)did_hide, "v16@0:8");
	add_method(view_class, S("viewDidUnhide"), (void *)did_unhide, "v16@0:8");
	add_method(view_class, S("didAddSubview:"), (void *)did_add, "v24@0:8@16");
	add_method(view_class, S("willRemoveSubview:"), (void *)will_remove, "v24@0:8@16");
	register_class(view_class);
	/* a window that schedules no drawing: there is no application object to draw for */
	id window_class = allocate_class(C("NSWindow"), "EventProbeWindow", 0);
	add_method(window_class, S("setViewsNeedDisplay:"), (void *)no_display, "v20@0:8c16");
	register_class(window_class);

	Rect frame = { 0, 0, 10, 10 };
	for (int v = 0; v < VIEWS; v++)
		views[v] = SEND(id, Rect)(SEND(id)(C("EventProbeView"), S("alloc")), S("initWithFrame:"), frame);
	id window = SEND(id)(C("EventProbeWindow"), S("alloc"));
	SEND(void, id)(views[r], S("_setWindow:"), window);
	seen[0] = 0;

	add(r, p);
	res("an-added-view-has-its-superview-when-it-gets-the-window", was("p.wW+ p.wSr p.dWr p.dSr r.addp "));

	add(q, s);
	seen[0] = 0;
	add(r, q);
	res("a-tree-is-warned-before-any-of-it-moves", was("q.wW+ s.wW+ q.wSr s.dWq q.dWr q.dSr r.addq "));

	add(r, p);
	res("a-new-place-among-the-siblings-is-no-move", !has("W") && !has("r.add"));

	drop(q);
	res("a-removed-tree-is-told", was("r.rmq q.wW0 s.wW0 q.wS- s.dWq q.dW- q.dS- "));

	add(h, i);
	add(h, j);
	add(j, k);
	hide(j, 1);
	add(r, h);
	seen[0] = 0;
	hide(h, 1);
	res("hiding-reaches-what-is-visible-inside", was("h.hide. i.hide. "));
	hide(i, 1);
	hide(i, 0);
	res("nothing-changes-under-a-hidden-view", was(""));
	hide(h, 0);
	res("showing-reaches-what-is-visible-inside", was("h.show. i.show. "));

	hide(h, 1);
	seen[0] = 0;
	add(h, n);
	res("a-view-put-into-a-hidden-one-is-told", has("n.hide."));
	drop(n);
	res("a-view-taken-out-of-a-hidden-one-is-told", has("n.show."));

	drop(p);
	drop(h);
	SEND(void, signed char)(views[r], S("setWantsLayer:"), 1);
	add(r, a);
	add(r, b);
	add(r, c);
	seen[0] = 0;
	SEND(void, void *, void *)(views[r], S("sortSubviewsUsingFunction:context:"), (void *)c_first, 0);
	char order[VIEWS + 1], layers[VIEWS + 1];
	order_of(order, 0);
	order_of(layers, 1);
	snprintf(seen + strlen(seen), sizeof seen - strlen(seen), "views=%s layers=%s", order, layers);
	res("sorting-orders-views-and-layers-and-moves-nothing", was("views=cba layers=cba"));

	/* a view already among the subviews is taken out before it is put back: the places move by one under it */
	place(c, 1, b);
	res("a-view-moved-above-a-sibling-lands-just-above-it", order_is("bca"));
	place(b, -1, a);
	res("a-view-moved-below-a-sibling-lands-just-below-it", order_is("cba"));
	place(c, 1, c);
	res("a-view-placed-relative-to-itself-stays", order_is("cba"));
	int lowest, highest;
	place(a, -1, -1);
	lowest = order_is("acb");
	SEND(void, id, long, id)(views[r], S("addSubview:positioned:relativeTo:"), views[a], 1, 0);
	highest = order_is("cba");
	res("relative-to-nothing-is-under-or-over-all", lowest && highest);
	/* i is a subview of h */
	place(a, -1, i);
	lowest = order_is("acb");
	SEND(void, id, long, id)(views[r], S("addSubview:positioned:relativeTo:"), views[a], 1, views[i]);
	highest = order_is("cba");
	res("relative-to-a-view-of-another-parent-is-the-same", lowest && highest);
	/* s is a subview of q */
	place(s, -1, b);
	res("a-view-of-another-parent-comes-in-at-the-place-named",
			order_is("csba") && superview_of(views[s]) == views[r]);
	replace(b, c);
	res("a-lower-sibling-takes-the-place-of-the-replaced-one", order_is("sca"));
	replace(a, s);
	res("a-lower-sibling-takes-the-place-of-the-topmost-one", order_is("cs"));

	if (failed)
		printf("PROBE-FAIL view-events: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK view-events: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
