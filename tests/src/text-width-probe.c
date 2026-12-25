/* text-width-probe: string widths measured by -sizeWithAttributes: must equal the sum of the glyph
 * advancements of the font, grow with the string, depend on the font and size, and stay correct across
 * repeated, interleaved and mutated queries. No window and no compositor are needed: only Foundation,
 * AppKit and CoreText. Every case prints the measured width and the expected sum of advancements.
 *
 * START_TEXT_WIDTH_PROBE
 * MODULE: tests/src/text-width-probe.c
 * PURPOSE: -sizeWithAttributes: returned 0 width for the menu and system fonts and a stale width from
 *   the string drawer cache for other fonts, so menu strip items were drawn on top of one another.
 * INTERFACE: sh build-freebsd/guest-probe.sh text-width-probe 60
 * CONTRACT: the NSGlyph arrays are NSUInteger (64 bit), the expected width is the sum of
 *   -getAdvancements:forGlyphs:count: of the same font, and the drawer cache keys copy their inputs.
 *   NSControlGlyph (0xFFFFFF) is wider than CGGlyph and is filtered in NSFont before narrowing;
 *   NSNullGlyph is glyph 0, the face's .notdef, and keeps its own advance and drawing.
 * END_TEXT_WIDTH_PROBE */
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UTF8 0x08000100
#define S(x) sel_registerName(x)
#define NSNullGlyph 0UL
#define NSControlGlyph 0xFFFFFFUL

typedef const void *Ref;
typedef unsigned short UniChar;
typedef unsigned long NSGlyph;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { double x, y, w, h; } Rect;

typedef struct { long location, length; } CFRange;

static void *(*msg)(Ref, void *, ...);
static void *(*msg_stret)(void *, Ref, void *, ...);
static void *(*getClass)(const char *);
static void *(*sel_registerName)(const char *);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static Ref (*ctForStringWithLanguage)(Ref, Ref, CFRange, Ref);
static unsigned long (*ctFallbackSelections)(void);

static int cases, failed;
static char bad_names[2048];
static Ref font_key;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL text-width-probe: %s%s%s\n", what, why ? ": " : "", why ? why : "");
	fflush(stdout);
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static int load(void)
{
	static const char *const images[] = {
		"/usr/lib/CoreTextExtras.dylib",
		"/usr/lib/AppKitExtras.dylib",
		"/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
		"/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics",
		"/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText",
		"/System/Library/Frameworks/Foundation.framework/Versions/A/Foundation",
		"/System/Library/Frameworks/AppKit.framework/Versions/A/AppKit",
	};
	void *objc;
	Ref *key;
	unsigned i;

	for (i = 0; i < sizeof images / sizeof images[0]; i++)
		dlopen(images[i], RTLD_NOW | RTLD_GLOBAL);
	objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	if (!objc)
		die("libobjc.A.dylib");
	msg = need(objc, "objc_msgSend");
	msg_stret = need(objc, "objc_msgSend_stret");
	getClass = need(objc, "objc_getClass");
	sel_registerName = need(objc, "sel_registerName");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	ctForStringWithLanguage = need(RTLD_DEFAULT, "CTFontCreateForStringWithLanguage");
	ctFallbackSelections = need(RTLD_DEFAULT, "CTFontAppKitFallbackSelections");
	key = dlsym(RTLD_DEFAULT, "NSFontAttributeName");
	font_key = key ? *key : 0;
	return font_key != 0 && getClass("NSFont") != 0 && getClass("NSString") != 0;
}

static Ref str_utf8(const char *s)
{
	return ((Ref (*)(Ref, void *, const char *))msg)(getClass("NSString"), S("stringWithUTF8String:"), s);
}

static Ref str_chars(const UniChar *chars, unsigned long length)
{
	return ((Ref (*)(Ref, void *, const UniChar *, unsigned long))msg)(getClass("NSString"),
	    S("stringWithCharacters:length:"), chars, length);
}

