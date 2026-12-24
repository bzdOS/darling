/* AppKitExtras behaviour: NSFont answers real fonts and metrics.
 *
 * The AppKit stub class NSFont had no methods: +systemFontOfSize: and +fontWithName:size: answered nil, and a browser's font
 * code then went on with a missing font (ascender, descender, capHeight, leading read from nothing; the cast to CTFontRef of
 * a nil font fed the CoreText calls NULL). Here an NSFont instance wraps a CoreText CTFont (CoreText behaviour: a CFDictionary
 * holding name and size) kept in the bytes after the instance; the CoreText functions of this tree unwrap an NSFont given
 * where a CTFontRef is expected. Installed (replacing the stub's no-op answer when it has one):
 *   +systemFontOfSize: boldSystemFontOfSize: messageFontOfSize: menuFontOfSize: labelFontOfSize: userFontOfSize:
 *   userFixedPitchFontOfSize: controlContentFontOfSize: toolTipsFontOfSize: titleBarFontOfSize: paletteFontOfSize:
 *   systemFontOfSize:weight: monospacedDigitSystemFontOfSize:weight: fontWithName:size: fontWithDescriptor:size:
 *   +systemFontSize smallSystemFontSize labelFontSize buttonFontSize
 *   -ascender descender capHeight xHeight leading pointSize italicAngle underlinePosition underlineThickness numberOfGlyphs
 *   -fontName familyName displayName fontDescriptor isFixedPitch isVertical screenFont printerFont copyWithZone:
 * The font families of the display are not here: the Wayland backend answers them itself (WaylandDisplay). */
#include "../objc-proto.h"
extern Class object_getClass(id obj);
extern IMP class_replaceMethod(Class cls, SEL name, IMP imp, const char *types);
extern unsigned char class_addMethod(Class cls, SEL name, IMP imp, const char *types);
extern id class_createInstance(Class cls, unsigned long extra);
extern unsigned long class_getInstanceSize(Class cls);
extern void *class_getInstanceVariable(Class cls, const char *name);
extern long ivar_getOffset(void *ivar);
extern void *dlsym(void *, const char *);
extern const void *CFRetain(const void *);
extern unsigned char CFStringGetCString(const void *, char *, long, unsigned);
extern const void *CFStringCreateWithCString(const void *, const char *, unsigned);
struct mach_header;
extern void _dyld_register_func_for_add_image(void (*func)(const struct mach_header *, long));
#define RTLD_DEFAULT ((void *)-2)
#define UTF8 0x08000100

static Class nsfont;

/* START_FONT_FACE_RESOLVE */
/* The guest asks for the
 * macOS defaults by family name (Helvetica, Helvetica-Bold, Arial, Times,
 * Menlo-Regular, ...). A name nothing can match becomes a missing face further
 * down (Onyx2D), and the free of that half-built font object corrupts the heap.
 * Resolving the family here, before any font object is created, keeps every
 * creator below on an installed face: fontconfig answers the generic name with
 * what the system has, and no missing-face path is left alive. */
static const char *const default_family = "sans";
/* A name with a style suffix stays as it is: CoreText turns the suffix into a weight of the generic family, so
 * "Helvetica-Bold" is not drawn regular. */
static const char *face_alias(const char *name)
{
    static const char *const missing[] = {
        "Helvetica", "HelveticaNeue", "Arial", "ArialMT", "Times", "TimesNewRoman",
        "Times New Roman", "Courier", "Courier New", "Menlo", "Monaco",
        "LucidaGrande", "Lucida Grande", ".LucidaGrandeUI", "San Francisco", "SF Pro Text",
        "SF Pro Display", ".SF NS Text", ".AppleSystemUIFont", ".Helvetica Neue DeskInterface",
    };
    unsigned long i, n;
    if (!name || !name[0]) return default_family;
    for (i = 0; i < sizeof missing / sizeof missing[0]; i++) {
        n = (unsigned long)__builtin_strlen(missing[i]);
        if (!__builtin_strncmp(name, missing[i], n) && name[n] == 0)
            return default_family;
    }
    return name;
}
/* END_FONT_FACE_RESOLVE */

