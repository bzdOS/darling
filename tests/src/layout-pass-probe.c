/* layout-pass-probe: the AppKit guest lays a view out before it draws it. A view marked with -setNeedsLayout: is
 * asked to -layout once per pass, an override that does not call super still ends the pass, one that marks itself
 * again is laid out at most ten times, and one that removes a sibling does not crash the walk. The only link
 * dependency is libSystem; everything else is loaded at run time.
 * Prints "LAYOUT-PASS <case> ok|FAIL (want=... got=...)" and then "PROBE-OK layout-pass: N cases" or
 * "PROBE-FAIL layout-pass: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { Point at; Size size; } Rect;

static void *msg;
static void *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static id app, run_mode;
static int have_api;

/* per-view layout counters, filled by the -layout overrides below; a probe is single threaded and the cases run
 * one after another, so a flat table is enough */
#define NWATCH 32
static id watched[NWATCH];
static long counts[NWATCH];
static long drawn_at[NWATCH];
static int drawn_seen[NWATCH];
static int nwatch;
static id remove_target; /* the sibling the removed case takes out of the tree while it is laid out */
static id mark_target;   /* the sibling that sibling-marks-earlier marks from its -layout */
static int mark_target_done; /* it is marked only once, however often -layout runs */
static int endless_on;   /* endless-marks-recover: two views mark each other until the bound clears the marks */
static id endless_a, endless_b;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL layout-pass: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static int watch(id view)
{
	int i;
	for (i = 0; i < nwatch; i++)
		if (watched[i] == view)
			return i;
	if (nwatch < NWATCH) {
		watched[nwatch] = view;
		return nwatch++;
	}
	return -1;
}

static long count_of(int i)
{
	return i >= 0 && i < nwatch ? counts[i] : -1;
}

/* -layout of the counting views: it does not call super, the flag is cleared before -layout runs */
static void count_layout(id self, SEL cmd)
{
	int i;
	(void)cmd;
	for (i = 0; i < nwatch; i++)
		if (watched[i] == self) {
			counts[i]++;
			break;
		}
}

/* -layout that marks itself again: the pass must still end, bounded */
static void again_layout(id self, SEL cmd)
{
	count_layout(self, cmd);
	SEND(void, signed char)(self, S("setNeedsLayout:"), 1);
}

/* -layout that removes a sibling: the walk runs over a copy, so this must not crash */
static void remove_layout(id self, SEL cmd)
{
	count_layout(self, cmd);
	if (remove_target) {
		SEND(void, id)(remove_target, S("removeFromSuperview"), 0);
		remove_target = NULL;
	}
}

/* -layout that marks a sibling already walked past in this pass: the pass must catch the mark and
 * lay the sibling out in a later round, not skip it */
static void mark_sibling_layout(id self, SEL cmd)
{
	count_layout(self, cmd);
	if (mark_target && !mark_target_done) {
		mark_target_done = 1;
		SEND(void, signed char)(mark_target, S("setNeedsLayout:"), 1);
	}
}

/* -layout that marks the other end of an endless pair: the bound must clear marks in the whole
 * subtree, otherwise a later mark cannot climb back to the window */
static void endless_layout(id self, SEL cmd)
{
	count_layout(self, cmd);
	if (endless_on) {
		if (self == endless_a)
			SEND(void, signed char)(endless_b, S("setNeedsLayout:"), 1);
		else if (self == endless_b)
			SEND(void, signed char)(endless_a, S("setNeedsLayout:"), 1);
	}
}

/* remembers the layout count at the first draw, so the pass can be seen to run before drawing */
static void record_draw(id self, SEL cmd, Rect dirty)
{
	int i;
	(void)cmd, (void)dirty;
	for (i = 0; i < nwatch; i++)
		if (watched[i] == self && !drawn_seen[i]) {
			drawn_seen[i] = 1;
			drawn_at[i] = counts[i];
		}
}

static int has(id obj, const char *name)
{
	return SEND(signed char, SEL)(obj, S("respondsToSelector:"), selector(name));
}

