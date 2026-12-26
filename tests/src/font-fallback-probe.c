/* font-fallback-probe.c - CoreText answers text a font has no glyphs for with an installed face that has them.
 * START_AI_HEADER
 * MODULE: tests/src/font-fallback-probe.c
 * PURPOSE: CTFontCreateForString answered the font it was given and the cascade list was empty, so a page in a script
 *   the first font lacks was drawn as missing glyphs.
 * INTERFACE: sh build-freebsd/guest-probe.sh font-fallback-probe 90
 *   PROBE-OK font-fallback-probe: <N> cases
 *   PROBE-FAIL font-fallback-probe: <case> ... (every case has its own FFB line above)
 *   PROBE-FAIL font-fallback-probe: stand: ... - no installed face has Cyrillic, so what the probe is about cannot
 *     happen on this machine; install a font package. Cases named after it failed all the same.
 * CONTRACT: what is installed is read from the font files of the host themselves (character maps and OS/2 tables),
 *   not from CoreText or fontconfig, so "there is no such face" and "there is one and it was not found" differ.
 * END_AI_HEADER */
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef const void *Ref;
typedef struct { long location, length; } Range;

#define UTF8 0x08000100
#define POINTS 16.0
#define HOST_FONTS "/Volumes/SystemRoot/usr/local/share/fonts"
#define ROUNDS 200

static int cases;
static char failed[512];

static void check(const char *name, int ok, const char *got)
{
	cases++;
	if (!ok && strlen(failed) + strlen(name) + 2 < sizeof failed) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("FFB %s %s %s\n", name, ok ? "ok" : "bad", got);
	fflush(stdout);
}

/* START_SYMBOLS */
#define SYMBOLS(F) \
	F(Ref, CFStringCreateWithCString, (Ref, const char *, unsigned)) \
	F(Ref, CFStringCreateWithCharacters, (Ref, const uint16_t *, long)) \
	F(unsigned char, CFStringGetCString, (Ref, char *, long, unsigned)) \
	F(long, CFStringGetLength, (Ref)) \
	F(unsigned char, CFEqual, (Ref, Ref)) \
	F(void, CFRelease, (Ref)) \
	F(Ref, CFArrayCreate, (Ref, const void **, long, const void *)) \
	F(long, CFArrayGetCount, (Ref)) \
	F(Ref, CFArrayGetValueAtIndex, (Ref, long)) \
	F(unsigned char, CFCharacterSetIsLongCharacterMember, (Ref, uint32_t)) \
	F(Ref, CTFontCreateWithName, (Ref, double, const void *)) \
	F(Ref, CTFontCreateWithFontDescriptor, (Ref, double, const void *)) \
	F(Ref, CTFontCreateForString, (Ref, Ref, Range)) \
	F(Ref, CTFontCreateForStringWithLanguage, (Ref, Ref, Range, Ref)) \
	F(Ref, CTFontCopyDefaultCascadeListForLanguages, (Ref, Ref)) \
	F(Ref, CTFontCopyCharacterSet, (Ref)) \
	F(Ref, CTFontCopyPostScriptName, (Ref)) \
	F(unsigned char, CTFontGetGlyphsForCharacters, (Ref, const uint16_t *, uint16_t *, long)) \
	F(unsigned, CTFontGetSymbolicTraits, (Ref)) \
	F(double, CTFontGetSize, (Ref))

#define DECLARE(ret, name, args) static ret (*name) args;
SYMBOLS(DECLARE)

