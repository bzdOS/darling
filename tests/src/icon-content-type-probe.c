/* icon-content-type-probe.c - NSWorkspace file icons by content type, the way downloads ask.
 *
 * START_AI_HEADER
 * MODULE: tests/src/icon-content-type-probe.c
 * PURPOSE: iconForContentType: gives a non-nil NSImage for declared content types, and an unknown
 *   type is answered with a generic icon rather than an exception reaching the caller; this is the
 *   icon call of a finished download and of the downloads list.
 * INTERFACE: sh build-freebsd/guest-probe.sh icon-content-type-probe 60
 *   ICONCT <case> ok|BAD
 *   PROBE-OK icon-content-type-probe
 *   PROBE-FAIL icon-content-type-probe <n> bad
 * The only link dependency is libSystem; AppKit, UniformTypeIdentifiers and objc are loaded at
 * run time.
 * END_AI_HEADER */
#include <dlfcn.h>
#include <stdio.h>

typedef void *id;
typedef void *SEL;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);

#define FW "/System/Library/Frameworks/"
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)
#define S(name) selector(name)
#define C(name) getClass(name)

static int failures;

static void say(const char *what, int ok)
{
	printf("ICONCT %-28s %s\n", what, ok ? "ok" : "BAD");
	fflush(stdout);
	if (!ok)
		failures++;
}

static id str(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static int load(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	void *types = dlopen(FW "UniformTypeIdentifiers.framework/Versions/A/UniformTypeIdentifiers",
	    RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit || !types)
		return 0;
	msg = dlsym(objc, "objc_msgSend");
	getClass = (id (*)(const char *))dlsym(objc, "objc_getClass");
	selector = (SEL (*)(const char *))dlsym(objc, "sel_registerName");
	pool_push = (void *(*)(void))dlsym(objc, "objc_autoreleasePoolPush");
	pool_pop = (void (*)(void *))dlsym(objc, "objc_autoreleasePoolPop");
	return msg && getClass && selector && pool_push;
}

/* START_ICON_CONTENT_TYPE_PROBE */
int main(void)
{
	if (!load()) {
		printf("PROBE-FAIL icon-content-type-probe: cannot load AppKit/UniformTypeIdentifiers\n");
		return 1;
	}

	void *pool = pool_push();
	id workspace = SEND(id)(C("NSWorkspace"), S("sharedWorkspace"));
	say("shared-workspace", workspace != 0);

	/* declared content types a download or a file list asks about: a real image comes back */
	static const char *const known[] = { "public.png", "public.html" };
	for (unsigned long i = 0; i < sizeof known / sizeof known[0]; i++) {
		id type = SEND(id, id)(C("UTType"), S("typeWithIdentifier:"), str(known[i]));
		id icon = type ? SEND(id, id)(workspace, S("iconForContentType:"), type) : 0;
		id reps = icon ? SEND(id)(icon, S("representations")) : 0;
		unsigned long count = reps ? SEND(unsigned long)(reps, S("count")) : 0;
		say(known[i], icon != 0 && count > 0);
	}

	/* an extension no declaration names is a dynamic type: a generic icon, never an exception */
	id dynamic = SEND(id, id)(C("UTType"), S("typeWithFilenameExtension:"), str("zzq42"));
	id unknown_icon = dynamic ? SEND(id, id)(workspace, S("iconForContentType:"), dynamic) : 0;
	say("unknown-type-no-throw", unknown_icon != 0);

	pool_pop(pool);

	if (failures == 0) {
		printf("PROBE-OK icon-content-type-probe\n");
		return 0;
	}
	printf("PROBE-FAIL icon-content-type-probe %d bad\n", failures);
	return 1;
}
/* END_ICON_CONTENT_TYPE_PROBE */
