/* font-variation-probe.c - a weight asked of a variable font changes the glyphs that are drawn and their widths.
 * START_AI_HEADER
 * MODULE: tests/src/font-variation-probe.c
 * PURPOSE: every face was opened at the default instance of the variable system font: a variation, a bold trait, a
 *   bold name or the emphasized interface font all returned it, so bold text looked like regular and had its widths.
 * INTERFACE: sh build-freebsd/guest-probe.sh font-variation-probe 90
 *   PROBE-OK font-variation: <N> cases
 *   PROBE-FAIL font-variation: <case> ... (every case has its own FVAR line above)
 * CONTRACT: the system font has a weight axis. No width of a particular font is expected: only that another weight
 *   draws other glyphs with other widths, that what was set is reported back, and that a name the font reports leads
 *   to the same face again.
 * END_AI_HEADER */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef const void *Ref;
typedef struct { double x, y; } Point;
typedef struct { double w, h; } Size;
typedef struct { double x, y, w, h; } Rect;

#define UTF8 0x08000100
#define WIDTH 640
#define HEIGHT 64
#define POINTS 40.0
#define LETTERS 12
#define WGHT 0x77676874u   /* 'wght' */
#define BOLD 2u            /* kCTFontBoldTrait and NSBoldFontMask */

static int cases;
static char failed[1024];

static void check(const char *name, int ok, double got, double wanted)
{
	cases++;
	if (!ok && strlen(failed) + strlen(name) + 2 < sizeof failed) {
		strcat(failed, " ");
		strcat(failed, name);
	}
	printf("FVAR %s %s got=%g wanted=%g\n", name, ok ? "ok" : "bad", got, wanted);
	fflush(stdout);
}

/* START_SYMBOLS */
#define SYMBOLS(F) \
	F(Ref, CFStringCreateWithCString, (Ref, const char *, unsigned)) \
	F(Ref, CFNumberCreate, (Ref, long, const void *)) \
	F(unsigned char, CFNumberGetValue, (Ref, long, void *)) \
	F(long, CFArrayGetCount, (Ref)) \
	F(Ref, CFArrayGetValueAtIndex, (Ref, long)) \
	F(Ref, CFDictionaryCreate, (Ref, const void **, const void **, long, const void *, const void *)) \
	F(Ref, CFDictionaryGetValue, (Ref, Ref)) \
	F(Ref, CTFontCreateWithName, (Ref, double, const void *)) \
	F(Ref, CTFontCreateCopyWithAttributes, (Ref, double, const void *, Ref)) \
	F(Ref, CTFontCreateCopyWithSymbolicTraits, (Ref, double, const void *, unsigned, unsigned)) \
	F(Ref, CTFontCreateWithFontDescriptor, (Ref, double, const void *)) \
	F(Ref, CTFontCreateUIFontForLanguage, (int, double, Ref)) \
	F(Ref, CTFontDescriptorCreateWithAttributes, (Ref)) \
	F(Ref, CTFontDescriptorCopyAttribute, (Ref, Ref)) \
	F(Ref, CTFontCollectionCreateMatchingFontDescriptorsForFamily, (Ref, Ref, Ref)) \
	F(Ref, CTFontCopyGraphicsFont, (Ref, Ref *)) \
	F(Ref, CTFontCopyFamilyName, (Ref)) \
	F(Ref, CTFontCopyPostScriptName, (Ref)) \
	F(Ref, CTFontCopyFullName, (Ref)) \
	F(Ref, CTFontCopyVariation, (Ref)) \
	F(Ref, CTFontCopyVariationAxes, (Ref)) \
	F(unsigned, CTFontGetSymbolicTraits, (Ref)) \
	F(unsigned char, CTFontGetGlyphsForCharacters, (Ref, const uint16_t *, uint16_t *, long)) \
	F(double, CTFontGetAdvancesForGlyphs, (Ref, int, const uint16_t *, Size *, long)) \
	F(void, CTFontDrawGlyphs, (Ref, const uint16_t *, const Point *, size_t, Ref)) \
	F(unsigned char, CGFontGetGlyphAdvances, (Ref, const uint16_t *, size_t, int *)) \
	F(Ref, CGColorSpaceCreateDeviceRGB, (void)) \
	F(Ref, CGBitmapContextCreate, (void *, size_t, size_t, size_t, size_t, Ref, uint32_t)) \
	F(void, CGContextSetRGBFillColor, (Ref, double, double, double, double)) \
	F(void, CGContextFillRect, (Ref, Rect))

