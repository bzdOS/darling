/* field-editor-probe: the text of a field editor shared by several cells is laid out in the width of the cell that has
 * it. A cell that scrolls lets the lines grow; the next cell in the same place gets them back at its own width, however
 * wide the one before it was.
 * Needs a compositor: a text view asks the display for its cursor and its colors. The only link dependency is libSystem;
 * everything else is loaded at run time.
 * Prints "FIELD-EDITOR <case> ok|FAIL" and then "PROBE-OK field-editor: N cases" or
 * "PROBE-FAIL field-editor: F of N cases failed"; exit code 0 / 1. */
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
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL field-editor: %s: %s\n", what, why ? why : "");
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

int main(void)
{
	/* the cells in the order they get the editor; all of them start at the same point */
	static const struct { const char *name; int scrolls; double width; } steps[] = {
		{ "the-first-cell", 0, 160 },
		{ "a-narrower-cell", 0, 40 },
		{ "a-cell-that-scrolls", 1, 40 },
		{ "a-cell-after-one-that-scrolls", 0, 40 },
		{ "a-wider-cell", 0, 160 },
	};
	const unsigned total = sizeof(steps) / sizeof(steps[0]);
	unsigned i, failed = 0;
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);

	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	((void *(*)(void))need(objc, "objc_autoreleasePoolPush"))();

	SEND(id)(C("NSApplication"), S("sharedApplication"));
	id view = SEND(id, Rect)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), (Rect){ { 0, 0 }, { 400, 200 } });
	id editor = SEND(id)(C("NSTextView"), S("new"));
	SEND(void, signed char)(editor, S("setFieldEditor:"), 1);
	id text = SEND(id)(editor, S("textContainer"));
	id string = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "text");
	if (!view || !editor || !text || !string)
		die("cannot make the objects");

	for (i = 0; i < total; i++) {
		id cell = SEND(id, id)(SEND(id)(C("NSTextFieldCell"), S("alloc")), S("initTextCell:"), string);
		double cell_width = steps[i].width, width;
		int ok;

		SEND(void, signed char)(cell, S("setEditable:"), 1);
		SEND(void, signed char)(cell, S("setWraps:"), 0);
		SEND(void, signed char)(cell, S("setScrollable:"), (signed char)steps[i].scrolls);
		SEND(void, Rect, id, id, id, long, long)(cell, S("selectWithFrame:inView:editor:delegate:start:length:"),
		    (Rect){ { 10, 10 }, { cell_width, 22 } }, view, editor, NULL, 0, 0);
		width = SEND(Size)(text, S("containerSize")).w;
		/* the border of the cell takes some of its width */
		ok = steps[i].scrolls ? width >= cell_width - 20 : width > cell_width - 20 && width <= cell_width;
		printf("FIELD-EDITOR %s %s (cell %g, lines %g)\n", steps[i].name, ok ? "ok" : "FAIL", cell_width, width);
		fflush(stdout);
		failed += !ok;
	}
	if (failed)
		printf("PROBE-FAIL field-editor: %u of %u cases failed\n", failed, total);
	else
		printf("PROBE-OK field-editor: %u cases\n", total);
	fflush(stdout);
	return failed != 0;
}