static Ref make_font(const char *sel, double size)
{
	return ((Ref (*)(Ref, void *, double))msg)(getClass("NSFont"), S(sel), size);
}

static Ref attrs_for(Ref font)
{
	return ((Ref (*)(Ref, void *, Ref, Ref))msg)(getClass("NSDictionary"),
	    S("dictionaryWithObject:forKey:"), font, font_key);
}

static Size size_with_attrs(Ref s, Ref attrs)
{
	return ((Size (*)(Ref, void *, Ref))msg)(s, S("sizeWithAttributes:"), attrs);
}

static Size attributed_size(Ref a)
{
	return ((Size (*)(Ref, void *))msg)(a, S("size"));
}

static Rect bounding_rect(Ref s, Size limit, unsigned long options, Ref attrs)
{
	Rect r = { 0, 0, 0, 0 };
	((void (*)(Rect *, Ref, void *, Size, unsigned long, Ref))msg_stret)(&r, s,
	    S("boundingRectWithSize:options:attributes:"), limit, options, attrs);
	return r;
}

static const UniChar *utf16(const char *utf8, unsigned long *len)
{
	static UniChar buf[256];
	unsigned long i = 0;
	const unsigned char *p = (const unsigned char *)utf8;

	while (*p && i + 1 < (unsigned long)(sizeof buf / sizeof buf[0])) {
		if (*p < 0x80) {
			buf[i++] = *p++;
		} else if ((*p & 0xE0) == 0xC0 && p[1]) {
			buf[i++] = (UniChar)(((p[0] & 0x1F) << 6) | (p[1] & 0x3F));
			p += 2;
		} else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
			buf[i++] = (UniChar)(((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F));
			p += 3;
		} else {
			buf[i++] = '?';
			p++;
		}
	}
	buf[i] = 0;
	*len = i;
	return buf;
}

static void check(const char *name, int ok, const char *detail)
{
	cases++;
	if (!ok) {
		failed++;
		if (strlen(bad_names) + strlen(name) + 2 < sizeof bad_names) {
			if (bad_names[0])
				strcat(bad_names, ",");
			strcat(bad_names, name);
		}
	}
	printf("TEXTW %s %s%s%s\n", name, ok ? "ok" : "FAIL", detail && *detail ? " " : "", detail ? detail : "");
	fflush(stdout);
}

/* expected width is the sum of -getAdvancements:forGlyphs:count: for the same characters */
static double expected_width(Ref font, const UniChar *chars, unsigned long n)
{
	NSGlyph glyphs[256];
	Size advances[256];
	double total = 0;
	unsigned long i;

	if (n > 256)
		return -1;
	((unsigned long (*)(Ref, void *, NSGlyph *, const UniChar *, unsigned long))msg)(font,
	    S("getGlyphs:forCharacters:length:"), glyphs, chars, n);
	((void (*)(Ref, void *, Size *, const NSGlyph *, unsigned long))msg)(font,
	    S("getAdvancements:forGlyphs:count:"), advances, glyphs, n);
	for (i = 0; i < n; i++)
		total += advances[i].w;
	return total;
}

static double expected_ascii(Ref font, const char *text, unsigned long n)
{
	UniChar chars[256];
	unsigned long i;

	if (n > 256)
		return -1;
	for (i = 0; i < n; i++)
		chars[i] = (unsigned char)text[i];
	return expected_width(font, chars, n);
}

static void release_ref(Ref o)
{
	if (o)
		((void (*)(Ref, void *))msg)(o, S("release"));
}

static const UniChar cyrillic[] = { 0x0425, 0x0440, 0x043E, 0x043C, 0x0438, 0x0443, 0x043C };

static Ref fallback_for(Ref font, const UniChar *chars, unsigned long n)
{
	Ref s = str_chars(chars, n);
	CFRange range = { 0, (long) n };

	return ctForStringWithLanguage(font, s, range, 0);
}

#define BW 96
#define BH 32
static unsigned char bitmap[BW * BH * 4];

