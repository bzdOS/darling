/* appkit-spell-language-probe: NSSpellChecker's preferred languages and setLanguage:.
 * The guest has no spell engine, so the probe answers availableLanguages itself: the user's preferred languages and
 * one language that is not preferred. The preferred list is the preferred languages that are available, never nil;
 * setLanguage: takes any available language and refuses one that is not.
 * Prints "SPELL <case> ok" / "PROBE-FAIL appkit-spell-language: <case>", then PROBE-OK/PROBE-FAIL; exit 0/1. */
#include <dlfcn.h>
#include <stdio.h>

typedef void *id;
typedef void *SEL;
typedef signed char BOOL;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*replaceMethod)(id, SEL, void *, const char *);
#define C(name) getClass(name)
#define S(name) selector(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static void check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("SPELL %s ok\n", name);
	} else {
		failed++;
		printf("PROBE-FAIL appkit-spell-language: %s\n", name);
	}
	fflush(stdout);
}

static id nsstr(const char *s)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

static id available;
static id availableLanguages(id self, SEL cmd)
{
	(void)self;
	(void)cmd;
	return available;
}

static int language_is(id checker, id wanted)
{
	id language = SEND(id)(checker, S("language"));

	return language && SEND(BOOL, id)(language, S("isEqualToString:"), wanted);
}

int main(void)
{
	id checker, preferred, got, other, unknown;

	if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW | RTLD_GLOBAL)) {
		printf("PROBE-FAIL appkit-spell-language: dlopen AppKit: %s\n", dlerror());
		return 1;
	}
	msg = dlsym(RTLD_DEFAULT, "objc_msgSend");
	getClass = (id (*)(const char *))dlsym(RTLD_DEFAULT, "objc_getClass");
	selector = (SEL (*)(const char *))dlsym(RTLD_DEFAULT, "sel_registerName");
	replaceMethod = (void *(*)(id, SEL, void *, const char *))dlsym(RTLD_DEFAULT, "class_replaceMethod");
	if (!msg || !getClass || !selector || !replaceMethod) {
		printf("PROBE-FAIL appkit-spell-language: runtime symbols\n");
		return 1;
	}
	if (!C("NSSpellChecker")) {
		printf("PROBE-FAIL appkit-spell-language: NSSpellChecker class\n");
		return 1;
	}
	SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));

	preferred = SEND(id)(C("NSLocale"), S("preferredLanguages"));
	if (!preferred)
		preferred = SEND(id)(C("NSArray"), S("array"));
	other = nsstr("xx-probe");
	available = SEND(id, id)(C("NSMutableArray"), S("arrayWithArray:"), preferred);
	SEND(void, id)(available, S("addObject:"), other);
	SEND(id)(available, S("retain"));
	/* before the first question: the checker keeps the preferred list it built */
	replaceMethod(C("NSSpellChecker"), S("availableLanguages"), (void *)availableLanguages, "@@:");

	checker = SEND(id)(C("NSSpellChecker"), S("sharedSpellChecker"));
	if (!checker) {
		printf("PROBE-FAIL appkit-spell-language: sharedSpellChecker\n");
		return 1;
	}
	printf("SPELL preferred languages of the user: %lu\n", SEND(unsigned long)(preferred, S("count")));

	got = SEND(id)(checker, S("userPreferredLanguages"));
	check("preferred-languages-not-nil", got && SEND(BOOL, id)(got, S("isEqualToArray:"), preferred));

	check("set-available-language-readback",
		SEND(BOOL, id)(checker, S("setLanguage:"), other) && language_is(checker, other));

	unknown = nsstr("xx-none");
	check("invalid-language-rejected-and-unchanged",
		!SEND(BOOL, id)(checker, S("setLanguage:"), unknown) && language_is(checker, other));

	if (failed) {
		printf("PROBE-FAIL appkit-spell-language: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK appkit-spell-language: %d cases\n", total);
	return 0;
}
