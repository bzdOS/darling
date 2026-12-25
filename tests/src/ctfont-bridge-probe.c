/* ctfont-bridge-probe: CTFont from CoreText answers the NSFont selectors Chromium reads, owns its inner dictionary,
 * compares and hashes by that dictionary, has the CTFont type ID, and works as an NSAttributedString font and a
 * CFDictionary key; the descriptor dictionary answers -symbolicTraits, -fontAttributes and -objectForKey:.
 * A font can be released by its only owner, an NSFont without a CTFont can be released, the getters answer
 * autoreleased objects, and AppKit's glyph advances and positions are those of the CTFont.
 * One line per check "CTFB <name> ok|BAD <detail>", then "PROBE-OK ctfont-bridge-probe: N cases" or
 * "PROBE-FAIL ctfont-bridge-probe: <failed case names>".
 * START_CT_BRIDGE_PROBE
 * MODULE: tests/src/ctfont-bridge-probe.c
 * PURPOSE: CTFont was a CFDictionary and answered -ascender, -descender, -capHeight and -leading with
 *   OBJC-FWD-MISS / zero, so Chromium computed a line height of 0.
 * INTERFACE: sh build-freebsd/guest-probe.sh ctfont-bridge-probe 60
 * CONTRACT: metric checks compare the ObjC accessors with CTFontGetAscent and friends; an NSFont without the
 *   -_ctFontBridge marker fails bridge-ready, and the raw-dictionary fallback is then checked instead.
 * END_CT_BRIDGE_PROBE */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef const void *Ref;
typedef long CFIndex;
typedef struct { long location, length; } Range;
#define UTF8 0x08000100
#define S(x) sel_registerName(x)

#define SYMBOLS(F) \
	F(void *, objc_getClass, (const char *)) \
	F(void *, object_getClass, (void *)) \
	F(void *, sel_registerName, (const char *)) \
	F(void *, class_createInstance, (void *, unsigned long)) \
	F(unsigned long, class_getInstanceSize, (void *)) \
	F(void *, class_replaceMethod, (void *, void *, void *, const char *)) \
	F(unsigned char, CTFontGetGlyphsForCharacters, (Ref, const unsigned short *, unsigned short *, CFIndex)) \
	F(double, CTFontGetAdvancesForGlyphs, (Ref, int, const unsigned short *, void *, CFIndex)) \
	F(void *, objc_msgSend, (void *, void *, ...)) \
	F(int, class_respondsToSelector, (void *, void *)) \
	F(Ref, CFStringCreateWithCString, (Ref, const char *, unsigned)) \
	F(unsigned char, CFStringGetCString, (Ref, char *, long, unsigned)) \
	F(unsigned long, CFGetTypeID, (Ref)) \
	F(unsigned long, CFDictionaryGetTypeID, (void)) \
	F(unsigned long, CFStringGetTypeID, (void)) \
	F(unsigned long, CTFontGetTypeID, (void)) \
	F(unsigned long, CFHash, (Ref)) \
	F(unsigned long, CFGetRetainCount, (Ref)) \
	F(unsigned char, CFEqual, (Ref, Ref)) \
	F(Ref, CFRetain, (Ref)) \
	F(void, CFRelease, (Ref)) \
	F(Ref, CFDictionaryCreateMutable, (Ref, long, const void *, const void *)) \
	F(void, CFDictionarySetValue, (Ref, Ref, Ref)) \
	F(Ref, CFDictionaryGetValue, (Ref, Ref)) \
	F(Ref, CTFontCreateWithName, (Ref, double, const void *)) \
	F(Ref, CTFontCreateWithFontDescriptor, (Ref, double, const void *)) \
	F(Ref, CTFontCreateWithGraphicsFont, (Ref, double, const void *, Ref)) \
	F(Ref, CTFontCreateCopyWithAttributes, (Ref, double, const void *, Ref)) \
	F(Ref, CTFontCreateForString, (Ref, Ref, Range)) \
	F(Ref, CTFontCopyFontDescriptor, (Ref)) \
	F(Ref, CTFontCopyGraphicsFont, (Ref, Ref *)) \
	F(Ref, CTFontCopyPostScriptName, (Ref)) \
	F(double, CTFontGetAscent, (Ref)) \
	F(double, CTFontGetDescent, (Ref)) \
	F(double, CTFontGetCapHeight, (Ref)) \
	F(double, CTFontGetLeading, (Ref)) \
	F(double, CTFontGetSize, (Ref))

#define DECLARE(ret, name, args) static ret (*name) args;
SYMBOLS(DECLARE)

static int cases, ready;
static char failed[1024];