#define DECLARE(ret, name, args) static ret (*name) args;
SYMBOLS(DECLARE)

/* what the fix adds: looked up apart, so that their absence is a failed case and the others still run */
static Ref (*CGFontCopyVariationAxes)(Ref);
static Ref (*CGFontCopyVariations)(Ref);
static Ref (*CGFontCreateCopyWithVariations)(Ref, Ref);

static int load_symbols(void)
{
	static const char *const images[] = {
		"/usr/lib/libobjc.A.dylib",
		"/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
		"/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics",
		"/System/Library/Frameworks/CoreText.framework/Versions/A/CoreText",
		"/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit",
	};
	unsigned i;

	for (i = 0; i < sizeof images / sizeof images[0]; i++) {
		if (!dlopen(images[i], RTLD_NOW | RTLD_GLOBAL)) {
			printf("PROBE-FAIL font-variation: %s\n", dlerror());
			return 0;
		}
	}
#define LOAD(ret, name, args) \
	name = dlsym(RTLD_DEFAULT, #name); \
	if (!name) { \
		printf("PROBE-FAIL font-variation: no symbol %s\n", #name); \
		return 0; \
	}
	SYMBOLS(LOAD)
	CGFontCopyVariationAxes = dlsym(RTLD_DEFAULT, "CGFontCopyVariationAxes");
	CGFontCopyVariations = dlsym(RTLD_DEFAULT, "CGFontCopyVariations");
	CGFontCreateCopyWithVariations = dlsym(RTLD_DEFAULT, "CGFontCreateCopyWithVariations");
	return 1;
}
/* END_SYMBOLS */

/* START_CF */
static Ref string(const char *text)
{
	return CFStringCreateWithCString(0, text, UTF8);
}

static Ref integer(int value)
{
	return CFNumberCreate(0, 3 /* kCFNumberSInt32Type */, &value);
}

static double number(Ref value)
{
	double d = -1;

	if (value)
		CFNumberGetValue(value, 13 /* kCFNumberDoubleType */, &d);
	return d;
}

/* a constant the framework exports, or the same text */
static Ref constant(const char *symbol, const char *text)
{
	Ref *at = dlsym(RTLD_DEFAULT, symbol);

	return at && *at ? *at : string(text);
}

static Ref dictionary(Ref key, Ref value)
{
	const void *keys[1], *values[1];

	keys[0] = key;
	values[0] = value;
	return CFDictionaryCreate(0, keys, values, 1, dlsym(RTLD_DEFAULT, "kCFTypeDictionaryKeyCallBacks"),
		dlsym(RTLD_DEFAULT, "kCFTypeDictionaryValueCallBacks"));
}
/* END_CF */

/* START_MEASURE */
static unsigned char pixels[WIDTH * HEIGHT * 4];
static const uint16_t letters[LETTERS] = { 'H', 'a', 'm', 'b', 'u', 'r', 'g', 'e', 'f', 'o', 'n', 's' };

/* the width of the word in points, 0 without a font */
static double width(Ref font)
{
	uint16_t glyphs[LETTERS];

	if (!font || !CTFontGetGlyphsForCharacters(font, letters, glyphs, LETTERS))
		return 0;
	return CTFontGetAdvancesForGlyphs(font, 0, glyphs, 0, LETTERS);
}

/* the darkness of the word drawn black on white */
static double ink(Ref font)
{
	static Ref context;
	Rect all = { 0, 0, WIDTH, HEIGHT };
	uint16_t glyphs[LETTERS];
	Size advances[LETTERS];
	Point positions[LETTERS];
	double x = 4, sum = 0;
	long i;

	if (!context)
		context = CGBitmapContextCreate(pixels, WIDTH, HEIGHT, 8, WIDTH * 4, CGColorSpaceCreateDeviceRGB(),
			2 | (2 << 12));   /* premultiplied ARGB, little endian */
	if (!context || !font || !CTFontGetGlyphsForCharacters(font, letters, glyphs, LETTERS))
		return 0;
	CTFontGetAdvancesForGlyphs(font, 0, glyphs, advances, LETTERS);
	for (i = 0; i < LETTERS; i++) {
		positions[i].x = x;
		positions[i].y = 16;
		x += advances[i].w;
	}
	CGContextSetRGBFillColor(context, 1, 1, 1, 1);
	CGContextFillRect(context, all);
	CGContextSetRGBFillColor(context, 0, 0, 0, 1);
	CTFontDrawGlyphs(font, glyphs, positions, LETTERS, context);
	for (i = 0; i < WIDTH * HEIGHT; i++)
		sum += 255 - pixels[4 * i + 1];
	return sum / 255;
}

/* heavier than the regular font: more ink, other widths and the trait that says so */
static void bolder(const char *name, Ref bold, Ref regular)
{
	char label[96];

	snprintf(label, sizeof label, "%s-ink", name);
	check(label, ink(bold) > 1.08 * ink(regular), ink(bold), ink(regular));
	snprintf(label, sizeof label, "%s-width", name);
	check(label, width(bold) > 0 && width(bold) != width(regular), width(bold), width(regular));
	snprintf(label, sizeof label, "%s-trait", name);
	check(label, bold && (CTFontGetSymbolicTraits(bold) & BOLD), bold ? CTFontGetSymbolicTraits(bold) : -1, BOLD);
}

static void same_face(const char *name, Ref font, Ref wanted)
{
	check(name, width(wanted) > 0 && width(font) == width(wanted), width(font), width(wanted));
}
/* END_MEASURE */

/* START_CORE_TEXT */
static Ref varied(Ref font, double weight)
{
	Ref axis = integer(WGHT);
	Ref value = CFNumberCreate(0, 13, &weight);
	Ref key = constant("kCTFontVariationAttribute", "kCTFontVariationAttribute");
	Ref attributes = dictionary(key, dictionary(axis, value));

	return CTFontCreateCopyWithAttributes(font, 0, 0, CTFontDescriptorCreateWithAttributes(attributes));
}

/* the name of the weight axis, 0 when the font reports none */
static Ref weight_axis(Ref font)
{
	Ref axes = CTFontCopyVariationAxes(font);
	long i, count = axes ? CFArrayGetCount(axes) : 0;
	Ref identifier = string("kCTFontVariationAxisIdentifierKey");

	check("ct-axes", count > 0, count, 1);
	for (i = 0; i < count; i++) {
		Ref axis = CFArrayGetValueAtIndex(axes, i);

		if (number(CFDictionaryGetValue(axis, identifier)) == WGHT)
			return CFDictionaryGetValue(axis, string("kCTFontVariationAxisNameKey"));
	}
	return 0;
}

static void core_text(Ref regular, Ref light, Ref bold)
{
	Ref coordinates = bold ? CTFontCopyVariation(bold) : 0;
	double got = coordinates ? number(CFDictionaryGetValue(coordinates, integer(WGHT))) : -1;

	check("variation-reported", got == 700, got, 700);
	bolder("variation-700", bold, light);
	same_face("variation-400", light, regular);
	same_face("by-postscript-name", CTFontCreateWithName(CTFontCopyPostScriptName(bold), POINTS, 0), bold);
	same_face("by-full-name", CTFontCreateWithName(CTFontCopyFullName(bold), POINTS, 0), bold);

	bolder("symbolic-bold", CTFontCreateCopyWithSymbolicTraits(regular, 0, 0, BOLD, BOLD), regular);
	same_face("symbolic-unbold", CTFontCreateCopyWithSymbolicTraits(bold, 0, 0, 0, BOLD), light);
	bolder("name-bold", CTFontCreateWithName(string("Helvetica-Bold"), POINTS, 0), regular);
	bolder("ui-emphasized", CTFontCreateUIFontForLanguage(3, POINTS, 0), CTFontCreateUIFontForLanguage(2, POINTS, 0));
}

/* one descriptor per weight of the family, and each makes the font it describes */
static void family(Ref regular, Ref light, Ref bold)
{
	Ref descriptors = CTFontCollectionCreateMatchingFontDescriptorsForFamily(0, CTFontCopyFamilyName(regular), 0);
	long i, count = descriptors ? CFArrayGetCount(descriptors) : 0;
	Ref key = constant("kCTFontNameAttribute", "NSFontNameAttribute");
	int regulars = 0, bolds = 0;

	check("family-weights", count > 1, count, 2);
	for (i = 0; i < count; i++) {
		Ref descriptor = CFArrayGetValueAtIndex(descriptors, i);
		Ref font = CTFontCreateWithFontDescriptor(descriptor, POINTS, 0);
		Ref name = CTFontDescriptorCopyAttribute(descriptor, key);

		regulars += width(font) == width(light);
		bolds += width(font) == width(bold) && name &&
			width(CTFontCreateWithName(name, POINTS, 0)) == width(bold);
	}
	check("family-has-regular", regulars == 1, regulars, 1);
	check("family-has-bold", bolds == 1, bolds, 1);
}
/* END_CORE_TEXT */

/* START_CORE_GRAPHICS */
static double units(Ref face)
{
	uint16_t glyphs[LETTERS];
	int advances[LETTERS];
	Ref font = face ? CTFontCreateWithName(string("Helvetica"), POINTS, 0) : 0;
	double sum = 0;
	long i;

	/* the glyph numbers of an instance are those of the font */
	if (!font || !CTFontGetGlyphsForCharacters(font, letters, glyphs, LETTERS) ||
		!CGFontGetGlyphAdvances(face, glyphs, LETTERS, advances))
		return 0;
	for (i = 0; i < LETTERS; i++)
		sum += advances[i];
	return sum;
}

static void core_graphics(Ref regular, Ref axis_name)
{
	Ref face = CTFontCopyGraphicsFont(regular, 0);
	Ref axes, copy, set;
	double value = 700, got;
	int present = CGFontCopyVariationAxes && CGFontCopyVariations && CGFontCreateCopyWithVariations;

	check("cg-symbols", present, present, 1);
	if (!face || !axis_name || !CGFontCopyVariationAxes || !CGFontCopyVariations || !CGFontCreateCopyWithVariations)
		return;
	axes = CGFontCopyVariationAxes(face);
	check("cg-axes", axes && CFArrayGetCount(axes) > 0, axes ? CFArrayGetCount(axes) : 0, 1);
	copy = CGFontCreateCopyWithVariations(face, dictionary(axis_name, CFNumberCreate(0, 13, &value)));
	check("cg-copy-width", units(copy) > 0 && units(copy) != units(face), units(copy), units(face));
	set = copy ? CGFontCopyVariations(copy) : 0;
	got = set ? number(CFDictionaryGetValue(set, axis_name)) : -1;
	check("cg-reported", got == value, got, value);
}
/* END_CORE_GRAPHICS */

/* START_APPKIT */
static void *(*get_class)(const char *);
static void *(*selector)(const char *);
static void *send_address;

#define SEND(ret, ...) ((ret (*)(const void *, void *, ##__VA_ARGS__))send_address)

static long traits_in(Ref manager, Ref font)
{
	return font ? SEND(long, Ref)(manager, selector("traitsOfFont:"), font) : -1;
}

/* the NSFont itself is passed to CoreText, as an application does */
static void app_kit(void)
{
	Ref fonts, manager, regular, bold, converted, back, weighted, family_name, members;
	long i, count, heavy = 0;

	get_class = dlsym(RTLD_DEFAULT, "objc_getClass");
	selector = dlsym(RTLD_DEFAULT, "sel_registerName");
	send_address = dlsym(RTLD_DEFAULT, "objc_msgSend");
	if (!get_class || !selector || !send_address || !get_class("NSFont")) {
		check("appkit", 0, 0, 1);
		return;
	}
	SEND(Ref)(SEND(Ref)(get_class("NSAutoreleasePool"), selector("alloc")), selector("init"));
	fonts = get_class("NSFont");
	manager = SEND(Ref)(get_class("NSFontManager"), selector("sharedFontManager"));
	regular = SEND(Ref, double)(fonts, selector("systemFontOfSize:"), POINTS);
	bold = SEND(Ref, double)(fonts, selector("boldSystemFontOfSize:"), POINTS);
	check("appkit-fonts", manager && regular && bold, (regular != 0) + (bold != 0), 2);
	if (!manager || !regular || !bold)
		return;
	check("appkit-system-ink", ink(bold) > 1.08 * ink(regular), ink(bold), ink(regular));
	check("appkit-system-traits", (traits_in(manager, bold) & BOLD) && !(traits_in(manager, regular) & BOLD),
		traits_in(manager, bold), BOLD);

	regular = SEND(Ref, Ref, double)(fonts, selector("fontWithName:size:"), string("Helvetica"), POINTS);
	converted = SEND(Ref, Ref, long)(manager, selector("convertFont:toHaveTrait:"), regular, BOLD);
	check("appkit-convert-ink", ink(converted) > 1.08 * ink(regular), ink(converted), ink(regular));
	back = converted ? SEND(Ref, Ref, long)(manager, selector("convertFont:toNotHaveTrait:"), converted, BOLD) : 0;
	check("appkit-convert-back", width(back) > 0 && width(back) == width(regular), width(back), width(regular));

	family_name = regular ? SEND(Ref)(regular, selector("familyName")) : 0;
	weighted = SEND(Ref, Ref, long, long, double)(manager, selector("fontWithFamily:traits:weight:size:"),
		family_name, 0, 9, POINTS);
	check("appkit-weight-9", ink(weighted) > 1.08 * ink(regular), ink(weighted), ink(regular));

	members = SEND(Ref, Ref)(manager, selector("availableMembersOfFontFamily:"), family_name);
	count = members ? SEND(long)(members, selector("count")) : 0;
	for (i = 0; i < count; i++) {
		Ref member = SEND(Ref, long)(members, selector("objectAtIndex:"), i);
		Ref trait = SEND(Ref, long)(member, selector("objectAtIndex:"), 3);

		heavy += (SEND(long)(trait, selector("integerValue")) & BOLD) != 0;
	}
	check("appkit-members", count > 1 && heavy > 0 && heavy < count, heavy, 1);
}
/* END_APPKIT */

int main(void)
{
	Ref regular, light, bold, axis_name;

	if (!load_symbols())
		return 1;
	regular = CTFontCreateWithName(string("Helvetica"), POINTS, 0);
	if (!regular || width(regular) == 0) {
		printf("PROBE-FAIL font-variation: no glyphs in the default font\n");
		return 1;
	}
	axis_name = weight_axis(regular);
	check("weight-axis", axis_name != 0, axis_name != 0, 1);
	light = varied(regular, 400);
	bold = varied(regular, 700);
	core_text(regular, light, bold);
	family(regular, light, bold);
	core_graphics(regular, axis_name);
	app_kit();
	if (failed[0]) {
		printf("PROBE-FAIL font-variation:%s\n", failed);
		return 1;
	}
	printf("PROBE-OK font-variation: %d cases\n", cases);
	return 0;
}
