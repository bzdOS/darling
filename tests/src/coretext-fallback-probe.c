/* coretext-fallback-probe.c - what a text engine takes from CoreText to pick a font and draw with it is real.
 * START_AI_HEADER
 * MODULE: tests/src/coretext-fallback-probe.c
 * PURPOSE: CoreText answered with objects that held no font: no tables, glyph numbers equal to character codes, one
 *   invented advance and box, empty outlines, nothing drawn, font data ignored.
 * INTERFACE: sh build-freebsd/guest-probe.sh coretext-fallback-probe 90
 *   PROBE-OK coretext-fallback: <N> cases
 *   PROBE-FAIL coretext-fallback: <case> ... (every case has its own CTFB line above)
 * CONTRACT: every expected number is read from the tables of the first font file in /System/Library/Fonts, and the
 *   font under test is made from that file, so the probe holds for whatever font the system ships.
 * END_AI_HEADER */
#include <dirent.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef const void *Ref;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double a, b, c, d, tx, ty; } Transform;

#define UTF8 0x08000100
#define WIDTH 128
#define HEIGHT 64
#define POINTS 40.0

static int cases;
static char failed[512];

static void check(const char *name, int ok, double got, double wanted)
{
	cases++;
	if (!ok && strlen(failed) + strlen(name) + 2 < sizeof failed) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("CTFB %s %s got=%g wanted=%g\n", name, ok ? "ok" : "bad", got, wanted);
	fflush(stdout);
}

static double distance(double a, double b)
{
	return a > b ? a - b : b - a;
}

/* START_SYMBOLS */
#define SYMBOLS(F) \
	F(Ref, CFStringCreateWithCString, (Ref, const char *, unsigned)) \
	F(long, CFArrayGetCount, (Ref)) \
	F(Ref, CFArrayGetValueAtIndex, (Ref, long)) \
	F(Ref, CFDictionaryGetValue, (Ref, Ref)) \
	F(unsigned char, CFNumberGetValue, (Ref, long, void *)) \
	F(Ref, CFDataCreate, (Ref, const unsigned char *, long)) \
	F(const unsigned char *, CFDataGetBytePtr, (Ref)) \
	F(long, CFDataGetLength, (Ref)) \
	F(Ref, CTFontCreateWithName, (Ref, double, const void *)) \
	F(Ref, CTFontCreateWithGraphicsFont, (Ref, double, const void *, Ref)) \
	F(Ref, CTFontCreateCopyWithAttributes, (Ref, double, const void *, Ref)) \
	F(Ref, CTFontCreateWithFontDescriptor, (Ref, double, const void *)) \
	F(Ref, CTFontCreateUIFontForLanguage, (int, double, Ref)) \
	F(Ref, CTFontManagerCreateFontDescriptorFromData, (Ref)) \
	F(Ref, CTFontCopyGraphicsFont, (Ref, Ref *)) \
	F(Ref, CTFontCopyTable, (Ref, uint32_t, uint32_t)) \
	F(Ref, CTFontCopyAvailableTables, (Ref, uint32_t)) \
	F(long, CTFontGetGlyphCount, (Ref)) \
	F(unsigned char, CTFontGetGlyphsForCharacters, (Ref, const uint16_t *, uint16_t *, long)) \
	F(double, CTFontGetAdvancesForGlyphs, (Ref, int, const uint16_t *, Size *, long)) \
	F(Rect, CTFontGetBoundingRectsForGlyphs, (Ref, int, const uint16_t *, Rect *, long)) \
	F(Ref, CTFontCreatePathForGlyph, (Ref, uint16_t, const Transform *)) \
	F(Ref, CTFontCopyTraits, (Ref)) \
	F(Ref, CTFontCopyFontDescriptor, (Ref)) \
	F(Ref, CTFontDescriptorCopyAttributes, (Ref)) \
	F(Ref, CTFontCopyVariationAxes, (Ref)) \
	F(double, CTFontGetAscent, (Ref)) \
	F(double, CTFontGetUnderlinePosition, (Ref)) \
	F(double, CTFontGetUnderlineThickness, (Ref)) \
	F(void, CTFontDrawGlyphs, (Ref, const uint16_t *, const Point *, size_t, Ref)) \
	F(Ref, CGDataProviderCreateWithCFData, (Ref)) \
	F(Ref, CGFontCreateWithDataProvider, (Ref)) \
	F(unsigned char, CGPathIsEmpty, (Ref)) \
	F(Rect, CGPathGetBoundingBox, (Ref)) \
	F(Ref, CGColorSpaceCreateDeviceRGB, (void)) \
	F(Ref, CGBitmapContextCreate, (void *, size_t, size_t, size_t, size_t, Ref, uint32_t)) \
	F(void, CGContextSetRGBFillColor, (Ref, double, double, double, double)) \
	F(void, CGContextFillRect, (Ref, Rect)) \
	F(void, CGContextSetFont, (Ref, Ref)) \
	F(void, CGContextSetFontSize, (Ref, double)) \
	F(void, CGContextShowGlyphsAtPositions, (Ref, const uint16_t *, const Point *, size_t)) \
	F(void, CGContextSetGrayFillColor, (Ref, double, double)) \
	F(void, CGContextSetTextMatrix, (Ref, Transform)) \
	F(void, CGContextSetTextDrawingMode, (Ref, int)) \
	F(void, CGContextSetShouldSmoothFonts, (Ref, int)) \
	F(void, CGContextSetShouldAntialias, (Ref, int))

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
			printf("PROBE-FAIL coretext-fallback: %s\n", dlerror());
			return 0;
		}
	}