static int load_symbols(void)
{
	static const char *const images[] = {
		"/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
		"/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics",
		"/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText",
	};
	unsigned i;

	for (i = 0; i < sizeof images / sizeof images[0]; i++) {
		if (!dlopen(images[i], RTLD_NOW | RTLD_GLOBAL)) {
			printf("PROBE-FAIL font-fallback-probe: %s\n", dlerror());
			return 0;
		}
	}
#define LOAD(ret, name, args) \
	name = dlsym(RTLD_DEFAULT, #name); \
	if (!name) { \
		printf("PROBE-FAIL font-fallback-probe: no symbol %s\n", #name); \
		return 0; \
	}
	SYMBOLS(LOAD)
	return 1;
}
/* END_SYMBOLS */

/* START_APPKIT_LOAD */
typedef struct { double x, y; } FPoint;
typedef struct { double w, h; } FSize;
typedef struct { FPoint at; FSize size; } FRect;
typedef struct { double x, y, w, h; } FBox;

static void *(*objc_msg)(void *, void *, ...);
static void *(*objc_getclass)(const char *);
static void *(*sel_reg)(const char *);
static unsigned char (*objc_class_responds)(void *, void *);
static Ref font_key;
#define S(x) sel_reg(x)
#define C(x) objc_getclass(x)

/* AppKit is loaded only by the AppKit case: the CoreText cases above must stay in a process without it. */
static int load_appkit(void)
{
	static const char *const images[] = {
		"/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation",
		"/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit",
	};
	unsigned i;
	void *objc;
	Ref *key;

	for (i = 0; i < sizeof images / sizeof images[0]; i++) {
		if (!dlopen(images[i], RTLD_NOW | RTLD_GLOBAL)) {
			printf("PROBE-FAIL font-fallback-probe: %s\n", dlerror());
			return 0;
		}
	}
	objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	if (!objc) {
		printf("PROBE-FAIL font-fallback-probe: %s\n", dlerror());
		return 0;
	}
	objc_msg = dlsym(objc, "objc_msgSend");
	objc_getclass = dlsym(objc, "objc_getClass");
	sel_reg = dlsym(objc, "sel_registerName");
	objc_class_responds = dlsym(objc, "class_respondsToSelector");
	key = dlsym(RTLD_DEFAULT, "NSFontAttributeName");
	font_key = key ? *key : 0;
	return objc_msg && objc_getclass && sel_reg && objc_class_responds && font_key;
}
/* END_APPKIT_LOAD */

/* START_APPKIT_DRAW */
#define FBW 96
#define FBH 32
static unsigned char fb_bitmap[FBW * FBH * 4];

static Ref fb_str_chars(const uint16_t *chars, long len)
{
	return ((Ref (*)(Ref, void *, const uint16_t *, long))objc_msg)(C("NSString"),
	    S("stringWithCharacters:length:"), chars, len);
}

static Ref fb_str_utf8(const char *s)
{
	return ((Ref (*)(Ref, void *, const char *))objc_msg)(C("NSString"), S("stringWithUTF8String:"), s);
}

/* draw one string into a white bitmap through AppKit and return its ink statistics */
static int fb_draw_mask(const uint16_t *chars, long len, Ref font, unsigned char *mask, int *bbox_area)
{
	Ref cs = fb_str_utf8("NSDeviceRGBColorSpace");
	void *planes[1] = { fb_bitmap };
	Ref rep = ((Ref (*)(Ref, void *, void **, long, long, long, long, long, long,
	            Ref, long, long))objc_msg)(
	    ((Ref (*)(Ref, void *))objc_msg)(C("NSBitmapImageRep"), S("alloc")),
	    S("initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bytesPerRow:bitsPerPixel:"),
	    planes, (long)FBW, (long)FBH, 8L, 4L, 1L, 0L, cs, (long)(FBW * 4), 32L);
	Ref ctx, drawer, s, attrs, color;
	FBox rect = { 0, 0, FBW, FBH };
	int x, y, ink = 0, minx = FBW, maxx = -1, miny = FBH, maxy = -1;

	memset(mask, 0, FBW * FBH);
	if (!rep)
		return -1;
	memset(fb_bitmap, 0xFF, sizeof fb_bitmap);
	ctx = ((Ref (*)(Ref, void *, Ref))objc_msg)(C("NSGraphicsContext"),
	    S("graphicsContextWithBitmapImageRep:"), rep);
	if (!ctx)
		return -1;
	((void (*)(Ref, void *))objc_msg)(C("NSGraphicsContext"), S("saveGraphicsState"));
	((void (*)(Ref, void *, Ref))objc_msg)(C("NSGraphicsContext"), S("setCurrentContext:"), ctx);
	color = ((Ref (*)(Ref, void *, double, double, double, double))objc_msg)(
	    C("NSColor"), S("colorWithCalibratedRed:green:blue:alpha:"), 0., 0., 0., 1.);
	((void (*)(Ref, void *))objc_msg)(color, S("set"));
	s = fb_str_chars(chars, len);
	attrs = ((Ref (*)(Ref, void *, Ref, Ref))objc_msg)(C("NSDictionary"),
	    S("dictionaryWithObject:forKey:"), font, font_key);
	drawer = ((Ref (*)(Ref, void *))objc_msg)(C("NSStringDrawer"), S("sharedStringDrawer"));
	((void (*)(Ref, void *, Ref, Ref, FBox))objc_msg)(drawer,
	    S("drawString:withAttributes:inRect:"), s, attrs, rect);
	((void (*)(Ref, void *))objc_msg)(C("NSGraphicsContext"), S("restoreGraphicsState"));
	for (y = 0; y < FBH; y++) {
		for (x = 0; x < FBW; x++) {
			const unsigned char *p = fb_bitmap + 4 * (y * FBW + x);

			if (p[0] < 128 && p[1] < 128 && p[2] < 128) {
				mask[y * FBW + x] = 1;
				ink++;
				if (x < minx) minx = x;
				if (x > maxx) maxx = x;
				if (y < miny) miny = y;
				if (y > maxy) maxy = y;
			}
		}
	}
	*bbox_area = (maxx >= minx && maxy >= miny) ? (maxx - minx + 1) * (maxy - miny + 1) : 0;
	return ink;
}
/* END_APPKIT_DRAW */

/* the texts: Cyrillic, Greek, Latin, a mathematical letter of the second plane and a code point of private use */
static const uint16_t cyrillic[] = { 0x41C, 0x43E, 0x441, 0x43A, 0x432, 0x430 };
static const uint16_t greek[] = { 0x3A9, 0x3B1 };
static const uint16_t latin[] = { 'L', 'a', 't', 'i', 'n', ' ', '1', '2', '3' };
static const uint16_t controls[] = { '\n', '\t', 0x200D };
static const uint16_t supplementary[] = { 0xD835, 0xDDA0 };   /* U+1D5A0 */
static const uint16_t absent[] = { 0xDBFF, 0xDFFD };          /* U+10FFFD */
static const uint16_t mixed[] = { 'a', 'b', 'c', ' ', 0x41C, 0x43E, 0x441, 0x43A, 0x432, 0x430 };
static const uint16_t run[] = {
	0x41C, 0x43E, 0x441, 0x43A, 0x432, 0x430, ' ', 'F', 'r', 'e', 'e', ' ', '1', '4', '\n' };

#define COUNT(a) ((long)(sizeof(a) / sizeof((a)[0])))

/* START_INSTALLED */
/* what the font files of the host hold, read from their own tables */
struct installed {
	int faces, cyrillic, cyrillic_bold, supplementary, absent;
};

static unsigned be16(const unsigned char *p)
{
	return (unsigned)p[0] << 8 | p[1];
}

static uint32_t be32(const unsigned char *p)
{
	return (uint32_t)be16(p) << 16 | be16(p + 2);
}

/* does a Unicode subtable of the cmap map the code point to a glyph */
static int cmap_has(const unsigned char *t, long len, uint32_t code)
{
	long i, k, count = len >= 4 ? be16(t + 2) : 0;

	for (i = 0; i < count && 4 + 8 * (i + 1) <= len; i++) {
		unsigned platform = be16(t + 4 + 8 * i), encoding = be16(t + 6 + 8 * i);
		long at = be32(t + 8 + 8 * i);
		const unsigned char *s = t + at;
		long left = len - at;

		if (!(platform == 0 || (platform == 3 && (encoding == 1 || encoding == 10))) || left < 16)
			continue;
		if (be16(s) == 12) {
			long groups = be32(s + 12);

			for (k = 0; k < groups && 16 + 12 * (k + 1) <= left; k++) {
				const unsigned char *g = s + 16 + 12 * k;

				if (code >= be32(g) && code <= be32(g + 4))
					return be32(g + 8) + (code - be32(g)) != 0;
			}
		} else if (be16(s) == 4 && code < 0xffff) {
			long segments = be16(s + 6) / 2;

			if (16 + 8 * segments > left)
				continue;
			for (k = 0; k < segments; k++) {
				long first = be16(s + 16 + 2 * segments + 2 * k), last = be16(s + 14 + 2 * k);
				long delta = be16(s + 16 + 4 * segments + 2 * k), where = 16 + 6 * segments + 2 * k;
				long range = be16(s + where);
				unsigned glyph;

				if ((long)code < first || (long)code > last)
					continue;
				if (!range)
					return ((code + delta) & 0xffff) != 0;
				where += range + 2 * ((long)code - first);
				glyph = where + 2 <= left ? be16(s + where) : 0;
				return glyph && ((glyph + delta) & 0xffff) != 0;
			}
		}
	}
	return 0;
}

static unsigned char *read_at(FILE *f, long at, long length)
{
	unsigned char *data = length > 0 && length < (64L << 20) ? malloc(length) : 0;

	if (data && (fseek(f, at, SEEK_SET) || fread(data, 1, length, f) != (size_t)length)) {
		free(data);
		return 0;
	}
	return data;
}

static int cmap_has_all(const unsigned char *t, long len, const uint16_t *text, long n)
{
	long i;

	for (i = 0; i < n; i++)
		if (!cmap_has(t, len, text[i]))
			return 0;
	return 1;
}

static void add_face(FILE *f, long at, struct installed *have)
{
	unsigned char *head = read_at(f, at, 12), *directory, *cmap = 0, *os2 = 0;
	long i, tables, cmap_length = 0, os2_length = 0;
	int outlines = 0;

	if (!head)
		return;
	tables = be16(head + 4);
	free(head);
	directory = read_at(f, at + 12, 16 * tables);
	if (!directory)
		return;
	for (i = 0; i < tables; i++) {
		const unsigned char *e = directory + 16 * i;
		long where = be32(e + 8), length = be32(e + 12);

		if (!memcmp(e, "cmap", 4)) {
			cmap = read_at(f, where, length);
			cmap_length = length;
		} else if (!memcmp(e, "OS/2", 4) && length >= 6) {
			os2 = read_at(f, where, 6);
			os2_length = 6;
		} else if (!memcmp(e, "glyf", 4) || !memcmp(e, "CFF ", 4) || !memcmp(e, "CFF2", 4)) {
			outlines = 1;
		}
	}
	if (cmap && outlines) {
		have->faces++;
		if (cmap_has_all(cmap, cmap_length, cyrillic, COUNT(cyrillic))) {
			have->cyrillic = 1;
			if (os2 && os2_length >= 6 && be16(os2 + 4) >= 600)
				have->cyrillic_bold = 1;
		}
		if (cmap_has(cmap, cmap_length, 0x1D5A0))
			have->supplementary = 1;
		if (cmap_has(cmap, cmap_length, 0x10FFFD))
			have->absent = 1;
	}
	free(cmap);
	free(os2);
	free(directory);
}

static void add_file(const char *path, struct installed *have)
{
	FILE *f = fopen(path, "rb");
	unsigned char *head = f ? read_at(f, 0, 12) : 0;
	long i, count;

	if (head && !memcmp(head, "ttcf", 4)) {
		count = be32(head + 8);
		for (i = 0; i < count && i < 64; i++) {
			unsigned char *offset = read_at(f, 12 + 4 * i, 4);

			if (offset)
				add_face(f, be32(offset), have);
			free(offset);
		}
	} else if (head) {
		add_face(f, 0, have);
	}
	free(head);
	if (f)
		fclose(f);
}

static void add_directory(const char *path, struct installed *have, int depth)
{
	DIR *dir = depth < 5 ? opendir(path) : 0;
	struct dirent *entry;
	char child[1024];

	while (dir && (entry = readdir(dir))) {
		const char *dot = strrchr(entry->d_name, '.');

		if (entry->d_name[0] == '.')
			continue;
		snprintf(child, sizeof child, "%s/%s", path, entry->d_name);
		if (dot && (!strcasecmp(dot, ".ttf") || !strcasecmp(dot, ".otf") || !strcasecmp(dot, ".ttc")))
			add_file(child, have);
		else
			add_directory(child, have, depth + 1);
	}
	if (dir)
		closedir(dir);
}
/* END_INSTALLED */

/* START_QUESTIONS */
static const char *name_of(Ref font, char *out, long size)
{
	Ref name = font ? CTFontCopyPostScriptName(font) : 0;

	if (!name || !CFStringGetCString(name, out, size, UTF8))
		snprintf(out, size, "(none)");
	if (name)
		CFRelease(name);
	return out;
}

static Ref substitute(Ref font, const uint16_t *text, long length)
{
	Ref string = CFStringCreateWithCharacters(0, text, length);
	Range range = { 0, length };
	Ref found = CTFontCreateForString(font, string, range);

	CFRelease(string);
	return found;
}

static int same_face(Ref a, Ref b)
{
	char x[256], y[256];

	return a && b && !strcmp(name_of(a, x, sizeof x), name_of(b, y, sizeof y));
}

/* every character that needs a glyph has one; the second half of a pair has none of its own */
static int has_glyphs(Ref font, const uint16_t *text, long length)
{
	uint16_t glyphs[32];
	long i;

	if (!font || length > 32)
		return 0;
	memset(glyphs, 0, sizeof glyphs);
	CTFontGetGlyphsForCharacters(font, text, glyphs, length);
	for (i = 0; i < length; i++) {
		int low = text[i] >= 0xDC00 && text[i] <= 0xDFFF;

		if (text[i] < 0x20 || text[i] == 0x200D)
			continue;
		if (low ? glyphs[i] != 0 : glyphs[i] == 0)
			return 0;
	}
	return 1;
}

static int in_character_set(Ref font, const uint16_t *text, long length)
{
	Ref set = font ? CTFontCopyCharacterSet(font) : 0;
	long i;
	int all = set != 0;

	for (i = 0; all && i < length; i++)
		all = CFCharacterSetIsLongCharacterMember(set, text[i]);
	if (set)
		CFRelease(set);
	return all;
}
/* END_QUESTIONS */

/* START_CASES */
static void without_fallback(Ref font, const struct installed *have)
{
	char name[256];
	Ref found = substitute(font, latin, COUNT(latin));

	check("latin-original", same_face(found, font) && CTFontGetSize(found) == POINTS, name_of(found, name, sizeof name));
	found = substitute(font, controls, COUNT(controls));
	check("controls-original", same_face(found, font), name_of(found, name, sizeof name));
	if (!have->absent) {
		/* no face has it: the font that was asked, never nothing */
		found = substitute(font, absent, COUNT(absent));
		check("absent-original", same_face(found, font) && !has_glyphs(found, absent, COUNT(absent)),
			name_of(found, name, sizeof name));
	}
}

static void with_cyrillic(Ref font)
{
	char name[256];
	int own = has_glyphs(font, cyrillic, COUNT(cyrillic));
	Ref found = substitute(font, cyrillic, COUNT(cyrillic)), again = substitute(font, cyrillic, COUNT(cyrillic));
	Ref string = CFStringCreateWithCharacters(0, cyrillic, COUNT(cyrillic));
	Ref words = CFStringCreateWithCharacters(0, mixed, COUNT(mixed));
	Range all = { 0, COUNT(cyrillic) }, tail = { 4, 6 }, start = { 0, 3 };

	check("cyrillic-glyphs", has_glyphs(found, cyrillic, COUNT(cyrillic)), name_of(found, name, sizeof name));
	check("cyrillic-character-set", in_character_set(found, cyrillic, COUNT(cyrillic)), name);
	check("cyrillic-size", found && CTFontGetSize(found) == POINTS, name);
	check("cyrillic-other-face", own || !same_face(found, font), name);
	check("cyrillic-same-again", found && again && CFEqual(found, again), name);
	found = CTFontCreateForStringWithLanguage(font, string, all, CFStringCreateWithCString(0, "ru", UTF8));
	check("cyrillic-language", has_glyphs(found, cyrillic, COUNT(cyrillic)), name_of(found, name, sizeof name));
	found = CTFontCreateForString(font, words, tail);
	check("range-of-cyrillic", has_glyphs(found, cyrillic, COUNT(cyrillic)), name_of(found, name, sizeof name));
	found = CTFontCreateForString(font, words, start);
	check("range-of-latin", same_face(found, font), name_of(found, name, sizeof name));
	found = substitute(font, run, COUNT(run));
	check("mixed-run", has_glyphs(found, run, COUNT(run)), name_of(found, name, sizeof name));
}

static void bold_cyrillic(void)
{
	char name[256];
	Ref bold = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica-Bold", UTF8), POINTS, 0);
	Ref found = bold ? substitute(bold, cyrillic, COUNT(cyrillic)) : 0;

	check("bold-stays-bold", found && has_glyphs(found, cyrillic, COUNT(cyrillic)) && (CTFontGetSymbolicTraits(found) & 2),
		name_of(found, name, sizeof name));
}

static void cascade(Ref font, const struct installed *have)
{
	const void *callbacks = dlsym(RTLD_DEFAULT, "kCFTypeArrayCallBacks");
	const void *russian[1];
	char got[64];
	Ref list;
	long i, count;
	int covers = 0;

	russian[0] = CFStringCreateWithCString(0, "ru", UTF8);
	list = CTFontCopyDefaultCascadeListForLanguages(font, CFArrayCreate(0, russian, 1, callbacks));
	count = list ? CFArrayGetCount(list) : 0;
	snprintf(got, sizeof got, "faces=%ld", count);
	check("cascade-not-empty", count > 0, got);
	for (i = 0; i < count && !covers; i++) {
		Ref face = CTFontCreateWithFontDescriptor(CFArrayGetValueAtIndex(list, i), POINTS, 0);

		covers = has_glyphs(face, cyrillic, COUNT(cyrillic));
	}
	if (have->cyrillic)
		check("cascade-has-cyrillic", covers, got);
}
/* END_CASES */

/* START_THREADS */
/* a renderer asks from several threads: each gets what one thread alone gets */
static Ref shared_font;
static char answers[3][256];
static const uint16_t *const texts[3] = { cyrillic, greek, latin };
static const long lengths[3] = { COUNT(cyrillic), COUNT(greek), COUNT(latin) };

static void *ask(void *arg)
{
	long i, wrong = 0, shift = (long)arg;
	char name[256];

	for (i = 0; i < ROUNDS; i++) {
		int k = (int)((i + shift) % 3);
		Ref found = substitute(shared_font, texts[k], lengths[k]);

		wrong += strcmp(name_of(found, name, sizeof name), answers[k]) != 0;
		if (found)
			CFRelease(found);
	}
	return (void *)wrong;
}

static void threads(Ref font)
{
	pthread_t one, two;
	void *first = (void *)-1, *second = (void *)-1;
	char got[64];
	int k, started;

	shared_font = font;
	for (k = 0; k < 3; k++)
		name_of(substitute(font, texts[k], lengths[k]), answers[k], sizeof answers[k]);
	started = !pthread_create(&one, 0, ask, (void *)0) && !pthread_create(&two, 0, ask, (void *)1);
	if (started) {
		pthread_join(one, &first);
		pthread_join(two, &second);
	}
	snprintf(got, sizeof got, "started=%d wrong=%ld,%ld", started, (long)first, (long)second);
	check("two-threads", started && !first && !second, got);
}
/* END_THREADS */

/* START_APPKIT_CASE */
/* A program that loaded AppKit but not AppKitExtras draws Cyrillic with a Latin-only font: the fallback
 * face has to be an NSFont AppKit can ask for glyphs and draw, not the CoreText dictionary. */
static void appkit_draw_without_extras(void)
{
	static const uint16_t ha[] = { 0x0425 }, ob[] = { 0x041E };
	static const uint16_t word[] = { 0x0425, 0x0440, 0x043E, 0x043C, 0x0438, 0x0439 };
	static const char *const base_names[] = {
		"AnthropicSansVariable-TextRegular", "AnthropicSansVariable-DisplayRegular",
		"AnthropicSansVariable-TextLight", "sans",
	};
	static unsigned char mask_x[FBW * FBH], mask_o[FBW * FBH], mask_w[FBW * FBH];
	char detail[256], name[96] = "(none)";
	Ref nf = C("NSFont"), font = 0, named;
	int extras, box_x = 0, box_o = 0, box_w = 0, ink_x = -1, ink_o = -1, ink_w = -1;
	int i, covers = 1;

	extras = objc_class_responds(nf, S("_ctFontBridge")) ? 1 : 0;
	for (i = 0; i < (int)(sizeof base_names / sizeof base_names[0]); i++) {
		Ref f = ((Ref (*)(Ref, void *, Ref, double))objc_msg)(nf, S("fontWithName:size:"),
		    fb_str_utf8(base_names[i]), 20.0);

		if (f && !has_glyphs(f, ha, 1)) {
			font = f;
			covers = 0;
			break;
		}
	}
	if (font != 0) {
		named = ((Ref (*)(Ref, void *))objc_msg)(font, S("fontName"));
		if (named && !CFStringGetCString(named, name, sizeof name, UTF8))
			strcpy(name, "(name)");
		ink_x = fb_draw_mask(ha, 1, font, mask_x, &box_x);
		ink_o = fb_draw_mask(ob, 1, font, mask_o, &box_o);
		ink_w = fb_draw_mask(word, COUNT(word), font, mask_w, &box_w);
	}
	snprintf(detail, sizeof detail, "extras=%d font=%s covers=%d X=%d/%d O=%d/%d word=%d/%d",
	    extras, name, covers, ink_x, box_x, ink_o, box_o, ink_w, box_w);
	check("appkit-cyrillic-without-extras",
	    !extras && font != 0 && !covers &&
	    ink_x > 5 && ink_o > 5 && ink_w > 20 &&
	    box_x > 0 && box_o > 0 &&
	    ink_x < box_x * 4 / 5 && ink_o < box_o * 4 / 5 &&
	    memcmp(mask_x, mask_o, FBW * FBH) != 0, detail);
}
/* END_APPKIT_CASE */

int main(void)
{
	struct installed have = { 0, 0, 0, 0, 0 };
	Ref font;
	char name[256];

	if (!load_symbols())
		return 1;
	add_directory(HOST_FONTS, &have, 0);
	printf("FFB installed faces=%d cyrillic=%d cyrillic-bold=%d second-plane=%d private-use=%d\n", have.faces,
		have.cyrillic, have.cyrillic_bold, have.supplementary, have.absent);
	font = CTFontCreateWithName(CFStringCreateWithCString(0, "Helvetica", UTF8), POINTS, 0);
	check("font", font != 0, name_of(font, name, sizeof name));
	if (font) {
		without_fallback(font, &have);
		if (have.cyrillic)
			with_cyrillic(font);
		if (have.cyrillic_bold)
			bold_cyrillic();
		if (have.supplementary) {
			Ref found = substitute(font, supplementary, COUNT(supplementary));

			check("second-plane", has_glyphs(found, supplementary, COUNT(supplementary)),
				name_of(found, name, sizeof name));
		}
		cascade(font, &have);
		threads(font);
		if (have.cyrillic) {
			if (load_appkit())
				appkit_draw_without_extras();
			else
				check("appkit-cyrillic-without-extras", 0, "AppKit symbols not loaded");
		}
	}
	if (!have.faces)
		printf("PROBE-FAIL font-fallback-probe: stand: no font file read under %s:%s\n", HOST_FONTS, failed);
	else if (!have.cyrillic)
		printf("PROBE-FAIL font-fallback-probe: stand: no installed face has Cyrillic under %s:%s\n", HOST_FONTS, failed);
	else if (failed[0])
		printf("PROBE-FAIL font-fallback-probe:%s\n", failed);
	else {
		printf("PROBE-OK font-fallback-probe: %d cases\n", cases);
		return 0;
	}
	return 1;
}