/* draw one string into a white bitmap and return its ink mask statistics */
static int draw_mask(const UniChar *chars, unsigned long len, Ref font,
                     unsigned char *mask, int *bbox_area)
{
	Ref cs = ((Ref (*)(Ref, void *, const char *))msg)(getClass("NSString"),
	    S("stringWithUTF8String:"), "NSDeviceRGBColorSpace");
	void *planes[1] = { bitmap };
	Ref rep = ((Ref (*)(Ref, void *, void **, long, long, long, long, long, long,
	            Ref, long, long))msg)(
	    ((Ref (*)(Ref, void *))msg)(getClass("NSBitmapImageRep"), S("alloc")),
	    S("initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bytesPerRow:bitsPerPixel:"),
	    planes, (long) BW, (long) BH, 8L, 4L, 1L, 0L, cs, (long)(BW * 4), 32L);
	Ref ctx, drawer, s, attrs, color;
	Rect rect = { 0, 0, BW, BH };
	int x, y, ink = 0, minx = BW, maxx = -1, miny = BH, maxy = -1;

	memset(mask, 0, BW * BH);
	if (!rep)
		return -1;
	memset(bitmap, 0xFF, sizeof bitmap);
	ctx = ((Ref (*)(Ref, void *, Ref))msg)(getClass("NSGraphicsContext"),
	    S("graphicsContextWithBitmapImageRep:"), rep);
	if (!ctx)
		return -1;
	((void (*)(Ref, void *))msg)(getClass("NSGraphicsContext"), S("saveGraphicsState"));
	((void (*)(Ref, void *, Ref))msg)(getClass("NSGraphicsContext"),
	    S("setCurrentContext:"), ctx);
	color = ((Ref (*)(Ref, void *, double, double, double, double))msg)(
	    getClass("NSColor"), S("colorWithCalibratedRed:green:blue:alpha:"), 0., 0., 0., 1.);
	((void (*)(Ref, void *))msg)(color, S("set"));
	s = str_chars(chars, len);
	attrs = attrs_for(font);
	drawer = ((Ref (*)(Ref, void *))msg)(getClass("NSStringDrawer"),
	    S("sharedStringDrawer"));
	((void (*)(Ref, void *, Ref, Ref, Rect))msg)(drawer,
	    S("drawString:withAttributes:inRect:"), s, attrs, rect);
	((void (*)(Ref, void *))msg)(getClass("NSGraphicsContext"),
	    S("restoreGraphicsState"));
	for (y = 0; y < BH; y++) {
		for (x = 0; x < BW; x++) {
			const unsigned char *p = bitmap + 4 * (y * BW + x);
			if (p[0] < 128 && p[1] < 128 && p[2] < 128) {
				mask[y * BW + x] = 1;
				ink++;
				if (x < minx) minx = x;
				if (x > maxx) maxx = x;
				if (y < miny) miny = y;
				if (y > maxy) maxy = y;
			}
		}
	}
	*bbox_area = (maxx >= minx && maxy >= miny) ?
	    (maxx - minx + 1) * (maxy - miny + 1) : 0;
	return ink;
}

static Point glyph_position(Ref font, NSGlyph current, NSGlyph previous, signed char *nominal)
{
	return ((Point (*)(Ref, void *, NSGlyph, NSGlyph, signed char *))msg)(font,
	    S("positionOfGlyph:precededByGlyph:isNominal:"), current, previous, nominal);
}

static Size glyph_advancement(Ref font, NSGlyph glyph)
{
	return ((Size (*)(Ref, void *, NSGlyph))msg)(font, S("advancementForGlyph:"), glyph);
}

static void glyph_advancements(Ref font, const NSGlyph *glyphs, Size *advances, unsigned long count)
{
	((void (*)(Ref, void *, Size *, const NSGlyph *, unsigned long))msg)(font,
	    S("getAdvancements:forGlyphs:count:"), advances, glyphs, count);
}

