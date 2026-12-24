/* appkit-display-defaults-probe: what a display answers for the things its backend does not have. A drag is over before
 * it starts, and its source hears the end; a dialog answers as one that was closed; and a responder keeps its menu.
 * The methods used to be abstract, so that a program got an exception in the place of an answer.
 * The display of the probe is a subclass without a method of its own, so no compositor is needed. The only link
 * dependency is libSystem; everything else is loaded at run time.
 * Prints "DISPLAY-DEFAULTS <case> ok|FAIL" and then "PROBE-OK display-defaults: N cases" or
 * "PROBE-FAIL display-defaults: F of N cases failed"; exit code 0 / 1. */
#include <dlfcn.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)
#define NEW(class) SEND(id)(SEND(id)(C(class), S("alloc")), S("init"))

static int failed, total;
static jmp_buf next;
static int ends;
static unsigned end_operation;
static Point end_point;
static id end_image;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL display-defaults: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void res(const char *name, int ok, const char *note)
{
	printf("DISPLAY-DEFAULTS %s %s%s\n", name, ok ? "ok" : "FAIL", note);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* an exception with no handler ends the case and not the probe: the rest still has something to say */
static void raised(id exception) { longjmp(next, 1); }
#define CASE(name, ok) do { if (setjmp(next) == 0) res(name, ok, ""); else res(name, 0, " (exception)"); } while (0)

static void drag_ended(id self, SEL cmd, id image, Point at, unsigned long operation)
{
	ends++;
	end_image = image;
	end_point = at;
	end_operation = (unsigned)operation;
}

static void drag(id manager, id image, id source)
{
	ends = 0;
	end_operation = ~0u;
	SEND(void, id, Point, Size, id, id, id, signed char)(manager,
	    S("dragImage:at:offset:event:pasteboard:source:slideBack:"), image, (Point){ 3, 4 }, (Size){ 0, 0 },
	    NULL, NULL, source, 1);
}

static int registers(id manager)
{
	SEND(void, id, id)(manager, S("registerWindow:dragTypes:"), NULL, NULL);
	SEND(void, id)(manager, S("unregisterWindow:"), NULL);
	return SEND(id)(manager, S("localDraggingSource")) == NULL;
}

static int keeps_menu(id responder)
{
	id first = NEW("NSMenu"), second = NEW("NSMenu");
	int ok = SEND(id)(responder, S("menu")) == NULL;
	SEND(void, id)(responder, S("setMenu:"), first);
	ok = ok && SEND(id)(responder, S("menu")) == first;
	SEND(void, id)(responder, S("setMenu:"), second);
	ok = ok && SEND(id)(responder, S("menu")) == second;
	SEND(void, id)(responder, S("setMenu:"), NULL);
	return ok && first != second && SEND(id)(responder, S("menu")) == NULL;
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
	void (*set_handler)(void (*)(id)) = need(foundation, "NSSetUncaughtExceptionHandler");
	pool_push();
	set_handler(raised);

	/* a class is realized by its first message, and the runtime refuses to subclass it before that */
	SEND(id)(C("NSDisplay"), S("class"));
	register_class(allocate_class(C("NSDisplay"), "DefaultsProbeDisplay", 0));
	id source_class = allocate_class(C("NSObject"), "DefaultsProbeSource", 0);
	add_method(source_class, S("draggedImage:endedAt:operation:"), (void *)drag_ended, "v48@0:8@16{CGPoint=dd}24Q40");
	register_class(source_class);

	id display = NEW("DefaultsProbeDisplay"), base = NEW("NSDraggingManager");
	id source = NEW("DefaultsProbeSource"), image = NEW("NSObject"), object = NEW("NSObject");
	if (!display || !base || !source || !image || !object)
		die("cannot make the objects");

	CASE("a-display-has-one-dragging-manager", SEND(id)(display, S("draggingManager")) != NULL &&
	     SEND(id)(display, S("draggingManager")) == SEND(id)(display, S("draggingManager")));
	CASE("a-window-registers-its-drag-types", registers(base));
	CASE("the-source-hears-the-end-of-a-drag", (drag(base, image, source), ends == 1 && end_operation == 0 &&
	     end_image == image && end_point.x == 3 && end_point.y == 4));
	CASE("a-source-that-does-not-listen", (drag(base, image, object), ends == 0));
	CASE("a-responder-keeps-its-menu", keeps_menu(NEW("NSResponder")));
	CASE("an-open-panel-is-cancelled", SEND(int, id, id, id, id)(display,
	     S("openPanel:runModalForDirectory:file:types:"), NULL, NULL, NULL, NULL) == 0);
	CASE("a-save-panel-is-cancelled", SEND(int, id, id, id)(display,
	     S("savePanel:runModalForDirectory:file:"), NULL, NULL, NULL) == 0);
	CASE("a-page-layout-is-cancelled", SEND(int, id)(display, S("runModalPageLayoutWithPrintInfo:"), NULL) == 0);
	CASE("a-print-panel-is-cancelled", SEND(int, id)(display,
	     S("runModalPrintPanelWithPrintInfoDictionary:"), NULL) == 0);

	if (failed)
		printf("PROBE-FAIL display-defaults: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK display-defaults: %d cases\n", total);
	return failed != 0;
}