static void res(const char *name, int ok, const char *want, const char *got)
{
	printf("LAYOUT-PASS %s %s (want=%s got=%s)\n", name, ok ? "ok" : "FAIL", want, got);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static void pump(int tenths)
{
	int t;
	for (t = 0; t < tenths; t++) {
		id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.1);
		id event = SEND(id, unsigned long, id, id, signed char)(app,
			S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
		if (event)
			SEND(void, id)(app, S("sendEvent:"), event);
	}
}

static id make_view(id cls, double x, double y, double w, double h)
{
	Rect frame = { { x, y }, { w, h } };
	return SEND(id, Rect)(SEND(id)(cls, S("alloc")), S("initWithFrame:"), frame);
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	id (*allocate_class)(id, const char *, size_t);
	signed char (*add_method)(id, SEL, void *, const char *);
	void (*register_class)(id);
	void *(*pool_push)(void);
	id view_class, again_class, remove_class, mark_sibling_class, endless_class, window, content, v1;
	int i1;

	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	allocate_class = need(objc, "objc_allocateClassPair");
	add_method = need(objc, "class_addMethod");
	register_class = need(objc, "objc_registerClassPair");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	run_mode = *(id *)need(foundation, "NSDefaultRunLoopMode");
	pool_push();

	/* a class is realized by its first message, and the runtime refuses to subclass it before that */
	SEND(id)(C("NSView"), S("class"));
	SEND(id)(C("NSWindow"), S("class"));
	view_class = allocate_class(C("NSView"), "LayoutProbeView", 0);
	add_method(view_class, S("layout"), (void *)count_layout, "v16@0:8");
	add_method(view_class, S("drawRect:"), (void *)record_draw,
	          "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16");
	register_class(view_class);
	again_class = allocate_class(C("NSView"), "LayoutAgainProbeView", 0);
	add_method(again_class, S("layout"), (void *)again_layout, "v16@0:8");
	register_class(again_class);
	remove_class = allocate_class(C("NSView"), "LayoutRemoveProbeView", 0);
	add_method(remove_class, S("layout"), (void *)remove_layout, "v16@0:8");
	register_class(remove_class);
	mark_sibling_class = allocate_class(C("NSView"), "LayoutMarkSiblingProbeView", 0);
	add_method(mark_sibling_class, S("layout"), (void *)mark_sibling_layout, "v16@0:8");
	register_class(mark_sibling_class);
	endless_class = allocate_class(C("NSView"), "LayoutEndlessProbeView", 0);
	add_method(endless_class, S("layout"), (void *)endless_layout, "v16@0:8");
	register_class(endless_class);

	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	SEND(signed char, long)(app, S("setActivationPolicy:"), 0);
	SEND(void)(app, S("finishLaunching"));

	Rect frame = { { 100, 100 }, { 320, 240 } };
	window = SEND(id, Rect, unsigned long, unsigned long, signed char)(SEND(id)(C("NSWindow"), S("alloc")),
		S("initWithContentRect:styleMask:backing:defer:"), frame, 1 | 2 | 4 | 8, 2, 0);
	content = SEND(id)(window, S("contentView"));
	if (!window || !content)
		die("no window");

	/* without the patch the selectors do not exist: every case is a fail, none is skipped */
	have_api = has(content, "setNeedsLayout:") && has(content, "needsLayout") &&
	           has(content, "layoutSubtreeIfNeeded") && has(window, "layoutIfNeeded");
	if (!have_api) {
		static const char *cases[] = { "first", "quiet", "mark", "resize", "deep", "nosuper", "again", "removed",
		                           "resize-deep", "sibling-marks-earlier", "endless-marks-recover" };
		int c;
		for (c = 0; c < 11; c++)
			res(cases[c], 0, "the layout API", "the guest has no setNeedsLayout:/layoutSubtreeIfNeeded/layoutIfNeeded");
		printf("PROBE-FAIL layout-pass: %d of %d cases failed\n", failed, total);
		fflush(stdout);
		return 1;
	}

	/* first: a fresh view is laid out before its first drawRect: */
	v1 = make_view(view_class, 10, 10, 100, 100);
	i1 = watch(v1);
	SEND(void, id)(content, S("addSubview:"), v1);
	SEND(void, id)(window, S("makeKeyAndOrderFront:"), 0);
	pump(20);
	{
		char got[64];
		snprintf(got, sizeof(got), "drawn at layout %ld, layouts %ld",
		         drawn_seen[i1] ? drawn_at[i1] : -1, count_of(i1));
		res("first", drawn_seen[i1] && drawn_at[i1] >= 1, "layout before the first draw", got);
	}

	/* quiet: a display without marks does not lay out again */
	{
		long before = count_of(i1);
		SEND(void)(window, S("displayIfNeeded"));
		pump(3);
		{
			char want[32], got[32];
			snprintf(want, sizeof(want), "%ld", before);
			snprintf(got, sizeof(got), "%ld", count_of(i1));
			res("quiet", count_of(i1) == before, want, got);
		}
	}

	/* mark: one mark leads to exactly one layout in one pass, and the flag is cleared */
	{
		long before = count_of(i1);
		SEND(void, signed char)(v1, S("setNeedsLayout:"), 1);
		SEND(void)(window, S("layoutIfNeeded"));
		{
			char want[32], got[32];
			snprintf(want, sizeof(want), "%ld", before + 1);
			snprintf(got, sizeof(got), "%ld", count_of(i1));
			res("mark", count_of(i1) == before + 1 && !SEND(signed char)(v1, S("needsLayout")), want, got);
		}
	}

	/* resize: a new size marks the view, the same size does not */
	{
		long before = count_of(i1);
		SEND(void, Size)(v1, S("setFrameSize:"), (Size){ 120, 120 });
		SEND(void)(window, S("layoutIfNeeded"));
		int grew = count_of(i1) == before + 1;
		long before2 = count_of(i1);
		SEND(void, Size)(v1, S("setFrameSize:"), (Size){ 120, 120 });
		SEND(void)(window, S("layoutIfNeeded"));
		{
			char want[48], got[48];
			snprintf(want, sizeof(want), "grew then stayed");
			snprintf(got, sizeof(got), "%s then %s", grew ? "grew" : "did not grow",
			         count_of(i1) == before2 ? "stayed" : "grew");
			res("resize", grew && count_of(i1) == before2, want, got);
		}
	}

	/* deep: a view marked three levels down is laid out, its ancestors are not */
	{
		id root = make_view(view_class, 0, 0, 300, 200);
		id mid = make_view(view_class, 10, 10, 100, 100);
		id leaf = make_view(view_class, 10, 10, 50, 50);
		int ir = watch(root), im = watch(mid), il = watch(leaf);
		SEND(void, id)(content, S("addSubview:"), root);
		SEND(void, id)(root, S("addSubview:"), mid);
		SEND(void, id)(mid, S("addSubview:"), leaf);
		SEND(void)(window, S("layoutIfNeeded")); /* the first pass clears the marks a new view starts with */
		counts[ir] = counts[im] = counts[il] = 0;
		SEND(void, signed char)(leaf, S("setNeedsLayout:"), 1);
		SEND(void)(window, S("layoutIfNeeded"));
		{
			char want[48], got[48];
			snprintf(want, sizeof(want), "leaf 1, ancestors 0");
			snprintf(got, sizeof(got), "leaf %ld, mid %ld, root %ld", count_of(il), count_of(im), count_of(ir));
			res("deep", count_of(il) == 1 && count_of(im) == 0 && count_of(ir) == 0, want, got);
		}
	}

	/* nosuper: an override that does not call super still ends the pass, at most one call per mark */
	{
		id v = make_view(view_class, 20, 20, 80, 80);
		int iv = watch(v);
		SEND(void, id)(content, S("addSubview:"), v);
		SEND(void)(window, S("layoutIfNeeded"));
		counts[iv] = 0;
		SEND(void, signed char)(v, S("setNeedsLayout:"), 1);
		SEND(void)(window, S("layoutIfNeeded"));
		{
			char want[32], got[32];
			snprintf(want, sizeof(want), "<=1");
			snprintf(got, sizeof(got), "%ld", count_of(iv));
			res("nosuper", count_of(iv) >= 1 && count_of(iv) <= 1, want, got);
		}
	}

	/* again: an override that marks itself again is laid out at most ten times per pass */
	{
		id v = make_view(again_class, 30, 30, 80, 80);
		int iv = watch(v);
		SEND(void, id)(content, S("addSubview:"), v);
		SEND(void)(window, S("layoutIfNeeded"));
		counts[iv] = 0;
		SEND(void, signed char)(v, S("setNeedsLayout:"), 1);
		SEND(void)(window, S("layoutIfNeeded"));
		{
			char want[32], got[32];
			snprintf(want, sizeof(want), "1..10");
			snprintf(got, sizeof(got), "%ld", count_of(iv));
			res("again", count_of(iv) >= 1 && count_of(iv) <= 10, want, got);
		}
	}

	/* removed: an override that removes a sibling does not crash the walk */
	{
		id a = make_view(remove_class, 40, 40, 80, 80);
		id b = make_view(view_class, 140, 40, 80, 80);
		int ia = watch(a), ib = watch(b);
		SEND(void, id)(content, S("addSubview:"), a);
		SEND(void, id)(content, S("addSubview:"), b);
		SEND(void)(window, S("layoutIfNeeded"));
		counts[ia] = counts[ib] = 0;
		remove_target = b;
		SEND(void, signed char)(a, S("setNeedsLayout:"), 1);
		SEND(void)(window, S("layoutIfNeeded"));
		{
			char want[48], got[48];
			snprintf(want, sizeof(want), "laid out, sibling gone");
			snprintf(got, sizeof(got), "layouts %ld, sibling superview %s", count_of(ia),
			         SEND(id)(b, S("superview")) ? "there" : "none");
			res("removed", count_of(ia) >= 1 && SEND(id)(b, S("superview")) == NULL, want, got);
		}
	}

	/* resize-deep: a view below the first level that changes size is reached by the window pass, because
	 * -setFrameSize: marks its ancestors and queues the window */
	{
		id a = make_view(view_class, 0, 0, 300, 200);
		id b = make_view(view_class, 10, 10, 100, 100);
		int ia = watch(a), ib = watch(b);
		Rect bframe;
		SEND(void, id)(content, S("addSubview:"), a);
		SEND(void, id)(a, S("addSubview:"), b);
		SEND(void)(window, S("layoutIfNeeded")); /* the first pass clears the marks a new view starts with */
		counts[ia] = counts[ib] = 0;
		SEND(void, Size)(b, S("setFrameSize:"), (Size){ 120, 120 });
		((void (*)(Rect *, id, SEL))msg_stret)(&bframe, b, S("frame"));
		SEND(void)(window, S("displayIfNeeded"));
		{
			char want[48], got[48];
			snprintf(want, sizeof(want), "width 120, laid out again");
			snprintf(got, sizeof(got), "width %g, layouts %ld", bframe.size.w, count_of(ib));
			res("resize-deep", bframe.size.w == 120 && count_of(ib) >= 1, want, got);
		}
	}

	/* sibling-marks-earlier: a child marks a sibling the walk already passed; the mark rises to the parent,
	 * so the next round lays the sibling out instead of skipping it */
	{
		id parent = make_view(view_class, 0, 0, 300, 200);
		id a = make_view(view_class, 10, 10, 80, 80);
		id b = make_view(mark_sibling_class, 100, 10, 80, 80);
		int ia = watch(a), ib = watch(b);
		SEND(void, id)(parent, S("addSubview:"), a); /* a is added first, so the walk reaches it before b */
		SEND(void, id)(parent, S("addSubview:"), b);
		mark_target = a;
		mark_target_done = 0;
		counts[ia] = counts[ib] = 0;
		SEND(void)(parent, S("layoutSubtreeIfNeeded"));
		{
			char want[48], got[48];
			snprintf(want, sizeof(want), "a laid out twice, a clean");
			snprintf(got, sizeof(got), "a %ld, b %ld, a needsLayout %s", count_of(ia), count_of(ib),
			         SEND(signed char)(a, S("needsLayout")) ? "YES" : "NO");
			res("sibling-marks-earlier", count_of(ia) == 2 && !SEND(signed char)(a, S("needsLayout")), want, got);
		}
	}

	/* endless-marks-recover: when the round bound stops two views from marking each other forever,
	 * it must clear marks below every unmarked ancestor, or a later mark cannot reach the window */
	{
		id s = make_view(view_class, 0, 0, 300, 200);
		id m = make_view(view_class, 10, 10, 200, 150);
		id a = make_view(endless_class, 10, 10, 80, 80);
		id b = make_view(endless_class, 100, 10, 80, 80);
		int ia = watch(a);
		SEND(void, id)(content, S("addSubview:"), s);
		SEND(void, id)(s, S("addSubview:"), m);
		SEND(void, id)(s, S("addSubview:"), b);
		SEND(void, id)(m, S("addSubview:"), a);
		SEND(void)(window, S("layoutIfNeeded")); /* clear the marks a new view starts with */
		counts[ia] = 0;
		endless_a = a;
		endless_b = b;
		endless_on = 1;
		SEND(void, signed char)(a, S("setNeedsLayout:"), 1);
		SEND(void)(window, S("layoutIfNeeded"));
		long endless_count = count_of(ia);
		int bounded = endless_count >= 1 && endless_count <= 100;
		endless_on = 0;
		counts[ia] = 0;
		SEND(void, signed char)(a, S("setNeedsLayout:"), 1);
		SEND(void)(window, S("layoutIfNeeded"));
		{
			char want[48], got[64];
			snprintf(want, sizeof(want), "<=100 then 1");
			snprintf(got, sizeof(got), "endless %ld, recovered %ld", endless_count, count_of(ia));
			res("endless-marks-recover", bounded && count_of(ia) == 1, want, got);
		}
	}

	if (failed)
		printf("PROBE-FAIL layout-pass: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK layout-pass: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}