static Size measure(const char *name, const char *text, Ref font, int exact)
{
	Ref s, attrs;
	Size got;
	double want;
	const UniChar *chars;
	unsigned long ulen = 0;
	char dt[192];
	int ok;

	if (strcmp(text, "CYRILLIC") == 0) {
		chars = cyrillic;
		ulen = sizeof cyrillic / sizeof cyrillic[0];
		s = str_chars(chars, ulen);
		Ref fb = fallback_for(font, chars, ulen);
		want = fb ? expected_width(fb, chars, ulen) : -1;
		release_ref(fb);
	} else if (strcmp(text, "MIXED") == 0) {
		static const UniChar mixed[] = { 'C','h','r','o','m','i','u','m',' ',
		    0x0425, 0x0440, 0x043E, 0x043C, 0x0438, 0x0443, 0x043C };
		chars = mixed;
		ulen = sizeof mixed / sizeof mixed[0];
		s = str_chars(chars, ulen);
		Ref fb = fallback_for(font, cyrillic, sizeof cyrillic / sizeof cyrillic[0]);
		want = fb ? expected_ascii(font, "Chromium ", 9) +
		             expected_width(fb, cyrillic, sizeof cyrillic / sizeof cyrillic[0]) : -1;
		release_ref(fb);
	} else {
		chars = utf16(text, &ulen);
		s = str_chars(chars, ulen);
		want = expected_width(font, chars, ulen);
	}
	attrs = attrs_for(font);
	got = size_with_attrs(s, attrs);
	snprintf(dt, sizeof dt, "width=%.2f sum=%.2f height=%.2f", got.w, want, got.h);
	if (ulen == 0)
		ok = fabs(got.w) <= 1.0;
	else if (exact)
		ok = got.w > 0 && want > 0 && fabs(got.w - want) <= 1.0;
	else
		ok = got.w > 0;
	check(name, ok, dt);
	return got;
}

