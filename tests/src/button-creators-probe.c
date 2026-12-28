/* button-creators-probe: a program asks NSButton for a check box, a radio button or a push button in one message and
 * gets a button that is ready: its kind, title, target and action are set, and its frame fits the title.
 *
 * START_AI_HEADER
 * MODULE: tests/src/button-creators-probe.c
 * PURPOSE: checkboxWithTitle:target:action:, radioButtonWithTitle:target:action: and buttonWithTitle:target:action:.
 * INTERFACE: sh build-freebsd/window-draw-probe.sh --gate, which starts a compositor: NSButton measures its title through
 *            the window server
 *   BUTTON-CREATORS <case> ok|FAIL (what was seen when it is not what was wanted)
 *   PROBE-OK button-creators-probe: N cases
 *   PROBE-FAIL button-creators-probe: F of N cases failed
 * PROBE-TRUNK: NSButton does not know the three messages, so every case ends in an exception and FAIL.
 * END_AI_HEADER */
#include <dlfcn.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

/* values of the AppKit headers */
enum { ContentsCellMask = 1, PushInCellMask = 2, ChangeGrayCellMask = 4, ChangeBackgroundCellMask = 8 };
enum { RoundedBezelStyle = 1 };

static void *msg, *msg_stret;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*pool_push)(void);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)
#define SEND_RECT(object, name) ((Rect (*)(id, SEL))msg_stret)(object, S(name))

static int failed, total;
static jmp_buf next;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL button-creators-probe: %s: %s\n", what, why ? why : "");
	fflush(stdout);
	exit(1);
}

static void on_hang(int number)
{
	static const char text[] = "PROBE-FAIL timeout button-creators-probe: a case did not end\n";
	write(1, text, sizeof(text) - 1);
	_exit(1);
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
	printf("BUTTON-CREATORS %s %s%s\n", name, ok ? "ok" : "FAIL", note);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

/* an exception with no handler ends the case and not the probe: the rest still has something to say */
static void raised(id exception)
{
	id reason = SEND(id)(exception, S("reason"));
	printf("BUTTON-CREATORS raised: %s\n", reason ? SEND(const char *)(reason, S("UTF8String")) : "no reason");
	longjmp(next, 1);
}
#define CASE(name, ok) do { if (setjmp(next) == 0) res(name, ok, ""); else res(name, 0, " (exception)"); } while (0)

static id string(const char *bytes) { return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), bytes); }

static id made(const char *creator, id title)
{
	return SEND(id, id, id, SEL)(C("NSButton"), S(creator), title, C("NSObject"), S("description"));
}

/* the parts that all three kinds have in common; the target is an object that is always there: a class */
static int is_ready(const char *creator)
{
	id button = made(creator, string("Title"));
	const char *title = SEND(const char *)(SEND(id)(button, S("title")), S("UTF8String"));
	int ok = SEND(signed char, id)(button, S("isKindOfClass:"), C("NSButton")) && title && strcmp(title, "Title") == 0 &&
	    SEND(id)(button, S("target")) == C("NSObject") && SEND(SEL)(button, S("action")) == S("description");
	if (!ok)
		printf("BUTTON-CREATORS title=%s target=%p action=%p\n", title ? title : "(nil)", SEND(id)(button, S("target")),
		    SEND(SEL)(button, S("action")));
	return ok;
}

/* what a click changes in the cell and the picture that it has tell the kind of a button apart */
static int is_kind(const char *creator, int highlights, int shows, const char *picture)
{
	id cell = SEND(id)(made(creator, string("Title")), S("cell"));
	id image = SEND(id)(cell, S("image")), name = image ? SEND(id)(image, S("name")) : 0;
	const char *seen = name ? SEND(const char *)(name, S("UTF8String")) : "none";
	int got_highlights = SEND(int)(cell, S("highlightsBy")), got_shows = SEND(int)(cell, S("showsStateBy"));
	if (got_highlights == highlights && got_shows == shows && strcmp(seen, picture) == 0)
		return 1;
	printf("BUTTON-CREATORS highlights=%d shows=%d image=%s want %d %d %s\n", got_highlights, got_shows, seen, highlights,
	    shows, picture);
	return 0;
}

static int is_rounded(void)
{
	id button = made("buttonWithTitle:target:action:", string("Title"));
	return SEND(unsigned long)(button, S("bezelStyle")) == RoundedBezelStyle && SEND(signed char)(button, S("isBordered"));
}

static int fits_its_title(const char *creator)
{
	Rect small = SEND_RECT(made(creator, string("I")), "frame");
	Rect large = SEND_RECT(made(creator, string("A title that is a good deal longer")), "frame");
	if (small.w > 0 && small.h > 0 && large.w > small.w + 50 && large.h == small.h)
		return 1;
	printf("BUTTON-CREATORS small=%.1fx%.1f large=%.1fx%.1f\n", small.w, small.h, large.w, large.h);
	return 0;
}

static int state_turns(const char *creator)
{
	id button = made(creator, string("Title"));
	long before = SEND(long)(button, S("state"));
	SEND(void, long)(button, S("setState:"), 1);
	return before == 0 && SEND(long)(button, S("state")) == 1;
}

static int nil_title(const char *creator)
{
	id title = SEND(id)(made(creator, 0), S("title"));
	return title && SEND(unsigned long)(title, S("length")) == 0;
}

int main(void)
{
	static const char check[] = "checkboxWithTitle:target:action:", radio[] = "radioButtonWithTitle:target:action:",
	    push[] = "buttonWithTitle:target:action:";
	signal(SIGALRM, on_hang);
	alarm(40);
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	void (*set_handler)(void (*)(id)) = need(foundation, "NSSetUncaughtExceptionHandler");
	pool_push();
	set_handler(raised);
	if (!C("NSButton"))
		die("NSButton is missing");

	CASE("a-check-box-is-ready", is_ready(check));
	CASE("a-radio-button-is-ready", is_ready(radio));
	CASE("a-push-button-is-ready", is_ready(push));
	CASE("a-check-box-is-a-check-box", is_kind(check, ContentsCellMask, ContentsCellMask, "NSSwitch"));
	CASE("a-radio-button-is-a-radio-button", is_kind(radio, ContentsCellMask, ContentsCellMask, "NSRadioButton"));
	CASE("a-push-button-is-pushed-in", is_kind(push, PushInCellMask | ChangeGrayCellMask, 0, "none"));
	CASE("a-push-button-has-a-round-bezel", is_rounded());
	CASE("a-check-box-fits-its-title", fits_its_title(check));
	CASE("a-radio-button-fits-its-title", fits_its_title(radio));
	CASE("a-push-button-fits-its-title", fits_its_title(push));
	CASE("a-check-box-starts-off-and-turns-on", state_turns(check));
	CASE("a-radio-button-starts-off-and-turns-on", state_turns(radio));
	CASE("a-button-with-no-title-has-an-empty-one", nil_title(check) && nil_title(radio) && nil_title(push));

	if (failed)
		printf("PROBE-FAIL button-creators-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK button-creators-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
