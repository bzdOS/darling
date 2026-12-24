/* appkit-spell-language-probe: NSSpellChecker preferred languages and setLanguage:.
 * Windowless AppKit: NSSpellChecker is reached through objc_msgSend, no panel, no engine UI.
 * Prints "SPELL <case> ok|FAIL"; with no spell engines (availableLanguages empty) the
 * set/read cases print a skip fact instead of OK. Final PROBE-OK / PROBE-SKIP / PROBE-FAIL.
 * Red half: the old code shadows the static userPreferredLanguages with a local, so
 * -userPreferredLanguages returns nil and -setLanguage: gates on nil and never assigns
 * _language; the not-nil and read-back cases fail on the unpatched tree. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *id;
typedef void *SEL;
typedef signed char BOOL;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define C(name) getClass(name)
#define S(name) selector(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total, skipped;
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
	static id nsstring = 0;
	if (!nsstring)
		nsstring = getClass("NSString");
	return SEND(id, const char *)(nsstring, S("stringWithUTF8String:"), s);
}

int main(void)
{
	void *rt;
	id cls, checker, upl, avail, lang, cur, invalid;
	unsigned long n;

	dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW | RTLD_GLOBAL);
	rt = dlopen(0, RTLD_NOW | RTLD_GLOBAL);
	if (!rt) { printf("PROBE-FAIL appkit-spell-language: dlopen runtime\n"); return 1; }
	msg = dlsym(rt, "objc_msgSend");
	getClass = (id (*)(const char *))dlsym(rt, "objc_getClass");
	selector = (SEL (*)(const char *))dlsym(rt, "sel_registerName");
	if (!msg || !getClass || !selector) {
		printf("PROBE-FAIL appkit-spell-language: runtime symbols\n");
		return 1;
	}

	cls = C("NSSpellChecker");
	if (!cls) { printf("PROBE-FAIL appkit-spell-language: NSSpellChecker class\n"); return 1; }
	checker = SEND(id)(cls, S("sharedSpellChecker"));
	if (!checker) { printf("PROBE-FAIL appkit-spell-language: sharedSpellChecker\n"); return 1; }

	/* 1. preferred languages: the static is populated, not shadowed to nil */
	upl = SEND(id)(checker, S("userPreferredLanguages"));
	check("preferred-languages-not-nil", upl != 0);

	/* 2. available languages drive setLanguage:; with no engines, skip the set/read cases */
	avail = SEND(id)(checker, S("availableLanguages"));
	n = avail ? SEND(unsigned long)(avail, S("count")) : 0;
	if (n == 0) {
		skipped = 1;
		printf("SPELL no-engines: availableLanguages empty; setLanguage/read-back cases skipped\n");
		if (failed) {
			printf("PROBE-FAIL appkit-spell-language: %d of %d cases\n", failed, total);
			return 1;
		}
		printf("PROBE-SKIP appkit-spell-language: %d ok; set/read skipped (no spell engines)\n", total);
		return 0;
	}

	lang = SEND(id)(avail, S("firstObject"));
	{
		BOOL setOk = SEND(BOOL, id)(checker, S("setLanguage:"), lang);
		cur = SEND(id)(checker, S("language"));
		BOOL same = cur ? SEND(BOOL, id)(cur, S("isEqualToString:"), lang) : 0;
		check("set-available-language-readback", setOk == 1 && same == 1);
	}

	invalid = nsstr("xx-none");
	{
		BOOL rejected = SEND(BOOL, id)(checker, S("setLanguage:"), invalid);
		cur = SEND(id)(checker, S("language"));
		BOOL unchanged = cur ? SEND(BOOL, id)(cur, S("isEqualToString:"), lang) : 0;
		check("invalid-language-rejected-and-unchanged", rejected == 0 && unchanged == 1);
	}

	if (failed) {
		printf("PROBE-FAIL appkit-spell-language: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK appkit-spell-language: %d cases\n", total);
	return 0;
}