static void *ct(const char *sym) { return dlsym(RTLD_DEFAULT, sym); }
static const void *cfs(const char *s) { return CFStringCreateWithCString(0, s, UTF8); }
static const void *newct(const void *name, double size)
{
    const void *(*mk)(const void *, double, const void *) = ct("CTFontCreateWithName");
    return mk ? mk(name, size > 0 ? size : 13.0, 0) : 0;
}
static id wrap(const void *font)
{
    id o;
    if (!font || !nsfont) return 0;
    o = class_createInstance(nsfont, sizeof(void *));
    if (o) *(const void **)((char *)o + class_getInstanceSize(nsfont)) = font;
    return o;
}
/* START_FONT_INNER */
/* An NSFont that AppKit initialised itself (it has a name) keeps its CTFont in _ctFont and has nothing behind it, and
 * the replaced methods run on it as well; only the wrapper made here has the CTFont after the instance. */
static const void *ivar_value(id self, const char *name)
{
    void *iv = class_getInstanceVariable(nsfont, name);
    return iv ? *(const void *const *)((char *)self + ivar_getOffset(iv)) : 0;
}
static const void *inner(id self)
{
    if (ivar_value(self, "_name")) return ivar_value(self, "_ctFont");
    return *(const void **)((char *)self + class_getInstanceSize(nsfont));
}
/* END_FONT_INNER */
static double metric(id self, const char *sym, double dflt, double scale)
{
    double (*f)(const void *) = ct(sym);
    return f ? f(inner(self)) * scale : dflt;
}

static id by_name(const char *name, double size) { return wrap(newct(cfs(face_alias(name)), size)); }
static id c_system(id s, SEL c, double sz) { return by_name("Helvetica", sz); }
static id c_bold(id s, SEL c, double sz) { return by_name("Helvetica-Bold", sz); }
static id c_fixed(id s, SEL c, double sz) { return by_name("Menlo-Regular", sz); }
/* START_FONT_SYSTEM_WEIGHT */
static id c_system_w(id s, SEL c, double sz, double w)
{
    /* NSFontWeightUltraLight .. NSFontWeightBlack, and the style word CoreText reads each as */
    static const struct { double weight; const char *name; } weights[] = {
        {-0.8, "Helvetica-Thin"},     {-0.6, "Helvetica-ExtraLight"}, {-0.4, "Helvetica-Light"},
        {0.0, "Helvetica"},           {0.23, "Helvetica-Medium"},     {0.3, "Helvetica-SemiBold"},
        {0.4, "Helvetica-Bold"},      {0.56, "Helvetica-ExtraBold"},  {0.62, "Helvetica-Black"},
    };
    unsigned long i, best = 3;
    for (i = 0; i < sizeof weights / sizeof weights[0]; i++)
        if (__builtin_fabs(weights[i].weight - w) < __builtin_fabs(weights[best].weight - w)) best = i;
    return by_name(weights[best].name, sz);
}
/* END_FONT_SYSTEM_WEIGHT */
static id c_name(id s, SEL c, id name, double sz)
{
    char b[256];
    if (name && ct("CFStringGetCString") && CFStringGetCString(name, b, sizeof b, UTF8) && b[0]) return by_name(b, sz);
    return by_name("Helvetica", sz);
}
static id c_desc(id s, SEL c, id desc, double sz)
{
    const void *(*mk)(const void *, double, const void *) = ct("CTFontCreateWithFontDescriptor");
    return wrap(mk && desc ? mk(desc, sz > 0 ? sz : 13.0, 0) : newct(cfs(default_family), sz));
}
static double sz13(id s, SEL c) { return 13.0; }
static double sz11(id s, SEL c) { return 11.0; }
static double sz10(id s, SEL c) { return 10.0; }