#define LOAD(ret, name, args) \
	name = dlsym(RTLD_DEFAULT, #name); \
	if (!name) { \
		printf("PROBE-FAIL coretext-fallback: no symbol %s\n", #name); \
		return 0; \
	}
	SYMBOLS(LOAD)
	return 1;
}
/* END_SYMBOLS */

static Ref string(const char *text)
{
	return CFStringCreateWithCString(0, text, UTF8);
}

/* START_FONT_FILE */
static unsigned char *file;
static long file_size;

static unsigned u16(const unsigned char *p)
{
	return (unsigned)p[0] << 8 | p[1];
}

static int s16(const unsigned char *p)
{
	return (int16_t)u16(p);
}

static uint32_t u32(const unsigned char *p)
{
	return (uint32_t)u16(p) << 16 | u16(p + 2);
}

static uint32_t tag_of(const char *name)
{
	return u32((const unsigned char *)name);
}

/* a table of the file itself: the truth the answers are compared with */
static const unsigned char *in_file(const char *name, long *length)
{
	unsigned i, count = u16(file + 4);

	for (i = 0; i < count; i++) {
		const unsigned char *entry = file + 12 + 16 * i;

		if (u32(entry) == tag_of(name)) {
			*length = u32(entry + 12);
			return file + u32(entry + 8);
		}
	}
	*length = 0;
	return 0;
}

static int read_font_file(void)
{
	char path[1024];
	struct dirent *entry;
	DIR *dir = opendir("/System/Library/Fonts");
	FILE *f;

	path[0] = 0;
	while (dir && (entry = readdir(dir))) {
		const char *dot = strrchr(entry->d_name, '.');

		if (dot && (!strcmp(dot, ".ttf") || !strcmp(dot, ".otf"))) {
			snprintf(path, sizeof path, "/System/Library/Fonts/%s", entry->d_name);
			break;
		}
	}
	if (dir)
		closedir(dir);
	f = path[0] ? fopen(path, "rb") : 0;
	if (!f)
		return 0;
	fseek(f, 0, SEEK_END);
	file_size = ftell(f);
	fseek(f, 0, SEEK_SET);
	file = malloc(file_size);
	if (!file || fread(file, 1, file_size, f) != (size_t)file_size)
		file_size = 0;
	fclose(f);
	return file_size > 12;
}
/* END_FONT_FILE */

/* START_FONT_UNDER_TEST */
/* by name, as a page without a font of its own asks: always a font, and one with its tables */
static void named_fonts(void)
{
	static const char *const names[] = { "Helvetica", "Times", "Lucida Grande", "NoSuchFamilyAnywhere" };
	static const char *const labels[] = { "name-helvetica", "name-times", "name-lucida", "name-unknown" };
	unsigned i;

	for (i = 0; i < sizeof names / sizeof names[0]; i++) {
		Ref font = CTFontCreateWithName(string(names[i]), 12.0, 0);
		Ref face = font ? CTFontCopyGraphicsFont(font, 0) : 0;
		Ref head = font ? CTFontCopyTable(font, tag_of("head"), 0) : 0;

		check(labels[i], face != 0 && head != 0, (face != 0) + (head != 0), 2);
	}
	check("ui-font", CTFontCreateUIFontForLanguage(2, 13.0, 0) != 0, 0, 0);
}

static Ref data_font(void)
{
	Ref data = CFDataCreate(0, file, file_size);
	Ref junk = CFDataCreate(0, (const unsigned char *)"not a font at all", 17);
	Ref descriptor = CTFontManagerCreateFontDescriptorFromData(data);
	Ref graphics = CGFontCreateWithDataProvider(CGDataProviderCreateWithCFData(data));
	Ref font = descriptor ? CTFontCreateWithFontDescriptor(descriptor, POINTS, 0) : 0;
	Ref wrapped = graphics ? CTFontCreateWithGraphicsFont(graphics, POINTS, 0, 0) : 0;
	Ref resized = wrapped ? CTFontCreateCopyWithAttributes(wrapped, 9.0, 0, 0) : 0;

	check("data-graphics-font", graphics != 0, graphics != 0, 1);
	check("data-junk-rejected", !CTFontManagerCreateFontDescriptorFromData(junk), 0, 0);
	check("graphics-font-kept", wrapped && CTFontCopyGraphicsFont(wrapped, 0) == graphics, 0, 0);
	check("graphics-font-kept-by-copy", resized && CTFontCopyGraphicsFont(resized, 0) == graphics, 0, 0);
	return font;
}
/* END_FONT_UNDER_TEST */

/* START_TABLES */
static void tables(Ref font)
{
	static const char *const names[] = { "head", "hmtx", "cmap" };
	static const char *const labels[] = { "table-head", "table-hmtx", "table-cmap" };
	Ref tags = CTFontCopyAvailableTables(font, 0);
	long i, found = 0, count = tags ? CFArrayGetCount(tags) : 0, length;
	unsigned n;

	for (n = 0; n < 3; n++) {
		const unsigned char *want = in_file(names[n], &length);
		Ref data = CTFontCopyTable(font, tag_of(names[n]), 0);
		int same = data && want && CFDataGetLength(data) == length && !memcmp(CFDataGetBytePtr(data), want, length);

		check(labels[n], same, data ? CFDataGetLength(data) : 0, length);
	}
	for (i = 0; i < count; i++) {
		if ((uint32_t)(uintptr_t)CFArrayGetValueAtIndex(tags, i) == tag_of("cmap"))
			found = 1;
	}
	check("table-list", found && count <= u16(file + 4), count, u16(file + 4));
}
/* END_TABLES */

/* START_GLYPHS */
static void glyphs(Ref font)
{
	static const uint16_t characters[3] = { 'i', 'W', 'o' };
	const uint16_t absent = 0xFFFF, blank_and_letter[2] = { ' ', 'I' };
	long length, i;
	const unsigned char *head = in_file("head", &length), *hhea = in_file("hhea", &length);
	const unsigned char *maxp = in_file("maxp", &length), *hmtx = in_file("hmtx", &length);
	unsigned upem = u16(head + 18), metrics = u16(hhea + 34);
	uint16_t g[3] = { 0, 0, 0 }, none = 1, two[2] = { 0, 0 };
	Size advances[3];
	Rect rects[2], letter, box, wide;
	Transform twice = { 2, 0, 0, 2, 0, 0 };
	double total, sum = 0, worst = 0;
	int ok = CTFontGetGlyphsForCharacters(font, characters, g, 3);
	int got;
	Ref path, scaled;

	check("glyph-count", CTFontGetGlyphCount(font) == (long)u16(maxp + 4), CTFontGetGlyphCount(font), u16(maxp + 4));
	check("glyphs-of-letters", ok && g[0] && g[1] && g[2], ok, 1);
	got = CTFontGetGlyphsForCharacters(font, &absent, &none, 1);
	check("glyph-absent", !got && none == 0, none, 0);

	memset(advances, 0, sizeof advances);
	total = CTFontGetAdvancesForGlyphs(font, 0, g, advances, 3);
	for (i = 0; i < 3; i++) {
		double want = u16(hmtx + 4 * (g[i] < metrics ? g[i] : metrics - 1)) * POINTS / upem;

		sum += want;
		if (distance(advances[i].w, want) > worst)
			worst = distance(advances[i].w, want);
	}
	check("advances", worst < 0.01 && distance(total, sum) < 0.05, total, sum);

	CTFontGetGlyphsForCharacters(font, blank_and_letter, two, 2);
	memset(rects, 0, sizeof rects);
	CTFontGetBoundingRectsForGlyphs(font, 0, two, rects, 2);
	check("rect-of-space", rects[0].w == 0 && rects[0].h == 0, rects[0].w, 0);
	check("rect-of-letter", rects[1].w > 0 && rects[1].h > 0.5 * POINTS && rects[1].h < POINTS, rects[1].h, 0.7 * POINTS);

	CTFontGetBoundingRectsForGlyphs(font, 0, &g[2], &letter, 1);
	path = CTFontCreatePathForGlyph(font, g[2], 0);
	memset(&box, 0, sizeof box);
	if (path && !CGPathIsEmpty(path))
		box = CGPathGetBoundingBox(path);
	check("path-of-letter", box.w > 0 && distance(box.w, letter.w) < 0.1 * letter.w + 0.5 &&
		distance(box.h, letter.h) < 0.1 * letter.h + 0.5, box.w, letter.w);
	scaled = CTFontCreatePathForGlyph(font, g[2], &twice);
	memset(&wide, 0, sizeof wide);
	if (scaled && !CGPathIsEmpty(scaled))
		wide = CGPathGetBoundingBox(scaled);
	check("path-takes-matrix", box.w > 0 && distance(wide.w, 2 * box.w) < 0.1, wide.w, 2 * box.w);
}
/* END_GLYPHS */

/* START_UNDERLINE */
/* A guessed share of the size may equal what this file says, so the font is made from a copy whose post
 * table says something else. */
static void underline(double upem)
{
	long length;
	const unsigned char *post = in_file("post", &length);
	unsigned char *copy = post && length >= 12 ? malloc(file_size) : 0;
	double position = -317 * POINTS / upem, thickness = 143 * POINTS / upem;
	Ref data, graphics, font;
	long at;

	check("underline-post-table", copy != 0, length, 12);
	if (!copy)
		return;
	at = post - file;
	memcpy(copy, file, file_size);
	copy[at + 8] = (unsigned char)((-317 >> 8) & 0xff);
	copy[at + 9] = (unsigned char)(-317 & 0xff);
	copy[at + 10] = 143 >> 8;
	copy[at + 11] = 143 & 0xff;
	data = CFDataCreate(0, copy, file_size);
	free(copy);
	graphics = CGFontCreateWithDataProvider(CGDataProviderCreateWithCFData(data));
	font = graphics ? CTFontCreateWithGraphicsFont(graphics, POINTS, 0, 0) : 0;
	check("underline-font", font != 0, font != 0, 1);
	if (!font)
		return;
	check("underline-position", distance(CTFontGetUnderlinePosition(font), position) < 0.01,
		CTFontGetUnderlinePosition(font), position);
	check("underline-thickness", distance(CTFontGetUnderlineThickness(font), thickness) < 0.01,
		CTFontGetUnderlineThickness(font), thickness);
}
/* END_UNDERLINE */

/* START_TRAITS */
static void traits(Ref font)
{
	static const double weights[9] = { -0.8, -0.6, -0.4, 0, 0.23, 0.3, 0.4, 0.56, 0.62 };
	long length;
	const unsigned char *os2 = in_file("OS/2", &length), *hhea = in_file("hhea", &length);
	const unsigned char *head = in_file("head", &length), *fvar = in_file("fvar", &length);
	double upem = u16(head + 18), ascent = CTFontGetAscent(font), want, value = -9;
	Ref t = CTFontCopyTraits(font);
	/* a key equal to the exported one and not the same object */
	Ref weight = t ? CFDictionaryGetValue(t, string("NSCTFontWeightTrait")) : 0;
	Ref attributes = CTFontDescriptorCopyAttributes(CTFontCopyFontDescriptor(font));
	Ref axes = CTFontCopyVariationAxes(font);
	long count = axes ? CFArrayGetCount(axes) : -1;
	long expected = fvar ? u16(fvar + 8) : 0;
	int i = os2 ? (u16(os2 + 4) + 50) / 100 - 1 : 3;

	check("traits-key-by-value", weight != 0, weight != 0, 1);
	if (weight)
		CFNumberGetValue(weight, 6, &value);
	want = weights[i < 0 ? 0 : i > 8 ? 8 : i];
	check("traits-weight", distance(value, want) < 0.001, value, want);
	check("descriptor-key-by-value", attributes && CFDictionaryGetValue(attributes, string("NSFontFamilyAttribute")), 0, 0);

	check("variation-axes", count == expected, count, expected);
	if (expected) {
		Ref axis = count > 0 ? CFArrayGetValueAtIndex(axes, 0) : 0;

		check("variation-axis-keys", axis && CFDictionaryGetValue(axis, string("kCTFontVariationAxisIdentifierKey")) &&
			CFDictionaryGetValue(axis, string("kCTFontVariationAxisDefaultValueKey")), 0, 0);
	}

	want = s16(hhea + 4) * POINTS / upem;
	if (os2 && (u16(os2 + 62) & 0x80) && distance(ascent, want) > 0.01)
		want = s16(os2 + 68) * POINTS / upem;
	check("ascent", distance(ascent, want) < 0.01, ascent, want);
	underline(upem);
}
/* END_TRAITS */

/* START_DRAWING */
static unsigned char pixels[WIDTH * HEIGHT * 4];

static int ink(int from, int to)
{
	int x, y, count = 0;

	for (y = 0; y < HEIGHT; y++) {
		for (x = from; x < to; x++) {
			const unsigned char *p = pixels + 4 * (y * WIDTH + x);

			if (p[0] < 128 && p[1] < 128 && p[2] < 128 && p[3] > 128)
				count++;
		}
	}
	return count;
}

static void blank(Ref context)
{
	Rect all = { 0, 0, WIDTH, HEIGHT };

	CGContextSetRGBFillColor(context, 1, 1, 1, 1);
	CGContextFillRect(context, all);
	CGContextSetRGBFillColor(context, 0, 0, 0, 1);
}

static void drawing(Ref font)
{
	static const uint16_t letter = 'H';
	Point positions[2] = { { 8, 16 }, { 72, 16 } };
	uint16_t two[2] = { 0, 0 };
	Ref context = CGBitmapContextCreate(pixels, WIDTH, HEIGHT, 8, WIDTH * 4, CGColorSpaceCreateDeviceRGB(),
		2 | (2 << 12));   /* premultiplied ARGB, little endian */

	check("bitmap-context", context != 0, context != 0, 1);
	if (!context)
		return;
	CTFontGetGlyphsForCharacters(font, &letter, two, 1);
	two[1] = two[0];

	blank(context);
	CTFontDrawGlyphs(font, two, positions, 1, context);
	check("draw-glyphs", ink(0, 64) > 20 && ink(64, WIDTH) == 0, ink(0, 64), 20);

	blank(context);
	CGContextSetFont(context, CTFontCopyGraphicsFont(font, 0));
	CGContextSetFontSize(context, POINTS);
	CGContextShowGlyphsAtPositions(context, two, positions, 2);
	check("show-glyphs-at-positions", ink(0, 64) > 20 && ink(64, WIDTH) > 20, ink(64, WIDTH), 20);
}
/* END_DRAWING */

/* START_GLYPH_MASK */
/* The calls a browser makes to turn one glyph into a coverage mask: opaque XRGB cleared to white, black text,
 * the glyph box from the bounding rect in the bottom rows of a larger buffer. Coverage is inverted luminance, so
 * a drawing call that does nothing leaves every glyph of the interface blank and raises no error. */
#define MASK 64

static unsigned char mask[MASK * MASK * 4];

static void glyph_mask(Ref font)
{
	static const uint16_t letter = 'H';
	static const Transform identity = { 1, 0, 0, 1, 0, 0 };
	uint16_t glyph = 0;
	Rect bounds;
	Point at;
	int left, bottom, width, height, x, y, inside = 0, outside = 0;
	Ref context = CGBitmapContextCreate(mask, MASK, MASK, 8, MASK * 4, CGColorSpaceCreateDeviceRGB(),
		6 | (2 << 12));   /* alpha none, skip first, little endian */

	check("glyph-mask-context", context != 0, context != 0, 1);
	if (!context)
		return;
	CTFontGetGlyphsForCharacters(font, &letter, &glyph, 1);
	memset(&bounds, 0, sizeof bounds);
	CTFontGetBoundingRectsForGlyphs(font, 0, &glyph, &bounds, 1);
	/* one pixel of slack on every side; the casts round toward zero, hence the extra steps */
	left = (int)(bounds.x + MASK) - MASK - 1;
	bottom = (int)(bounds.y + MASK) - MASK - 1;
	width = (int)(bounds.x + bounds.w - left) + 2;
	height = (int)(bounds.y + bounds.h - bottom) + 2;
	width = width < 1 ? 1 : width > MASK ? MASK : width;
	height = height < 1 ? 1 : height > MASK ? MASK : height;

	CGContextSetTextDrawingMode(context, 0);
	CGContextSetGrayFillColor(context, 0, 1);
	CGContextSetTextMatrix(context, identity);
	CGContextSetShouldSmoothFonts(context, 0);
	CGContextSetShouldAntialias(context, 1);
	memset(mask, 0xFF, sizeof mask);
	at.x = -left;
	at.y = -bottom;
	CTFontDrawGlyphs(font, &glyph, &at, 1, context);

	for (y = 0; y < MASK; y++) {
		for (x = 0; x < MASK; x++) {
			const unsigned char *p = mask + 4 * (y * MASK + x);   /* B G R X */
			int coverage = 255 - ((p[2] * 0x36 + p[1] * 0xB7 + p[0] * 19) >> 8);

			if (coverage > 128) {
				if (x < width && y >= MASK - height)
					inside++;
				else
					outside++;
			}
		}
	}
	check("glyph-mask-ink", inside > 20, inside, 20);
	check("glyph-mask-in-box", inside > 0 && outside == 0, outside, 0);
}
/* END_GLYPH_MASK */

int main(void)
{
	Ref font;

	if (!load_symbols())
		return 1;
	if (!read_font_file()) {
		printf("PROBE-FAIL coretext-fallback: no font file in /System/Library/Fonts\n");
		return 1;
	}
	named_fonts();
	font = data_font();
	check("data-font", font != 0, font != 0, 1);
	if (font) {
		glyph_mask(font);
		tables(font);
		glyphs(font);
		traits(font);
		drawing(font);
	}
	if (failed[0]) {
		printf("PROBE-FAIL coretext-fallback:%s\n", failed);
		return 1;
	}
	printf("PROBE-OK coretext-fallback: %d cases\n", cases);
	return 0;
}