int main(void)
{
	void *pool;
	Ref menu, sys, label, user, title, bold, attrs;
	Size a, b, c, first_a, first_b;
	int i;

	if (!load()) {
		printf("PROBE-FAIL text-width-probe: fonts or NSFontAttributeName not available\n");
		return 1;
	}
	pool = pool_push();

	menu = make_font("menuFontOfSize:", 0.0);
	sys = make_font("systemFontOfSize:", 13.0);
	label = make_font("labelFontOfSize:", 0.0);
	user = make_font("userFontOfSize:", 0.0);
	title = make_font("titleBarFontOfSize:", 0.0);
	bold = make_font("boldSystemFontOfSize:", 13.0);
	if (!menu || !sys || !label || !user || !title || !bold) {
		printf("PROBE-FAIL text-width-probe: a system font is nil\n");
		return 1;
	}

	/* width from advancements for every UI font at 0 and 13 pt, including bold */
	static const struct { const char *tag; const char *sel; double sz; } fonts[] = {
		{ "menu-0", "menuFontOfSize:", 0.0 },
		{ "menu-13", "menuFontOfSize:", 13.0 },
		{ "system-0", "systemFontOfSize:", 0.0 },
		{ "system-13", "systemFontOfSize:", 13.0 },
		{ "label-0", "labelFontOfSize:", 0.0 },
		{ "label-13", "labelFontOfSize:", 13.0 },
		{ "user-0", "userFontOfSize:", 0.0 },
		{ "user-13", "userFontOfSize:", 13.0 },
		{ "titlebar-0", "titleBarFontOfSize:", 0.0 },
		{ "titlebar-13", "titleBarFontOfSize:", 13.0 },
		{ "bold-13", "boldSystemFontOfSize:", 13.0 },
	};
	for (i = 0; i < (int)(sizeof fonts / sizeof fonts[0]); i++) {
		char name[64];
		Ref f = make_font(fonts[i].sel, fonts[i].sz);
		snprintf(name, sizeof name, "sum-%s", fonts[i].tag);
		measure(name, "Chromium", f, 1);
	}

	/* growth with string length, and the same equality on a longer string */
	a = measure("growth-one", "C", menu, 1);
	b = measure("growth-word", "Chromium", menu, 1);
	c = measure("growth-double", "ChromiumChromium", menu, 1);
	{
		char dt[192];
		snprintf(dt, sizeof dt, "one=%.2f word=%.2f double=%.2f", a.w, b.w, c.w);
		check("grows-with-length", b.w > a.w + 1.0 && c.w > b.w + 1.0, dt);
	}

	/* different fonts and sizes back to back and interleaved: the cache must not alias them */
	attrs = attrs_for(menu);
	first_a = size_with_attrs(str_utf8("Chromium"), attrs);
	first_b = size_with_attrs(str_utf8("Chromium"), attrs_for(make_font("userFontOfSize:", 22.0)));
	{
		char dt[192];
		snprintf(dt, sizeof dt, "menu=%.2f user22=%.2f", first_a.w, first_b.w);
		check("distinct-fonts", fabs(first_a.w - first_b.w) > 1.0, dt);
	}
	{
		int ok = 1;
		char dt[192];
		for (i = 0; i < 4; i++) {
			Size ma = size_with_attrs(str_utf8("Chromium"), attrs);
			Size mb = size_with_attrs(str_utf8("Chromium"), attrs_for(make_font("userFontOfSize:", 22.0)));
			if (fabs(ma.w - first_a.w) > 1.0 || fabs(mb.w - first_b.w) > 1.0)
				ok = 0;
		}
		snprintf(dt, sizeof dt, "menu=%.2f user22=%.2f", first_a.w, first_b.w);
		check("interleaved-cache", ok, dt);
	}

	/* a mutable string changed after the measurement must not reuse the old width */
	{
		Ref mut = ((Ref (*)(Ref, void *))msg)(getClass("NSMutableString"), S("alloc"));
		mut = ((Ref (*)(Ref, void *, const char *))msg)(mut, S("initWithUTF8String:"), "Chromium");
		Size short_w = size_with_attrs(mut, attrs);
		((void (*)(Ref, void *, Ref))msg)(mut, S("setString:"), str_utf8("ChromiumChromiumChromium"));
		Size long_w = size_with_attrs(mut, attrs);
		double short_sum = expected_ascii(menu, "Chromium", 8);
		double long_sum = expected_ascii(menu, "ChromiumChromiumChromium", 24);
		char dt[192];
		snprintf(dt, sizeof dt, "short=%.2f/%.2f long=%.2f/%.2f", short_w.w, short_sum, long_w.w, long_sum);
		check("mutable-string-remeasured",
		    fabs(short_w.w - short_sum) <= 1.0 && fabs(long_w.w - long_sum) <= 1.0 && long_w.w > short_w.w + 5.0,
		    dt);
	}

	/* nil attributes, attributed string size and boundingRectWithSize: */
	{
		Ref def_font = ((Ref (*)(Ref, void *, Ref, double))msg)(getClass("NSFont"),
		    S("fontWithName:size:"), str_utf8("Arial"), 12.0);
		double nil_sum = def_font ? expected_ascii(def_font, "Chromium", 8) : -1;
		Size nil_w = size_with_attrs(str_utf8("Chromium"), 0);
		Ref astr = ((Ref (*)(Ref, void *, Ref, Ref))msg)(
		    ((Ref (*)(Ref, void *))msg)(getClass("NSAttributedString"), S("alloc")),
		    S("initWithString:attributes:"), str_utf8("Chromium"), attrs);
		Size aw = attributed_size(astr);
		Rect zero = bounding_rect(str_utf8("Chromium"), (Size){ 0, 0 }, 0UL, attrs);
		Rect large = bounding_rect(str_utf8("Chromium"), (Size){ 1000, 1000 }, 0UL, attrs);
		char dt[192];
		snprintf(dt, sizeof dt, "nil=%.2f/%.2f attr=%.2f size=%.2f zero=%.2f large=%.2f want-menu=%.2f",
		    nil_w.w, nil_sum, aw.w, a.w, zero.w, large.w, b.w);
		check("nil-default-font", def_font != 0 && nil_sum > 0, dt);
		check("nil-attributes", nil_sum > 0 && nil_w.w > 0 && fabs(nil_w.w - nil_sum) <= 1.0, dt);
		check("attributed-string-size", aw.w > 0 && fabs(aw.w - b.w) <= 1.0, dt);
		check("bounding-rect-with-size", zero.w > 0 && large.w > 0 &&
		    fabs(zero.w - b.w) <= 1.0 && fabs(large.w - b.w) <= 1.0, dt);
	}

	/* special characters: print measured width and the sum of advancements for all of them */
	measure("case-empty", "", menu, 1);
	measure("case-trailing-space", "Chromium ", menu, 0);
	measure("case-tab", "\tChromium", menu, 0);
	measure("case-cyrillic", "CYRILLIC", menu, 0);
	measure("case-newline", "Chromium\nEdit", menu, 0);
	measure("case-cyrillic-exact", "CYRILLIC", menu, 1);
	measure("case-mixed-sum", "MIXED", menu, 1);

	/* Russian text drawn through NSStringDrawer must paint real glyphs, not boxes */
	{
		static unsigned char mask_a[BW * BH], mask_b[BW * BH], mask_w[BW * BH];
		static const UniChar ha[] = { 0x0425 }, ob[] = { 0x041E };
		static const UniChar word[] = { 0x0425, 0x0440, 0x043E, 0x043C, 0x0438, 0x0443, 0x043C };
		int box_a = 0, box_b = 0, box_w = 0;
		int ink_a = draw_mask(ha, 1, menu, mask_a, &box_a);
		int ink_b = draw_mask(ob, 1, menu, mask_b, &box_b);
		int ink_w = draw_mask(word, sizeof word / sizeof word[0], menu, mask_w, &box_w);
		char dt[192];
		snprintf(dt, sizeof dt, "ha=%d ob=%d word=%d boxA=%d boxB=%d",
		    ink_a, ink_b, ink_w, box_a, box_b);
		check("case-cyrillic-draw", ink_a > 5 && ink_b > 5 && ink_w > 20 &&
		    box_a > 0 && box_b > 0 && ink_a < box_a * 4 / 5 && ink_b < box_b * 4 / 5 &&
		    memcmp(mask_a, mask_b, BW * BH) != 0, dt);
	}

	/* a supplementary-plane character must not split a surrogate pair or crash */
	{
		static const UniChar emoji[] = { 0xD83D, 0xDE00 };
		Ref s = str_chars(emoji, 2);
		Ref fb = fallback_for(menu, emoji, 2);
		Size got = size_with_attrs(s, attrs_for(menu));
		double want = fb ? expected_width(fb, emoji, 2) : expected_width(menu, emoji, 2);
		char dt[192];
		snprintf(dt, sizeof dt, "width=%.2f sum=%.2f", got.w, want);
		check("case-supplementary", fb != 0 && got.w >= 0 && want >= 0, dt);
		release_ref(fb);
	}

	/* 500 different Russian strings: the fallback cache caps real selections */
	{
		unsigned long before = ctFallbackSelections(), after, lookups;
		int all_positive = 1;
		char dt[192];
		for (i = 0; i < 500; i++) {
			UniChar line[20];
			int j;
			for (j = 0; j < 20; j++)
				line[j] = 0x0410 + ((i * 7 + j * 3) % 32);
			if (size_with_attrs(str_chars(line, 20), attrs_for(menu)).w <= 0)
				all_positive = 0;
		}
		after = ctFallbackSelections();
		lookups = after - before;
		snprintf(dt, sizeof dt, "lookups=%lu strings=500", lookups);
		check("case-fallback-cache", all_positive && lookups <= 20, dt);
	}
	/* U+0378 is unassigned: no font covers it, so both characters are glyph 0 (.notdef) */
	measure("case-notdef", "\315\270\315\270", menu, 0);

	/* NSGlyph is wider than CGGlyph: NSControlGlyph must be stopped in NSFont
	 * before narrowing, while glyph 0 is the face's .notdef with its own advance. */
	{
		UniChar letter = 'C';
		NSGlyph realGlyph = 0;
		NSGlyph nullGlyph = NSNullGlyph;
		NSGlyph input[4];
		Size controlAdv, realAdv, notdefAdv, nullAdv, batch[4];
		Point at;
		signed char nominal = 0;
		char dt[192];

		((unsigned long (*)(Ref, void *, NSGlyph *, const UniChar *, unsigned long))msg)(menu,
		    S("getGlyphs:forCharacters:length:"), &realGlyph, &letter, 1);
		glyph_advancements(menu, &nullGlyph, &notdefAdv, 1);
		controlAdv = glyph_advancement(menu, NSControlGlyph);
		realAdv = glyph_advancement(menu, realGlyph);
		snprintf(dt, sizeof dt, "notdef=%.2f control=%.2f C=%.2f glyph=%lu",
		    notdefAdv.w, controlAdv.w, realAdv.w, realGlyph);
		check("control-glyph-advancement",
		    realGlyph != 0 && notdefAdv.w > 0 && realAdv.w > 0 &&
		    fabs(controlAdv.w) <= 0.01, dt);

		nullAdv = glyph_advancement(menu, NSNullGlyph);
		snprintf(dt, sizeof dt, "null=%.2f notdef=%.2f", nullAdv.w, notdefAdv.w);
		check("notdef-glyph-advancement",
		    notdefAdv.w > 0 && fabs(nullAdv.w - notdefAdv.w) <= 0.01, dt);

		input[0] = realGlyph;
		input[1] = NSControlGlyph;
		input[2] = NSNullGlyph;
		input[3] = NSControlGlyph;
		glyph_advancements(menu, input, batch, 4);
		snprintf(dt, sizeof dt, "C=%.2f/%.2f control=%.2f/%.2f null=%.2f/%.2f",
		    batch[0].w, realAdv.w, batch[1].w, batch[3].w, batch[2].w, notdefAdv.w);
		check("control-glyph-advancements",
		    fabs(batch[0].w - realAdv.w) <= 0.01 &&
		    fabs(batch[1].w) <= 0.01 && fabs(batch[3].w) <= 0.01 &&
		    fabs(batch[2].w - notdefAdv.w) <= 0.01, dt);

		/* load a real glyph first: a failed FT load leaves its advance behind */
		glyph_position(menu, realGlyph, realGlyph, &nominal);
		at = glyph_position(menu, NSNullGlyph, NSControlGlyph, &nominal);
		snprintf(dt, sizeof dt, "x=%.2f y=%.2f nominal=%d", at.x, at.y, nominal);
		check("control-glyph-position",
		    fabs(at.x) <= 0.01 && fabs(at.y) <= 0.01 && nominal != 0, dt);

		at = glyph_position(menu, NSControlGlyph, realGlyph, &nominal);
		snprintf(dt, sizeof dt, "x=%.2f C=%.2f nominal=%d", at.x, realAdv.w, nominal);
		check("control-glyph-current",
		    nominal != 0 && fabs(at.x - realAdv.w) <= 0.01, dt);

		/* glyph 0 as the preceding glyph steps over .notdef's own width */
		at = glyph_position(menu, NSNullGlyph, NSNullGlyph, &nominal);
		snprintf(dt, sizeof dt, "x=%.2f notdef=%.2f nominal=%d", at.x, notdefAdv.w, nominal);
		check("notdef-glyph-position",
		    notdefAdv.w > 0 && nominal != 0 && fabs(at.x - notdefAdv.w) <= 0.01, dt);
	}

	pool_pop(pool);
	if (failed)
		printf("PROBE-FAIL text-width-probe: %d of %d cases failed: %s\n", failed, cases, bad_names);
	else
		printf("PROBE-OK text-width-probe: %d cases\n", cases);
	fflush(stdout);
	return failed != 0;
}