static double i_asc(id s, SEL c) { return metric(s, "CTFontGetAscent", 12.0, 1.0); }
static double i_desc(id s, SEL c) { return -metric(s, "CTFontGetDescent", 3.0, 1.0); }
static double i_cap(id s, SEL c) { return metric(s, "CTFontGetCapHeight", 9.0, 1.0); }
static double i_xh(id s, SEL c) { return metric(s, "CTFontGetXHeight", 6.0, 1.0); }
static double i_lead(id s, SEL c) { return metric(s, "CTFontGetLeading", 0.0, 1.0); }
static double i_size(id s, SEL c) { return metric(s, "CTFontGetSize", 13.0, 1.0); }
static double i_ital(id s, SEL c) { return -metric(s, "CTFontGetSlantAngle", 0.0, 1.0); }
static double i_ulp(id s, SEL c) { return metric(s, "CTFontGetUnderlinePosition", -1.0, 1.0); }
static double i_ult(id s, SEL c) { return metric(s, "CTFontGetUnderlineThickness", 1.0, 1.0); }
static unsigned long i_glyphs(id s, SEL c)
{
    long (*f)(const void *) = ct("CTFontGetGlyphCount");
    return f ? (unsigned long)f(inner(s)) : 256;
}
static id i_copy_str(id s, const char *sym)
{
    const void *(*f)(const void *) = ct(sym);
    return f ? (id)f(inner(s)) : (id)cfs(default_family);
}
static id i_fontName(id s, SEL c) { return i_copy_str(s, "CTFontCopyPostScriptName"); }
static id i_family(id s, SEL c) { return i_copy_str(s, "CTFontCopyFamilyName"); }
static id i_display(id s, SEL c) { return i_copy_str(s, "CTFontCopyFullName"); }
static id i_desc_obj(id s, SEL c) { return i_copy_str(s, "CTFontCopyFontDescriptor"); }
static unsigned char i_fixed(id s, SEL c)
{
    char b[128];
    return CFStringGetCString(i_fontName(s, c), b, sizeof b, UTF8) &&
           (__builtin_strstr(b, "Menlo") || __builtin_strstr(b, "Courier") || __builtin_strstr(b, "Monaco") || __builtin_strstr(b, "Mono"));
}
static unsigned char i_no(id s, SEL c) { return 0; }
static id i_self(id s, SEL c) { return s; }
static id i_copy(id s, SEL c, void *zone) { return objc_msgSend(s, S("retain")); }
/* -convertFont:toHaveTrait: is an NSFontManager selector (the guest calls it on the shared manager, not on NSFont),
 * and the no-op stub answered nil, so the browser's font path then freed a half-built font (malloc_report -> _free
 * heap corruption, SIGABRT). The manager is not a font: never return self. Return the argument font when there is
 * one, else an existing font, so the guest never sees nil and never frees garbage. One-shot progress marker. */
extern int dprintf(int, const char *, ...);
/* The one-shot marker proved the selector is dispatched (round 2); the r3e1 canon then stalled before
 * NSApplication run with no marker at all, so the count matters: the first 24 calls print with their number
 * and their answer, and the last line of a stalled run names the call the guest stopped at (or after). */
static int conv_n;
static void conv_mark(const char *who, id font, const char *dflt)
{
    if (conv_n >= 24) return;
    conv_n++;
    dprintf(2, "[appkit-font] #%d convertFont:toHaveTrait: (%s) -> %s\n", conv_n, who, font ? "arg" : dflt);
}
/* START_FONT_CONVERT_TRAIT */
/* bold and unbold (NSBoldFontMask 2, NSUnboldFontMask 4) are a font at another weight, autoreleased; for any other
 * trait the argument is the answer */
static id converted(id font, unsigned int trait)
{
    const void *(*copy)(const void *, double, const void *, unsigned, unsigned) = ct("CTFontCreateCopyWithSymbolicTraits");
    id other;
    if (!(trait & 6) || !copy) return font;
    other = wrap(copy(inner(font), 0, 0, trait & 2, 2));
    return other ? objc_msgSend(other, S("autorelease")) : font;
}
static id i_convert_trait(id s, SEL c, id font, unsigned int trait)
{
    conv_mark("NSFont", font, "self");
    return font ? converted(font, trait) : s;
}
static id i_convert_trait_mgr(id s, SEL c, id font, unsigned int trait)
{
    (void)s;
    conv_mark("NSFontManager", font, default_family);
    return font ? converted(font, trait) : by_name(default_family, 13);
}
/* END_FONT_CONVERT_TRAIT */

