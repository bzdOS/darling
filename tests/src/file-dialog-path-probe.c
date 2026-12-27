/* file-dialog-path-probe: the save/open panel accessory view sits between the file list and the bottom
 * Save/Cancel buttons instead of covering them, hitTest at a button center returns the button rather than
 * the accessory view, and setAccessoryView:nil restores the window content size and the list frame.
 * Panels load their nib and need a compositor, so this is a window-gate probe. Only libSystem is linked;
 * AppKit, Foundation and libobjc load at run time via dlopen and Objective-C is messaged through objc_msgSend.
 * Prints "FILE-DIALOG <panel>-<case> ok|FAIL: ..." and
 * "PROBE-OK file-dialog-path: N cases" / "PROBE-FAIL file-dialog-path: F of N cases failed"; exit 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <dlfcn.h>

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Pt;
typedef struct { double w, h; } Sz;
typedef struct { Pt at; Sz size; } R;

static void *msg;
static void *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)
#define RECT(object, name) ((R (*)(id, SEL))msg_stret)(object, S(name))

#define EPS 0.5
#define MAX_BUTTONS 24

static int bad, total;

static void res(const char *tag, const char *name, int ok, const char *fmt, ...)
{
	va_list ap;
	printf("FILE-DIALOG %s-%s %s: ", tag, name, ok ? "ok" : "FAIL");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	fflush(stdout);
	total++;
	if (!ok)
		bad++;
}

static R rect(double x, double y, double w, double h)
{
	R r;
	r.at.x = x;
	r.at.y = y;
	r.size.w = w;
	r.size.h = h;
	return r;
}

static void *need(void *lib, const char *name)
{
	void *p = dlsym(lib, name);
	if (!p) {
		printf("PROBE-FAIL file-dialog-path: %s: %s\n", name, dlerror());
		exit(1);
	}
	return p;
}

static double span_overlap(double a1, double a2, double b1, double b2)
{
	double lo = a1 > b1 ? a1 : b1;
	double hi = a2 < b2 ? a2 : b2;
	return hi > lo ? hi - lo : 0.0;
}

static double area_overlap(R a, R b)
{
	double ix = span_overlap(a.at.x, a.at.x + a.size.w, b.at.x, b.at.x + b.size.w);
	double iy = span_overlap(a.at.y, a.at.y + a.size.h, b.at.y, b.at.y + b.size.h);
	return ix * iy;
}

static int closef(double a, double b)
{
	double d = a - b;
	if (d < 0)
		d = -d;
	return d <= EPS;
}

/* Collect the file-list scroll view and the buttons in the panel content hierarchy. */
static void walk(id view, id *scroll, id *buttons, int *nbtn, int depth)
{
	if (!view || depth > 14)
		return;
	if (!*scroll && SEND(char, id)(view, S("isKindOfClass:"), C("NSScrollView")))
		*scroll = view;
	if (*nbtn < MAX_BUTTONS && SEND(char, id)(view, S("isKindOfClass:"), C("NSButton")))
		buttons[(*nbtn)++] = view;

	id subs = SEND(id)(view, S("subviews"));
	unsigned long n = SEND(unsigned long)(subs, S("count"));
	for (unsigned long i = 0; i < n; i++) {
		id v = SEND(id, unsigned long)(subs, S("objectAtIndex:"), i);
		walk(v, scroll, buttons, nbtn, depth + 1);
	}
}

static R in_content(id view, id content)
{
	R b = RECT(view, "bounds");
	R out;
	((void (*)(R *, id, SEL, R, id))msg_stret)(&out, view, S("convertRect:toView:"), b, content);
	return out;
}

static void run_panel(const char *cls, const char *factory, const char *tag)
{
	id panel = SEND(id)(C(cls), S(factory));
	if (!panel) {
		res(tag, "create", 0, "no panel from +%s", factory);
		return;
	}

	id content = SEND(id)(panel, S("contentView"));
	id scroll = NULL;
	id buttons[MAX_BUTTONS];
	int nbtn = 0;
	walk(content, &scroll, buttons, &nbtn, 0);

	Sz cs_base = RECT(content, "frame").size;
	R list_base = scroll ? in_content(scroll, content) : rect(0, 0, 0, 0);

	/* the bridge groups a label and a popup into one accessory view; a plain sized view stands in for it */
	id acc = SEND(id, R)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), rect(0, 0, 300, 40));
	SEND(void, id)(panel, S("setAccessoryView:"), acc);

	id acc_super = SEND(id)(acc, S("superview"));
	R af = in_content(acc, content);
	R lf = scroll ? in_content(scroll, content) : rect(0, 0, 0, 0);

	double list_overlap = scroll ? area_overlap(af, lf) : 0.0;
	double button_overlap = 0.0;
	int hit_returns_button = nbtn > 0;

	for (int i = 0; i < nbtn; i++) {
		R bc = in_content(buttons[i], content);
		double ov = area_overlap(af, bc);
		if (ov > EPS)
			button_overlap += ov;

		Pt center = { bc.at.x + bc.size.w / 2.0, bc.at.y + bc.size.h / 2.0 };
		id hit = SEND(id, Pt)(content, S("hitTest:"), center);
		int in_button = hit && SEND(char, id)(hit, S("isDescendantOf:"), buttons[i]);
		int not_accessory = hit != acc &&
			!(hit && SEND(char, id)(hit, S("isDescendantOf:"), acc));
		if (!(in_button && not_accessory))
			hit_returns_button = 0;
	}

	int placed = acc_super == content && af.size.h > 0.5 &&
		list_overlap <= EPS && button_overlap <= EPS;
	res(tag, "accessory-layout", placed,
	    "super=%p content=%p h=%.0f listOverlap=%.1f buttonOverlap=%.1f buttons=%d",
	    (void *)acc_super, (void *)content, af.size.h, list_overlap, button_overlap, nbtn);

	res(tag, "button-hit-test", hit_returns_button,
	    "buttons=%d hitReturnsButton=%d", nbtn, hit_returns_button);

	/* replacing with nil must undo the growth and the list move */
	SEND(void, id)(panel, S("setAccessoryView:"), NULL);
	Sz cs_now = RECT(content, "frame").size;
	R list_now = scroll ? in_content(scroll, content) : rect(0, 0, 0, 0);

	int restored = closef(cs_now.h, cs_base.h) &&
		closef(list_now.at.x, list_base.at.x) &&
		closef(list_now.at.y, list_base.at.y) &&
		closef(list_now.size.w, list_base.size.w) &&
		closef(list_now.size.h, list_base.size.h);
	res(tag, "nil-restore", restored,
	    "contentH %.0f->%.0f listY %.0f->%.0f listH %.0f->%.0f",
	    cs_base.h, cs_now.h, list_base.at.y, list_now.at.y,
	    list_base.size.h, list_now.size.h);
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation",
				  RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen("/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit",
			      RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit) {
		printf("PROBE-FAIL file-dialog-path: cannot load objc/Foundation/AppKit\n");
		return 1;
	}

	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");

	id pool = SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));
	SEND(id)(C("NSApplication"), S("sharedApplication"));

	run_panel("NSSavePanel", "savePanel", "save");
	run_panel("NSOpenPanel", "openPanel", "open");

	SEND(void)(pool, S("drain"));

	if (bad)
		printf("PROBE-FAIL file-dialog-path: %d of %d cases failed\n", bad, total);
	else
		printf("PROBE-OK file-dialog-path: %d cases\n", total);
	return bad != 0;
}