static void check(const char *name, int ok, const char *detail)
{
	cases++;
	if (!ok && strlen(failed) + strlen(name) + 2 < sizeof failed) {
		if (failed[0]) strcat(failed, ",");
		strcat(failed, name);
	}
	printf("CTFB %s %s%s%s\n", name, ok ? "ok" : "BAD", detail && *detail ? " " : "", detail ? detail : "");
	fflush(stdout);
}

static int load_symbols(void)
{
	static const char *const images[] = {
		"/usr/lib/CoreTextExtras.dylib",
		"/usr/lib/AppKitExtras.dylib",
		"/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
		"/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics",
		"/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText",
		"/System/Library/Frameworks/AppKit.framework/Versions/A/AppKit",
		"/System/Library/Frameworks/Foundation.framework/Versions/A/Foundation",
	};
	unsigned i;
	for (i = 0; i < sizeof images / sizeof images[0]; i++)
		dlopen(images[i], RTLD_NOW | RTLD_GLOBAL);
#define LOAD(ret, name, args) \
	name = dlsym(RTLD_DEFAULT, #name); \
	if (!name) { printf("PROBE-FAIL ctfont-bridge-probe: no symbol %s\n", #name); return 0; }
	SYMBOLS(LOAD)
	return 1;
}

static int same(double a, double b) { return a == b || (a - b < 0.01 && b - a < 0.01); }
static double dmsg(Ref o, const char *sel)
{
	return ((double (*)(Ref, void *))objc_msgSend)(o, S(sel));
}
static Ref omsg(Ref o, const char *sel)
{
	return ((Ref (*)(Ref, void *))objc_msgSend)(o, S(sel));
}
static Ref omsg1(Ref o, const char *sel, Ref a)
{
	return ((Ref (*)(Ref, void *, Ref))objc_msgSend)(o, S(sel), a);
}

/* the five NSFont metric accessors plus -pointSize and -fontName against the CTFont* functions behind them */
static void metrics_case(const char *tag, Ref f)
{
	char dt[192];
	int ok;
	if (!f) { check(tag, 0, "NULL"); return; }
	snprintf(dt, sizeof dt, "a=%g d=%g cap=%g lead=%g size=%g",
		CTFontGetAscent(f), CTFontGetDescent(f), CTFontGetCapHeight(f), CTFontGetLeading(f), CTFontGetSize(f));
	if (!ready) {
		check(tag, CTFontGetAscent(f) > 0 && CTFontGetDescent(f) > 0 && CTFontGetCapHeight(f) > 0
			&& CTFontGetLeading(f) >= 0 && CTFontGetSize(f) > 0, dt);
		return;
	}
	ok = same(dmsg(f, "ascender"), CTFontGetAscent(f)) && dmsg(f, "ascender") > 0
	  && same(dmsg(f, "descender"), -CTFontGetDescent(f)) && dmsg(f, "descender") < 0
	  && same(dmsg(f, "capHeight"), CTFontGetCapHeight(f)) && dmsg(f, "capHeight") > 0
	  && same(dmsg(f, "leading"), CTFontGetLeading(f)) && dmsg(f, "leading") >= 0
	  && same(dmsg(f, "pointSize"), CTFontGetSize(f)) && dmsg(f, "pointSize") > 0;
	check(tag, ok, dt);
	{
		Ref font_name = omsg(f, "fontName");
		char b[128];
		int good = font_name && CFGetTypeID(font_name) == CFStringGetTypeID()
			&& CFStringGetCString(font_name, b, sizeof b, UTF8) && b[0];
		if (good) {
			Ref ps = CTFontCopyPostScriptName(f);
			good = ps && CFEqual(font_name, ps);
			if (ps) CFRelease(ps);
		}
		check("name-of-font", good, good ? "matches CTFontCopyPostScriptName" : "missing or different");
	}
}

static Ref new_pool(void)
{
	return omsg(omsg(objc_getClass("NSAutoreleasePool"), "alloc"), "init");
}

/* START_CT_BRIDGE_LIFETIME */
static Ref watched_font, watched_dict;
static int dict_at_dealloc = -1; /* 1 allocated, 0 freed, -1 not asked */
static unsigned long (*size_of_block)(const void *);
static double (*point_size)(Ref, void *);

/* -pointSize as -dealloc asks it: is the dictionary of the font still allocated? */
static double watch_point_size(Ref self, void *cmd)
{
	if (self == watched_font)
		dict_at_dealloc = size_of_block(watched_dict) != 0;
	return point_size(self, cmd);
}

static void lifetime_cases(void *nsfont, Ref name)
{
	Ref pool, font, next, ps, d, canary, bare;
	char dt[192];
	int i, ok, measured;

	/* -[NSFont dealloc] takes the font out of its cache by name and size: it needs its CTFont until then */
	if (ready) {
		pool = new_pool();
		font = CTFontCreateWithName(name, 15.0, 0);
		size_of_block = (unsigned long (*)(const void *))dlsym(RTLD_DEFAULT, "malloc_size");
		watched_font = font;
		watched_dict = font ? omsg(font, "_ctFontBridge") : 0;
		measured = size_of_block && watched_dict && size_of_block(watched_dict) != 0;
		if (measured) {
			point_size = (double (*)(Ref, void *))class_replaceMethod(nsfont, S("pointSize"),
				(void *)watch_point_size, "d16@0:8");
			CFRelease(font);
			class_replaceMethod(nsfont, S("pointSize"), (void *)point_size, "d16@0:8");
		}
		snprintf(dt, sizeof dt, "measured=%d allocated=%d", measured, dict_at_dealloc);
		check("dictionary-outlives-dealloc", measured && dict_at_dealloc == 1, dt);
		omsg(pool, "drain");
	}

	/* fonts released by their only owner, one after another: the next one is alive */
	pool = new_pool();
	ok = 1;
	for (i = 0; i < 200; i++) {
		double size = 8.0 + i % 40;
		font = CTFontCreateWithName(name, size, 0);
		ok = ok && font && CTFontGetSize(font) == size && CTFontGetAscent(font) > 0;
		if (font) CFRelease(font);
	}
	next = CTFontCreateWithName(name, 17.0, 0);
	ps = next ? CTFontCopyPostScriptName(next) : 0;
	check("release-then-create", ok && ps && CTFontGetSize(next) == 17.0 && CTFontGetAscent(next) > 0,
		"200 fonts released, the next one answers");
	if (ps) CFRelease(ps);
	if (next) CFRelease(next);
	omsg(pool, "drain");

	if (!ready) return;

	/* -initWithCoder: releases the NSFont it was sent to, which has no CTFont: nothing behind it is its own.
	 * The canary stands for whatever follows the instance in memory. */
	pool = new_pool();
	canary = CFDictionaryCreateMutable(0, 0, dlsym(RTLD_DEFAULT, "kCFTypeDictionaryKeyCallBacks"),
		dlsym(RTLD_DEFAULT, "kCFTypeDictionaryValueCallBacks"));
	bare = class_createInstance(nsfont, sizeof(void *));
	if (bare) {
		*(Ref *)((char *)bare + class_getInstanceSize(nsfont)) = CFRetain(canary);
		omsg(bare, "release");
	}
	snprintf(dt, sizeof dt, "canary=%lu", CFGetRetainCount(canary));
	check("bare-nsfont-release", bare && CFGetRetainCount(canary) == 2, dt);
	for (i = 0; i < 100; i++)
		omsg(omsg(nsfont, "alloc"), "release");
	omsg(pool, "drain");

	/* a getter answers an autoreleased object: draining the pool leaves the reference taken here */
	pool = new_pool();
	font = CTFontCreateWithName(name, 15.0, 0);
	d = font ? omsg(font, "fontDescriptor") : 0;
	if (d) CFRetain(d);
	omsg(pool, "drain");
	snprintf(dt, sizeof dt, "descriptor=%lu", d ? CFGetRetainCount(d) : 0);
	check("getter-autoreleased", d && CFGetRetainCount(d) == 1, dt);
	if (d) CFRelease(d);
	if (font) CFRelease(font);
}
/* END_CT_BRIDGE_LIFETIME */

/* START_CT_BRIDGE_GLYPHS */
/* AppKit's typesetter measures text with -positionOfGlyph:precededByGlyph:isNominal: and -advancementForGlyph: */
static void glyph_case(Ref name)
{
	typedef struct { double x, y; } Pair;
	Ref pool = new_pool(), font = CTFontCreateWithName(name, 16.0, 0);
	unsigned short letter = 'A', glyph = 0;
	signed char nominal = 0;
	Pair want = { 0, 0 }, advance, at;
	char dt[192];

	CTFontGetGlyphsForCharacters(font, &letter, &glyph, 1);
	CTFontGetAdvancesForGlyphs(font, 0, &glyph, &want, 1);
	advance = ((Pair (*)(Ref, void *, unsigned long))objc_msgSend)(font, S("advancementForGlyph:"), glyph);
	at = ((Pair (*)(Ref, void *, unsigned long, unsigned long, signed char *))objc_msgSend)(font,
		S("positionOfGlyph:precededByGlyph:isNominal:"), 0UL, glyph, &nominal);
	snprintf(dt, sizeof dt, "glyph=%u want=%g advance=%g position=%g", glyph, want.x, advance.x, at.x);
	check("glyph-position", glyph && want.x > 0 && same(advance.x, want.x) && same(at.x, want.x)
		&& at.y == 0 && nominal == 1, dt);
	if (font) CFRelease(font);
	omsg(pool, "drain");
}
/* END_CT_BRIDGE_GLYPHS */

static void descriptor_case(Ref f)
{
	Ref d = ready ? omsg(f, "fontDescriptor") : CTFontCopyFontDescriptor(f);
	Ref key = CFStringCreateWithCString(0, "NSCTFontTraitsAttribute", UTF8);
	Ref by_key = d ? omsg1(d, "objectForKey:", key) : 0;
	check("font-descriptor", d && CFGetTypeID(d) == CFDictionaryGetTypeID()
		&& class_respondsToSelector(object_getClass((void *)d), S("symbolicTraits"))
		&& class_respondsToSelector(object_getClass((void *)d), S("fontAttributes"))
		&& omsg(d, "fontAttributes") == d && by_key != 0,
		"answers symbolicTraits, fontAttributes and objectForKey:");
	if (key) CFRelease(key);
	if (!ready && d) CFRelease(d);
}

int main(void)
{
	void *nsfont;
	Ref name, desc, gfont, f, f1, f2, other, inner, attrs, str, at, back, dict, value;
	char dt[192];
	int i;

	if (!load_symbols()) return 1;
	nsfont = objc_getClass("NSFont");
	ready = nsfont && class_respondsToSelector(nsfont, S("_ctFontBridge"));
	printf("CTFB bridge %s class=%s\n", ready ? "ready" : "absent", nsfont ? "NSFont" : "none");
	fflush(stdout);

	name = CFStringCreateWithCString(0, "Helvetica", UTF8);
	f = CTFontCreateWithName(name, 16.0, 0);
	check("bridge-ready", ready, ready ? "NSFont ready" : "dictionary fallback");
	check("class-of-creation", f && (ready ? object_getClass((void *)f) == nsfont
		: CFGetTypeID(f) == CFDictionaryGetTypeID()), ready ? "NSFont" : "CFDictionary");
	metrics_case("create-name-metrics", f);

	{
		Range r = { 0, 4 };
		Ref sub = CTFontCreateForString(f, name, r);
		metrics_case("create-for-string-metrics", sub);
		if (sub != f) CFRelease(sub);
	}
	desc = CTFontCopyFontDescriptor(f);
	{
		Ref made = CTFontCreateWithFontDescriptor(desc, 18.0, 0);
		metrics_case("create-with-descriptor-metrics", made);
		if (made != f) CFRelease(made);
	}
	if (desc) CFRelease(desc);
	{
		Ref copied = CTFontCreateCopyWithAttributes(f, 20.0, 0, 0);
		metrics_case("create-copy-attributes-metrics", copied);
		if (copied != f) CFRelease(copied);
	}
	gfont = CTFontCopyGraphicsFont(f, 0);
	{
		Ref graphic = CTFontCreateWithGraphicsFont(gfont, 14.0, 0, 0);
		metrics_case("create-with-graphics-font-metrics", graphic);
		if (graphic != f) CFRelease(graphic);
	}
	if (gfont) CFRelease(gfont);

	/* one wrap only: the bridge of a CTFont is the dictionary, not a second NSFont */
	check("no-double-wrap", !ready || (f && object_getClass((void *)omsg(f, "_ctFontBridge")) != nsfont
		&& CFGetTypeID(omsg(f, "_ctFontBridge")) == CFDictionaryGetTypeID()), "inner is CFDictionary");
	/* type identity for base::apple::CFCast<CTFontRef> */
	check("type-id", f && CFGetTypeID(f) == CTFontGetTypeID(), "CFGetTypeID == CTFontGetTypeID");

	/* equality and hash by the dictionary inside */
	f1 = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), 16.0, 0);
	f2 = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), 16.0, 0);
	other = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), 24.0, 0);
	check("equal-hash-same", f1 && f2 && CFEqual(f1, f2) && CFHash(f1) == CFHash(f2), "equal fonts hash alike");
	check("equal-hash-diff", f1 && other && !CFEqual(f1, other), "different size is not equal");
	if (f1) CFRelease(f1);
	if (f2) CFRelease(f2);
	if (other) CFRelease(other);

	/* ownership: CFRetain/CFRelease 1000 times on the wrapper must not change the inner dictionary's refcount;
	 * -dealloc must release its own reference (inner goes from 2 to 1 when the wrapper is released). */
	inner = ready ? omsg(f, "_ctFontBridge") : f;
	if (inner) CFRetain(inner);
	for (i = 0; i < 1000; i++) {
		CFRetain(f);
		CFRelease(f);
	}
	snprintf(dt, sizeof dt, "wrapper=%lu inner=%lu", CFGetRetainCount(f), inner ? CFGetRetainCount(inner) : 0);
	check("retain-release-1000", inner && CFGetRetainCount(f) == 1 && CFGetRetainCount(inner) == 2, dt);
	CFRelease(f);
	snprintf(dt, sizeof dt, "inner=%lu", inner ? CFGetRetainCount(inner) : 0);
	check("dealloc-releases-inner", inner && CFGetRetainCount(inner) == 1, dt);
	if (inner) CFRelease(inner);

	lifetime_cases(nsfont, name);
	if (ready) glyph_case(name);

	/* NSFont created by AppKit still answers the CTFont* functions through unwrap() */
	{
		Ref pool = omsg(omsg(objc_getClass("NSAutoreleasePool"), "alloc"), "init");
		Ref sys = ((Ref (*)(Ref, void *, double))objc_msgSend)(objc_getClass("NSFont"),
			S("systemFontOfSize:"), 16.0);
		snprintf(dt, sizeof dt, "ascent=%g size=%g", CTFontGetAscent(sys), CTFontGetSize(sys));
		check("nsfont-to-ct", sys && CTFontGetAscent(sys) > 0 && CTFontGetSize(sys) == 16.0
			&& CTFontCopyPostScriptName(sys), dt);
		((void (*)(Ref, void *))objc_msgSend)(pool, S("drain"));
	}

	/* NSFontAttributeName in NSAttributedString */
	{
		Ref pool = omsg(omsg(objc_getClass("NSAutoreleasePool"), "alloc"), "init");
		Ref *name_of_font = dlsym(RTLD_DEFAULT, "NSFontAttributeName");
		Ref key = name_of_font ? *name_of_font : 0;
		f = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), 16.0, 0);
		attrs = ((Ref (*)(Ref, void *, Ref, Ref))objc_msgSend)(objc_getClass("NSDictionary"),
			S("dictionaryWithObject:forKey:"), f, key);
		str = ((Ref (*)(Ref, void *, const char *))objc_msgSend)(objc_getClass("NSString"),
			S("stringWithUTF8String:"), "A");
		at = omsg(objc_getClass("NSAttributedString"), "alloc");
		at = ((Ref (*)(Ref, void *, Ref, Ref))objc_msgSend)(at, S("initWithString:attributes:"), str, attrs);
		back = at ? ((Ref (*)(Ref, void *, Ref, unsigned long, void *))objc_msgSend)(at,
			S("attribute:atIndex:effectiveRange:"), key, 0UL, (void *)0) : 0;
		check("nsfont-attr", key && back && CFEqual(back, f) && (!ready || dmsg(back, "ascender") > 0),
			"font round-trips through NSAttributedString");
		CFRelease(f);
		((void (*)(Ref, void *))objc_msgSend)(pool, S("drain"));
	}

	/* CTFont as a CFDictionary key: hash and equality must find an equal but distinct font */
	f1 = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), 16.0, 0);
	f2 = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), 16.0, 0);
	other = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), 24.0, 0);
	value = CFStringCreateWithCString(0, "hit", UTF8);
	dict = CFDictionaryCreateMutable(0, 0, dlsym(RTLD_DEFAULT, "kCFTypeDictionaryKeyCallBacks"),
		dlsym(RTLD_DEFAULT, "kCFTypeDictionaryValueCallBacks"));
	CFDictionarySetValue(dict, f1, value);
	check("cf-dict-key", CFDictionaryGetValue(dict, f2) == value && !CFDictionaryGetValue(dict, other),
		"equal key found, different key absent");
	CFRelease(dict);
	CFRelease(value);
	CFRelease(f1);
	CFRelease(f2);
	CFRelease(other);

	/* fontDescriptor is a dictionary with -symbolicTraits (fontdesc.c), -fontAttributes and -objectForKey: */
	f = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), 16.0, 0);
	descriptor_case(f);
	CFRelease(f);

	if (failed[0]) printf("PROBE-FAIL ctfont-bridge-probe: %s\n", failed);
	else printf("PROBE-OK ctfont-bridge-probe: %d cases\n", cases);
	fflush(stdout);
	return failed[0] ? 1 : 0;
}