#define CM(sel, fn, types) class_replaceMethod(object_getClass(nsfont), S(sel), (IMP)fn, types)
#define IM(sel, fn, types) class_replaceMethod(nsfont, S(sel), (IMP)fn, types)
static int done, mgr_done;
static void try_mgr(void)
{
    Class mgr;
    if (mgr_done) return;
    mgr = objc_getClass("NSFontManager");
    if (!mgr) return;
    class_replaceMethod(mgr, S("convertFont:toHaveTrait:"), (IMP)i_convert_trait_mgr, "@24@0:8@16I20");
    mgr_done = 1;
}
static void try_add(void)
{
    if (done) return;
    nsfont = objc_getClass("NSFont");
    if (!nsfont) return;
    CM("systemFontOfSize:", c_system, "@24@0:8d16");
    CM("boldSystemFontOfSize:", c_bold, "@24@0:8d16");
    CM("messageFontOfSize:", c_system, "@24@0:8d16");
    CM("menuFontOfSize:", c_system, "@24@0:8d16");
    CM("menuBarFontOfSize:", c_system, "@24@0:8d16");
    CM("labelFontOfSize:", c_system, "@24@0:8d16");
    CM("userFontOfSize:", c_system, "@24@0:8d16");
    CM("controlContentFontOfSize:", c_system, "@24@0:8d16");
    CM("toolTipsFontOfSize:", c_system, "@24@0:8d16");
    CM("titleBarFontOfSize:", c_system, "@24@0:8d16");
    CM("paletteFontOfSize:", c_system, "@24@0:8d16");
    CM("userFixedPitchFontOfSize:", c_fixed, "@24@0:8d16");
    CM("systemFontOfSize:weight:", c_system_w, "@32@0:8d16d24");
    CM("monospacedDigitSystemFontOfSize:weight:", c_system_w, "@32@0:8d16d24");
    CM("fontWithName:size:", c_name, "@32@0:8@16d24");
    CM("fontWithDescriptor:size:", c_desc, "@32@0:8@16d24");
    CM("systemFontSize", sz13, "d16@0:8");
    CM("buttonFontSize", sz13, "d16@0:8");
    CM("smallSystemFontSize", sz11, "d16@0:8");
    CM("labelFontSize", sz10, "d16@0:8");
    IM("ascender", i_asc, "d16@0:8");
    IM("descender", i_desc, "d16@0:8");
    IM("capHeight", i_cap, "d16@0:8");
    IM("xHeight", i_xh, "d16@0:8");
    IM("leading", i_lead, "d16@0:8");
    IM("pointSize", i_size, "d16@0:8");
    IM("italicAngle", i_ital, "d16@0:8");
    IM("underlinePosition", i_ulp, "d16@0:8");
    IM("underlineThickness", i_ult, "d16@0:8");
    IM("numberOfGlyphs", i_glyphs, "Q16@0:8");
    IM("fontName", i_fontName, "@16@0:8");
    IM("familyName", i_family, "@16@0:8");
    IM("displayName", i_display, "@16@0:8");
    IM("fontDescriptor", i_desc_obj, "@16@0:8");
    IM("isFixedPitch", i_fixed, "c16@0:8");
    IM("isVertical", i_no, "c16@0:8");
    IM("screenFont", i_self, "@16@0:8");
    IM("printerFont", i_self, "@16@0:8");
    IM("copyWithZone:", i_copy, "@24@0:8^v16");
    IM("convertFont:toHaveTrait:", i_convert_trait, "@24@0:8@16I20");
    done = 1;
    try_mgr();
}
static void on_image(const struct mach_header *mh, long slide) { (void)mh; (void)slide; try_add(); try_mgr(); }

__attribute__((constructor)) static void appkit_extras_font(void)
{
    try_add();
    try_mgr();
    _dyld_register_func_for_add_image(on_image);
}
