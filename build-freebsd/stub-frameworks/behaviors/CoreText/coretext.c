/* CoreText behaviour (CoreText and CoreTextExtras): minimal real objects instead of NULL.
 *
 * The generated stub image answered NULL from every Create/Copy function; a browser reads the answer as an object
 * (CFDictionaryGetValue(CTFontCopyTraits(font), key) crashed at address 0). Here a CTFont is a CFDictionary holding
 * the name, the size and the CGFont that draws it, a CTFontDescriptor a CFDictionary of attributes (the real NS*
 * attribute key strings), a font collection a CFArray of descriptors. Every CTFont and CTFontDescriptor call of this
 * file accepts those objects, and a NULL or foreign argument gets the default font. Glyphs, metrics, tables and
 * outlines are the face's; there is no shaping. Text a face has no glyphs for, and the cascade list, are answered with
 * the installed faces that have them. A family of a variable font has one face per weight of its wght axis,
 * any other family the one face its name resolves to; variations and weights asked through a descriptor or a symbolic
 * trait move the axes of that face. A family or font name that no installed face carries matches nothing, and a font
 * reports the names of the face that draws it.
 * Only CoreFoundation symbols are referenced directly (flat lookup); CoreGraphics ones through dlsym when present. */
typedef const void *CFTypeRef;
typedef const void *CFStringRef;
typedef const void *CFDictionaryRef;
typedef void *CFMutableDictionaryRef;
typedef const void *CFArrayRef;
typedef const void *CFAllocatorRef;
typedef const void *CFNumberRef;
typedef long CFIndex;
typedef unsigned char Boolean;
typedef unsigned int CFStringEncoding;
typedef unsigned short UniChar;
typedef unsigned short CGGlyph;
typedef double CGFloat;
typedef struct { CGFloat x, y, w, h; } Rect;
typedef struct { CFIndex location, length; } CFRange;

/* arrays, not pointers: these symbols are the callback structures, and a pointer declaration would pass their first
 * word (0), making dictionaries that compare keys by address and retain nothing */
extern const char kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[], kCFTypeArrayCallBacks[];
extern CFMutableDictionaryRef CFDictionaryCreateMutable(CFAllocatorRef, CFIndex, const void *, const void *);
extern CFDictionaryRef CFDictionaryCreateCopy(CFAllocatorRef, CFDictionaryRef);
extern CFMutableDictionaryRef CFDictionaryCreateMutableCopy(CFAllocatorRef, CFIndex, CFDictionaryRef);
extern void CFDictionarySetValue(CFMutableDictionaryRef, const void *, const void *);
extern const void *CFDictionaryGetValue(CFDictionaryRef, const void *);
extern unsigned long CFGetTypeID(CFTypeRef);
extern unsigned long CFDictionaryGetTypeID(void);
extern unsigned long CFStringGetTypeID(void);
extern unsigned long CFNumberGetTypeID(void);
extern CFIndex CFDictionaryGetCount(CFDictionaryRef);
extern void CFDictionaryGetKeysAndValues(CFDictionaryRef, const void **, const void **);
extern CFTypeRef CFRetain(CFTypeRef);
extern void CFRelease(CFTypeRef);
extern CFNumberRef CFNumberCreate(CFAllocatorRef, long, const void *);
extern Boolean CFNumberGetValue(CFNumberRef, long, void *);
extern CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char *, CFStringEncoding);
extern Boolean CFStringGetCString(CFStringRef, char *, CFIndex, CFStringEncoding);
extern CFArrayRef CFArrayCreate(CFAllocatorRef, const void **, CFIndex, const void *);
extern void *CFCharacterSetCreateMutable(CFAllocatorRef);
extern void CFCharacterSetAddCharactersInRange(void *, CFRange);
extern CFStringRef CFStringCreateWithCharacters(CFAllocatorRef, const UniChar *, CFIndex);
extern CFIndex CFStringGetLength(CFStringRef);
extern void CFStringGetCharacters(CFStringRef, CFRange, UniChar *);
extern CFIndex CFArrayGetCount(CFArrayRef);
extern const void *CFArrayGetValueAtIndex(CFArrayRef, CFIndex);
extern void *malloc(unsigned long);
extern void free(void *);
extern long CFStringCompare(CFStringRef, CFStringRef, unsigned long);
extern CFIndex CFDataGetLength(CFTypeRef);
extern const unsigned char *CFDataGetBytePtr(CFTypeRef);
extern void *dlsym(void *, const char *);
#define UTF8 0x08000100
#define RTLD_DEFAULT ((void *)-2)
#define CFSTR(s) ((CFStringRef)__builtin___CFStringMakeConstantString(s))
// START_CT_KEYS
#ifdef BEHAVIOR_REEXPORTED
/* the image reexports CoreText: take the keys from it instead of shadowing them */
#define K(var, text) extern CFStringRef var
#else
#define K(var, text) CFStringRef var = CFSTR(text)
#endif
// END_CT_KEYS

/* the attribute and trait keys (the values the real framework uses) */
K(kCTFontNameAttribute, "NSFontNameAttribute");
K(kCTFontDisplayNameAttribute, "NSFontVisibleNameAttribute");
K(kCTFontFamilyNameAttribute, "NSFontFamilyAttribute");
K(kCTFontStyleNameAttribute, "NSFontFaceAttribute");
K(kCTFontSizeAttribute, "NSFontSizeAttribute");
K(kCTFontTraitsAttribute, "NSCTFontTraitsAttribute");
K(kCTFontSymbolicTrait, "NSCTFontSymbolicTrait");
K(kCTFontWeightTrait, "NSCTFontWeightTrait");
K(kCTFontWidthTrait, "NSCTFontWidthTrait");
K(kCTFontSlantTrait, "NSCTFontSlantTrait");

/* private keys of the CTFont dictionary: constants, so there is nothing to initialise and nothing to race */
#define kFontName CFSTR("CTFakeFontName")
#define kFontSize CFSTR("CTFakeFontSize")
#define kFontFace CFSTR("CTFakeFontFace")
#define kFontFamily CFSTR("CTFakeFontFamily")
#define kFontStyle CFSTR("CTFakeFontStyle")
/* the value of kCTFontVariationAttribute, which the reexporting images define, and that of AppKit's
 * NSFontVariationAttribute, which is the same key on macOS */
#define kVariationKey CFSTR("kCTFontVariationAttribute")
#define kAppKitVariationKey CFSTR("NSCTFontVariationAttribute")
static CFStringRef cstr(const char *s) { return CFStringCreateWithCString(0, s, UTF8); }
static CFMutableDictionaryRef newdict(void)
{
    return CFDictionaryCreateMutable(0, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
}
static CFNumberRef dnum(double v) { return CFNumberCreate(0, 6 /* kCFNumberDoubleType */, &v); }
static CFNumberRef inum(int v) { return CFNumberCreate(0, 3 /* kCFNumberSInt32Type */, &v); }
static int isdict(CFTypeRef o) { return o && CFGetTypeID(o) == CFDictionaryGetTypeID(); }

// START_CT_FACE_RESOLVE
/* The guest asks for the macOS defaults by family name (Helvetica,
 * Helvetica-Bold, Arial, Times, Menlo, ...). A name the
 * system cannot match becomes a missing face in Onyx2D, whose half-built font
 * object is then freed (heap corruption). Resolving it here, before any CTFont
 * or CTFontDescriptor object is made, keeps every creator on an installed face:
 * the generic name is answered by fontconfig with what the system has.
 * The AppKitExtras font shim resolves the NSFont creators the same way. */
static CFStringRef default_name(void) { return CFSTR("sans"); }
static CFStringRef default_family(void);   /* the family of the face that name opens */
/* START_CT_WEIGHT_NAMES */
/* the generic family at the weight a style suffix names (Onyx2D reads the same words): "Helvetica-Bold" must not draw
 * regular */
static CFStringRef weighted_default(const char *style)
{
    /* a longer word comes before the word it contains */
    static const struct { const char *word; CFStringRef name; } weights[] = {
        {"ultralight", CFSTR("sans:extralight")}, {"extralight", CFSTR("sans:extralight")},
        {"semibold", CFSTR("sans:semibold")},     {"demibold", CFSTR("sans:semibold")},
        {"extrabold", CFSTR("sans:extrabold")},   {"ultrabold", CFSTR("sans:extrabold")},
        {"thin", CFSTR("sans:thin")},             {"light", CFSTR("sans:light")},
        {"medium", CFSTR("sans:medium")},         {"bold", CFSTR("sans:bold")},
        {"black", CFSTR("sans:black")},           {"heavy", CFSTR("sans:black")},
    };
    char low[64];
    unsigned long i;
    for (i = 0; style[i] && i < sizeof low - 1; i++)
        low[i] = style[i] >= 'A' && style[i] <= 'Z' ? style[i] + 32 : style[i];
    low[i] = 0;
    for (i = 0; i < sizeof weights / sizeof weights[0]; i++)
        if (__builtin_strstr(low, weights[i].word)) return weights[i].name;
    return default_name();
}
/* the generic family at some weight: "sans" or "sans:..." */
static int is_generic(CFStringRef name)
{
    char b[64];
    return CFStringGetCString(name, b, sizeof b, UTF8) && !__builtin_strncmp(b, "sans", 4) && (b[4] == 0 || b[4] == ':');
}
/* END_CT_WEIGHT_NAMES */
static CFStringRef face_alias(CFStringRef name)
{
    static const char *const missing[] = {
        "Helvetica", "HelveticaNeue", "Arial", "ArialMT", "Times", "TimesNewRoman",
        "Times New Roman", "Courier", "Courier New", "Menlo", "Monaco",
        "LucidaGrande", "Lucida Grande", ".LucidaGrandeUI", "San Francisco", "SF Pro Text",
        "SF Pro Display", ".SF NS Text", ".AppleSystemUIFont", ".Helvetica Neue DeskInterface", "sans",
    };
    char b[256];
    unsigned long i, n;
    if (!name || CFGetTypeID(name) != CFStringGetTypeID()) return default_name();
    if (!CFStringGetCString(name, b, sizeof b, UTF8)) return default_name();
    for (i = 0; i < sizeof missing / sizeof missing[0]; i++) {
        n = (unsigned long)__builtin_strlen(missing[i]);
        if (!__builtin_strncmp(b, missing[i], n) && (b[n] == 0 || b[n] == '-' || b[n] == ' '))
            return b[n] ? weighted_default(b + n + 1) : default_name();
    }
    return name;
}
// END_CT_FACE_RESOLVE

/* An NSFont (AppKitExtras font.c) keeps its CTFont in _ctFont; CTFontRef parameters are often NSFont casts. */
extern void *objc_getClass(const char *);
extern void *object_getClass(const void *);
extern void *class_getInstanceVariable(void *, const char *);
extern long ivar_getOffset(void *);
/* START_CT_UNWRAP */
extern void *sel_registerName(const char *);
extern unsigned char class_respondsToSelector(void *, void *);
extern void *class_createInstance(void *, unsigned long);
extern void *objc_msgSend(void *, void *, ...);
/* an object ivar of the instance, 0 when the class has none of that name */
static CFTypeRef ivar_value(CFTypeRef o, void *cls, const char *name)
{
    void *iv = class_getInstanceVariable(cls, name);
    return iv ? *(const CFTypeRef *)((const char *)o + ivar_getOffset(iv)) : 0;
}
static CFTypeRef unwrap(CFTypeRef o)
{
    void *nf, *cls, *sel;
    CFTypeRef in;
    int guard;
    if (!o) return o;
    nf = objc_getClass("NSFont");
    if (!nf) return o;
    sel = sel_registerName("_ctFontBridge");
    for (guard = 0; guard < 4; guard++) {
        cls = object_getClass(o);
        if (class_respondsToSelector(cls, sel))
            in = ((CFTypeRef (*)(void *, void *))objc_msgSend)((void *)o, sel);
        else if (cls == nf)
            /* NSFont before font.c installed the bridge */
            in = ivar_value(o, nf, "_ctFont");
        else
            return o;
        /* an NSFont without a CTFont is no font, as NULL is */
        if (!in || in == o) return in;
        o = in;
    }
    return o;
}
/* END_CT_UNWRAP */
static CFStringRef font_name(CFTypeRef font)
{
    CFStringRef n = 0;
    font = unwrap(font);
    if (isdict(font)) {
        n = CFDictionaryGetValue(font, kFontName);
        if (!n) n = CFDictionaryGetValue(font, kCTFontNameAttribute);
    }
    return n && CFGetTypeID(n) == CFStringGetTypeID() ? n : default_name();
}
static double font_size(CFTypeRef font)
{
    double v = 0;
    CFNumberRef n;
    font = unwrap(font);
    if (isdict(font) && (n = CFDictionaryGetValue(font, kFontSize)) && CFNumberGetValue(n, 6, &v) && v > 0)
        return v;
    return 12.0;
}
static CFStringRef family_of(CFStringRef name)
{
    char b[256];
    char *d;
    name = face_alias(name);
    if (!CFStringGetCString(name, b, sizeof b, UTF8)) return CFRetain(default_family());
    if ((d = __builtin_strchr(b, '-'))) *d = 0;
    if ((d = __builtin_strchr(b, ':'))) *d = 0;
    return __builtin_strcmp(b, "sans") ? cstr(b) : CFRetain(default_family());
}
/* START_CT_FACE */
/* A CTFont holds the CGFont that draws it. CoreGraphics and Onyx2D are reached through dlsym. */
typedef const void *CGFontRef;
typedef struct { CGFloat a, b, c, d, tx, ty; } Transform;
typedef struct { int weight, width, italic, monospaced; } FaceTraits;
typedef struct { unsigned tag; double minimum, def, maximum; char name[64]; } FaceAxis;
static void *sym(const char *name) { return dlsym(RTLD_DEFAULT, name); }
/* store an object that the caller owns: the dictionary keeps it */
static void put(CFMutableDictionaryRef d, const void *key, CFTypeRef owned)
{
    if (!owned) return;
    CFDictionarySetValue(d, key, owned);
    CFRelease(owned);
}
static void put_named(CFMutableDictionaryRef d, const char *key, CFTypeRef owned)
{
    CFStringRef k = cstr(key);
    put(d, k, owned);
    CFRelease(k);
}
static CGFontRef open_face(CFStringRef name)
{
    CGFontRef (*mk)(CFStringRef) = sym("CGFontCreateWithFontName");
    CGFontRef face = mk ? mk(name) : 0;
    /* text code expects a font for every name */
    return face || !mk ? face : mk(default_name());
}
static CGFontRef face_of(CFTypeRef font)
{
    font = unwrap(font);
    return isdict(font) ? CFDictionaryGetValue(font, kFontFace) : 0;
}
static CFStringRef face_string(CGFontRef face, const char *copier)
{
    CFStringRef (*copy)(CGFontRef) = face ? sym(copier) : 0;
    return copy ? copy(face) : 0;
}
static CFStringRef default_family(void)
{
    static CFStringRef family;
    if (!family) {
        CGFontRef face = open_face(default_name());
        family = face_string(face, "O2FontCopyFamilyName");
        if (face) CFRelease(face);
    }
    return family ? family : default_name();
}
/* points per font unit, 0 without a face */
static double face_scale(CGFontRef face, double size)
{
    int (*upem)(CGFontRef) = face ? sym("CGFontGetUnitsPerEm") : 0;
    int units = upem ? upem(face) : 0;
    return units > 0 ? size / units : 0;
}
static int face_traits(CGFontRef face, FaceTraits *t)
{
    Boolean (*get)(CGFontRef, FaceTraits *) = face ? sym("O2FontGetTraits") : 0;
    return get && get(face, t);
}
static unsigned symbolic_of(CGFontRef face)
{
    FaceTraits t;
    if (!face_traits(face, &t)) return 0;
    return (t.italic ? 1u : 0) | (t.weight >= 600 ? 2u : 0) | (t.width > 5 ? 1u << 5 : 0)
           | (t.width < 5 ? 1u << 6 : 0) | (t.monospaced ? 1u << 10 : 0);
}
static double slant_of(CGFontRef face)
{
    CGFloat (*angle)(CGFontRef) = face ? sym("CGFontGetItalicAngle") : 0;
    return angle ? angle(face) : 0;
}
/* END_CT_FACE */

/* START_CT_NAMES */
/* the names and the character map are read from the face's own tables */
static CFTypeRef face_table(CGFontRef face, unsigned tag)
{
    CFTypeRef (*copy)(CGFontRef, unsigned) = face ? sym("CGFontCopyTableForTag") : 0;
    return copy ? copy(face, tag) : 0;
}
static unsigned be16(const unsigned char *p) { return (unsigned)(p[0] << 8 | p[1]); }
static unsigned be32(const unsigned char *p) { return be16(p) << 16 | be16(p + 2); }
/* string `id` of a name table as UTF-16 units, 0 when there is none. Windows records win over Unicode ones, a Macintosh
 * Roman record is taken only when it is plain ASCII. */
static long name_record(const unsigned char *t, long len, unsigned id, UniChar *out, long cap)
{
    long i, j, count, strings, size = 0;
    const unsigned char *best = 0;
    int best_rank = 0;
    if (len < 6) return 0;
    count = be16(t + 2);
    strings = be16(t + 4);
    for (i = 0; i < count && 6 + 12 * (i + 1) <= len; i++) {
        const unsigned char *r = t + 6 + 12 * i;
        unsigned platform = be16(r), encoding = be16(r + 2), language = be16(r + 4);
        long n = be16(r + 8), at = strings + be16(r + 10);
        int rank = platform == 3 && (encoding == 1 || encoding == 10) ? (language == 0x409 ? 4 : 3)
                   : platform == 0 ? 2 : platform == 1 && encoding == 0 ? 1 : 0;
        if (be16(r + 6) != id || rank <= best_rank || !n || at + n > len) continue;
        if (rank == 1) {
            for (j = 0; j < n && t[at + j] < 0x80; j++) {}
            if (j < n) continue;
        }
        best = t + at;
        size = n;
        best_rank = rank;
    }
    if (best_rank == 1)
        for (i = 0; i < size && i < cap; i++) out[i] = best[i];
    else
        for (i = 0; 2 * i + 1 < size && i < cap; i++) out[i] = (UniChar)be16(best + 2 * i);
    return i;
}
static CFStringRef face_name(CGFontRef face, unsigned id)
{
    CFTypeRef table = face_table(face, 0x6e616d65 /* 'name' */);
    UniChar text[256];
    long n = table ? name_record(CFDataGetBytePtr(table), CFDataGetLength(table), id, text, 256) : 0;
    if (table) CFRelease(table);
    return n ? CFStringCreateWithCharacters(0, text, n) : 0;
}
/* START_CT_VARIATION */
#define WGHT 0x77676874u   /* 'wght' */
static unsigned long face_axes(CGFontRef face, FaceAxis *axes, unsigned long capacity)
{
    unsigned long (*get)(CGFontRef, FaceAxis *, unsigned long) = face ? sym("O2FontGetVariationAxes") : 0;
    return get ? get(face, axes, capacity) : 0;
}
/* the range of the wght axis, 0 for a font without one */
static int wght_range(CGFontRef face, double *minimum, double *maximum)
{
    FaceAxis axes[16];
    unsigned long i, n = face_axes(face, axes, 16);
    for (i = 0; i < n && i < 16; i++)
        if (axes[i].tag == WGHT) {
            *minimum = axes[i].minimum;
            *maximum = axes[i].maximum;
            return 1;
        }
    return 0;
}
/* the face at other axis coordinates, owned; the face itself when there is nothing to move */
static CGFontRef vary(CGFontRef face, const unsigned *tags, const double *values, unsigned long count)
{
    CGFontRef (*copy)(CGFontRef, const unsigned *, const double *, unsigned long) =
        face ? sym("O2FontCreateCopyWithVariations") : 0;
    return copy ? copy(face, tags, values, count) : face ? CFRetain(face) : 0;
}
static CGFontRef at_weight(CGFontRef face, double weight)
{
    unsigned tag = WGHT;
    return vary(face, &tag, &weight, 1);
}
/* {axis tag: coordinate} of a variable face, as CTFontCopyVariation reports it; empty for any other */
static CFMutableDictionaryRef variation_of(CGFontRef face)
{
    unsigned long (*get)(CGFontRef, double *, unsigned long) = face ? sym("O2FontGetVariationCoordinates") : 0;
    CFMutableDictionaryRef d = newdict();
    FaceAxis axes[16];
    double values[16];
    unsigned long i, n = get ? get(face, values, 16) : 0;
    if (!n || n > 16 || face_axes(face, axes, 16) != n) return d;
    for (i = 0; i < n; i++) {
        CFNumberRef tag = inum((int)axes[i].tag), value = dnum(values[i]);
        CFDictionarySetValue(d, tag, value);
        CFRelease(tag);
        CFRelease(value);
    }
    return d;
}
/* name ID 4 is the full name of the default instance only: a variable face is its family and style */
static CFStringRef full_name(CGFontRef face)
{
    FaceAxis axes[1];
    char b[512];
    CFStringRef family, style;
    int ok;
    if (!face_axes(face, axes, 1)) return face_name(face, 4);
    family = face_string(face, "O2FontCopyFamilyName");
    style = face_string(face, "O2FontCopyStyleName");
    ok = family && style && CFStringGetCString(family, b, 256, UTF8);
    if (ok) {
        unsigned long n = __builtin_strlen(b);
        b[n] = ' ';
        ok = CFStringGetCString(style, b + n + 1, (CFIndex)(sizeof b - n - 1), UTF8);
    }
    if (family) CFRelease(family);
    if (style) CFRelease(style);
    return ok ? cstr(b) : face_name(face, 4);
}
/* END_CT_VARIATION */
static int same_name(CFStringRef name, CFStringRef owned)
{
    int same = owned && !CFStringCompare(name, owned, 1 /* case-insensitive */);
    if (owned) CFRelease(owned);
    return same;
}
/* The face a font name asks for, owned, or 0 when nothing installed carries that name. fontconfig always answers with
 * some face, so its answer counts only when that face has the name; the macOS defaults are what the shim stands in for.
 * family_only: matching by family looks at family names, not at PostScript or full names. */
static CGFontRef face_named(CFStringRef name, int family_only)
{
    CFStringRef alias;
    CGFontRef face;
    if (!name || CFGetTypeID(name) != CFStringGetTypeID()) return 0;
    alias = face_alias(name);
    face = open_face(alias);
    if (!face || is_generic(alias) || !CFStringCompare(name, default_name(), 1)) return face;
    if (same_name(name, face_string(face, "O2FontCopyFamilyName")) || same_name(name, face_name(face, 1))
        || same_name(name, face_name(face, 16))
        || (!family_only && (same_name(name, face_string(face, "O2FontCopyPostScriptName"))
                             || same_name(name, full_name(face)))))
        return face;
    CFRelease(face);
    return 0;
}
/* END_CT_NAMES */

static const double weight_traits[9] = {-0.8, -0.6, -0.4, 0, 0.23, 0.3, 0.4, 0.56, 0.62};   /* OS/2 100..900 */
static CFDictionaryRef make_traits(CGFontRef face)
{
    CFMutableDictionaryRef t = newdict();
    FaceTraits f;
    double weight = 0, width = 0;
    if (face_traits(face, &f)) {
        int i = (f.weight + 50) / 100 - 1;
        weight = weight_traits[i < 0 ? 0 : i > 8 ? 8 : i];
        width = (f.width - 5) * 0.1;
    }
    put(t, kCTFontSymbolicTrait, inum((int)symbolic_of(face)));
    put(t, kCTFontWeightTrait, dnum(weight));
    put(t, kCTFontWidthTrait, dnum(width));
    put(t, kCTFontSlantTrait, dnum(-slant_of(face) / 180));
    return t;
}
static CFMutableDictionaryRef make_font(CFStringRef name, double size)
{
    CFMutableDictionaryRef f = newdict();
    name = face_alias(name);
    CFDictionarySetValue(f, kFontName, name);
    put(f, kFontSize, dnum(size > 0 ? size : 12.0));
    put(f, kFontFace, open_face(name));
    return f;
}
/* the font of a face that did not come from a name: a graphics font or font data */
static CFMutableDictionaryRef face_font(CGFontRef face, double size)
{
    CFMutableDictionaryRef f = newdict();
    CFStringRef name = face_string(face, "O2FontCopyPostScriptName");
    CFDictionarySetValue(f, kFontName, name ? name : default_name());
    if (name) CFRelease(name);
    put(f, kFontSize, dnum(size > 0 ? size : 12.0));
    CFDictionarySetValue(f, kFontFace, face);
    put(f, kFontFamily, face_string(face, "O2FontCopyFamilyName"));
    put(f, kFontStyle, face_string(face, "O2FontCopyStyleName"));
    return f;
}
/* the same font at another size: the face comes along, whatever it was made from */
static CFMutableDictionaryRef copy_font(CFTypeRef font, double size)
{
    CFMutableDictionaryRef c;
    font = unwrap(font);
    if (!isdict(font) || !CFDictionaryGetValue(font, kFontName))
        return make_font(font_name(font), size > 0 ? size : font_size(font));
    c = CFDictionaryCreateMutableCopy(0, 0, font);
    if (size > 0) put(c, kFontSize, dnum(size));
    return c;
}
static CFStringRef copy_family(CFTypeRef font)
{
    CFStringRef v;
    font = unwrap(font);
    v = isdict(font) ? CFDictionaryGetValue(font, kFontFamily) : 0;
    if (v) return CFRetain(v);
    v = face_string(face_of(font), "O2FontCopyFamilyName");
    return v ? v : family_of(font_name(font));
}
static CFStringRef copy_style(CFTypeRef font)
{
    CFStringRef v;
    font = unwrap(font);
    v = isdict(font) ? CFDictionaryGetValue(font, kFontStyle) : 0;
    if (v) return CFRetain(v);
    v = face_string(face_of(font), "O2FontCopyStyleName");
    return v ? v : CFSTR("Regular");
}
/* START_CT_REPORTED_NAMES */
/* macOS reports the names of the face that draws: a caller tells a substitute from what it asked for by them */
static CFStringRef copy_ps_name(CFTypeRef font)
{
    CFStringRef v = face_string(face_of(font), "O2FontCopyPostScriptName");
    return v ? v : CFRetain(font_name(font));
}
static CFStringRef copy_full_name(CFTypeRef font)
{
    CFStringRef v = full_name(face_of(font));
    return v ? v : copy_ps_name(font);
}
/* END_CT_REPORTED_NAMES */
/* START_CT_NAME_TRAITS */
static CFDictionaryRef traits_of_name(CFStringRef name)
{
    static const struct { const char *name; int weight; } generic[] = {
        {"sans:thin", 100}, {"sans:extralight", 200}, {"sans:light", 300}, {"sans:medium", 500}, {"sans:semibold", 600},
        {"sans:bold", 700}, {"sans:extrabold", 800}, {"sans:black", 900},
    };
    CFMutableDictionaryRef t = (CFMutableDictionaryRef)make_traits(0);
    char b[64];
    unsigned long i;
    if (CFStringGetCString(name, b, sizeof b, UTF8))
        for (i = 0; i < sizeof generic / sizeof generic[0]; i++)
            if (!__builtin_strcmp(b, generic[i].name)) {
                put(t, kCTFontWeightTrait, dnum(weight_traits[generic[i].weight / 100 - 1]));
                put(t, kCTFontSymbolicTrait, inum(generic[i].weight >= 600 ? 2 : 0));
            }
    return t;
}
/* END_CT_NAME_TRAITS */
static CFMutableDictionaryRef make_desc(CFStringRef name, double size)
{
    CFMutableDictionaryRef d = newdict();
    name = face_alias(name);
    CFDictionarySetValue(d, kCTFontNameAttribute, name);
    CFDictionarySetValue(d, kCTFontDisplayNameAttribute, name);
    put(d, kCTFontFamilyNameAttribute, family_of(name));
    CFDictionarySetValue(d, kCTFontStyleNameAttribute, CFSTR("Regular"));
    if (size > 0) put(d, kCTFontSizeAttribute, dnum(size));
    put(d, kCTFontTraitsAttribute, traits_of_name(name));
    return d;
}
/* the descriptor of a font carries its face, so that a font made from it draws the same glyphs */
static void describe(CFMutableDictionaryRef d, CFTypeRef font, CGFontRef face)
{
    CFDictionarySetValue(d, kFontFace, face);
    put(d, kCTFontNameAttribute, copy_ps_name(font));
    put(d, kCTFontDisplayNameAttribute, copy_full_name(font));
    put(d, kCTFontFamilyNameAttribute, copy_family(font));
    put(d, kCTFontStyleNameAttribute, copy_style(font));
    put(d, kCTFontTraitsAttribute, make_traits(face));
    {
        CFMutableDictionaryRef variation = variation_of(face);
        if (CFDictionaryGetCount(variation)) CFDictionarySetValue(d, kVariationKey, variation);
        CFRelease(variation);
    }
}
static CFMutableDictionaryRef font_desc(CFTypeRef font)
{
    CFMutableDictionaryRef d = make_desc(font_name(font), font_size(font));
    CGFontRef face = face_of(font);
    if (face) describe(d, font, face);
    return d;
}
/* START_CT_ASKED */
/* the OS/2 weight the traits of the attributes ask for, 0 when they ask for none */
static int asked_weight(CFDictionaryRef attrs)
{
    CFDictionaryRef t = CFDictionaryGetValue(attrs, kCTFontTraitsAttribute);
    CFNumberRef n;
    double w = 0;
    int symbolic = 0, has, i, best = 3;
    if (!isdict(t)) return 0;
    n = CFDictionaryGetValue(t, kCTFontWeightTrait);
    has = n && CFNumberGetValue(n, 6, &w);
    if (has && w != 0) {
        for (i = 0; i < 9; i++)
            if (__builtin_fabs(weight_traits[i] - w) < __builtin_fabs(weight_traits[best] - w)) best = i;
        return (best + 1) * 100;
    }
    n = CFDictionaryGetValue(t, kCTFontSymbolicTrait);
    if (n && CFNumberGetValue(n, 3, &symbolic) && (symbolic & 2)) return 700;
    /* weight 0 asks for regular, unless it came along with a name, which says more */
    return has && !CFDictionaryGetValue(attrs, kCTFontNameAttribute) ? 400 : 0;
}
static CFDictionaryRef asked_variation(CFDictionaryRef attrs)
{
    CFDictionaryRef v = CFDictionaryGetValue(attrs, kVariationKey);
    return v ? v : CFDictionaryGetValue(attrs, kAppKitVariationKey);
}
/* The face with what the attributes ask of it, owned: their variation dictionary {axis tag: value}, or else, when
 * they name no face of their own, the weight of their traits. */
static CGFontRef face_asked(CGFontRef face, CFDictionaryRef attrs, int weight_too)
{
    CFDictionaryRef variation = asked_variation(attrs);
    int weight;
    if (isdict(variation)) {
        const void *keys[32], *values[32];
        unsigned tags[32];
        double coords[32];
        CFIndex i, count = CFDictionaryGetCount(variation);
        unsigned long n = 0;
        if (count > 0 && count <= 32) {
            CFDictionaryGetKeysAndValues(variation, keys, values);
            for (i = 0; i < count; i++) {
                long long tag;
                if (CFGetTypeID(keys[i]) != CFNumberGetTypeID() || CFGetTypeID(values[i]) != CFNumberGetTypeID()
                    || !CFNumberGetValue(keys[i], 4 /* kCFNumberSInt64Type */, &tag)) continue;
                if (!CFNumberGetValue(values[i], 6, &coords[n])) continue;
                tags[n++] = (unsigned)tag;
            }
        }
        return vary(face, tags, coords, n);
    }
    if (weight_too && (weight = asked_weight(attrs)) > 0) return at_weight(face, weight);
    return face ? CFRetain(face) : 0;
}
/* gives the font another face; takes the face over */
static CFMutableDictionaryRef with_face(CFMutableDictionaryRef font, CGFontRef face)
{
    CGFontRef old = CFDictionaryGetValue(font, kFontFace);
    if (face && face != old) {
        CFMutableDictionaryRef f = face_font(face, font_size(font));
        CFRelease(font);
        font = f;
    }
    if (face) CFRelease(face);
    return font;
}
/* the font with what the attributes ask of it: a face they carry, then variations and weight; takes the font over */
static CFMutableDictionaryRef asked_font(CFMutableDictionaryRef font, CFTypeRef attrs)
{
    CGFontRef face;
    if (!isdict(attrs)) return font;
    face = CFDictionaryGetValue(attrs, kFontFace);
    if (face) font = with_face(font, CFRetain(face));
    return with_face(font, face_asked(CFDictionaryGetValue(font, kFontFace), attrs, !face));
}
/* END_CT_ASKED */
/* START_CT_MATCH */
/* a descriptor of an installed face: the asked attributes with the names and traits of the face; takes the face over */
static CFMutableDictionaryRef resolved_desc(CFDictionaryRef asked, CGFontRef face)
{
    CFMutableDictionaryRef font = face_font(face, 0);
    CFMutableDictionaryRef d = asked ? CFDictionaryCreateMutableCopy(0, 0, asked) : newdict();
    describe(d, font, face);
    CFRelease(font);
    CFRelease(face);
    return d;
}
/* what the descriptor asks for, owned; 0 when no installed face carries the name it gives */
static CFTypeRef matching_desc(CFTypeRef desc)
{
    CFStringRef name, family;
    CGFontRef face;
    if (!isdict(desc)) return make_desc(0, 0);
    face = CFDictionaryGetValue(desc, kFontFace);
    if (face) {   /* a concrete face already; a variation asked of it moves it */
        if (!asked_variation(desc)) return CFRetain(desc);
        return resolved_desc(desc, face_asked(face, desc, 0));
    }
    name = CFDictionaryGetValue(desc, kCTFontNameAttribute);
    if (!name) name = CFDictionaryGetValue(desc, kCTFontDisplayNameAttribute);
    family = CFDictionaryGetValue(desc, kCTFontFamilyNameAttribute);
    /* only traits or a size: the default face */
    face = name ? face_named(name, 0) : family ? face_named(family, 1) : open_face(default_name());
    if (face) {
        CGFontRef asked = face_asked(face, desc, 1);
        CFRelease(face);
        face = asked;
    }
    return face ? resolved_desc(desc, face) : 0;
}
/* END_CT_MATCH */
/* START_CT_FAMILY */
/* The descriptors of the family of a face: one per weight of a variable font, else the face itself. A caller picks the
 * weight it wants among them. Takes the face over. */
static CFArrayRef family_descs(CGFontRef face)
{
    const void *v[9];
    double lo, hi;
    int w, n = 0, i;
    CFArrayRef a;
    if (wght_range(face, &lo, &hi))
        for (w = 100; w <= 900; w += 100)
            if (w >= lo && w <= hi) v[n++] = resolved_desc(0, at_weight(face, w));
    if (!n) v[n++] = resolved_desc(0, CFRetain(face));
    CFRelease(face);
    a = CFArrayCreate(0, v, n, kCFTypeArrayCallBacks);
    for (i = 0; i < n; i++) CFRelease(v[i]);
    return a;
}
/* END_CT_FAMILY */
static CFArrayRef empty_array(void) { return CFArrayCreate(0, 0, 0, kCFTypeArrayCallBacks); }
static CFArrayRef one_array(CFTypeRef o) { const void *v[1]; v[0] = o; return CFArrayCreate(0, v, 1, kCFTypeArrayCallBacks); }
/* an array of one object that the caller owns */
static CFArrayRef array_of(CFTypeRef owned)
{
    CFArrayRef a = one_array(owned);
    CFRelease(owned);
    return a;
}

/* START_CT_AS_NSFONT */
/* On macOS CTFont and NSFont are toll-free; Chromium casts CTFontRef to NSFont* and reads -ascender, -capHeight and
 * -leading. font.c installs the NSFont methods and the -_ctFontBridge marker; when NSFont answers that selector every
 * CTFont creator returns an NSFont instance with the dictionary in _ctFont. The instance takes over the creator's +1:
 * -[NSFont dealloc] releases _ctFont after it has asked the font its name and size. Before font.c has run, or without
 * NSFont, creators return the dictionary as before, and unwrap() accepts either form. */
static CFTypeRef as_nsfont(CFTypeRef font)
{
    void *nf, *o, *iv;
    if (!font) return 0;
    nf = objc_getClass("NSFont");
    if (!nf || !class_respondsToSelector(nf, sel_registerName("_ctFontBridge"))) return font;
    iv = class_getInstanceVariable(nf, "_ctFont");
    if (!iv || !(o = class_createInstance(nf, 0))) return font;
    *(CFTypeRef *)((char *)o + ivar_getOffset(iv)) = font;
    /* Drawing installs the run font through -[NSFont setInContext:] -> CGContextSetFont, which reads the
     * cocotron _cgFont and _pointSize ivars. This wrapper is metrics-only: it carries _ctFont and leaves
     * those ivars zero, so a system or CoreText fallback face reached the bitmap gstate with an FT face
     * NULL and zero size, and the FT blitter returned before painting. Give the instance the face and
     * size its CTFont dictionary already holds. The retained face balances -[NSFont dealloc]'s
     * CGFontRelease; the dictionary keeps its own reference to the same face. */
    {
        CGFontRef drawFace;
        void *cgIv, *psIv;
        double drawSize;

        drawFace = face_of(font);
        cgIv = class_getInstanceVariable(nf, "_cgFont");
        if (cgIv && drawFace)
            *(CFTypeRef *)((char *)o + ivar_getOffset(cgIv)) = CFRetain(drawFace);
        psIv = class_getInstanceVariable(nf, "_pointSize");
        if (psIv) {
            drawSize = font_size(font);
            if (drawSize > 0)
                *(double *)((char *)o + ivar_getOffset(psIv)) = drawSize;
        }
    }
    return o;
}
/* END_CT_AS_NSFONT */
unsigned long CTFontGetTypeID(void) { return CFDictionaryGetTypeID(); }

/* ---- font creation ---- */
CFTypeRef CTFontCreateWithName(CFStringRef name, CGFloat size, const void *matrix)
{
    return as_nsfont(make_font(name, size > 0 ? size : 12.0));
}
CFTypeRef CTFontCreateWithFontDescriptor(CFTypeRef desc, CGFloat size, const void *matrix)
{
    CFStringRef n = 0;
    CFNumberRef sz = 0;
    CGFontRef face = 0;
    double v = 0;
    if (isdict(desc)) {
        face = CFDictionaryGetValue(desc, kFontFace);
        n = CFDictionaryGetValue(desc, kCTFontNameAttribute);
        if (!n) n = CFDictionaryGetValue(desc, kCTFontFamilyNameAttribute);
        sz = CFDictionaryGetValue(desc, kCTFontSizeAttribute);
    }
    if (size <= 0 && sz) CFNumberGetValue(sz, 6, &v); else v = size;
    if (face) return as_nsfont(with_face(face_font(face, v), face_asked(face, desc, 0)));
    return as_nsfont(asked_font(make_font(n, v), desc));
}
CFTypeRef CTFontCreateUIFontForLanguage(int uiType, CGFloat size, CFStringRef language)
{
    CFMutableDictionaryRef f = make_font(0, size > 0 ? size : 13.0);
    /* the bold ones: EmphasizedSystem, SmallEmphasizedSystem, MiniEmphasizedSystem, WindowTitle, AlertHeader,
     * EmphasizedSystemDetail */
    if (uiType == 3 || uiType == 5 || uiType == 7 || uiType == 15 || uiType == 18 || uiType == 20)
        f = with_face(f, at_weight(CFDictionaryGetValue(f, kFontFace), 700));
    return as_nsfont(f);
}
CFTypeRef CTFontCreateWithGraphicsFont(CFTypeRef gfont, CGFloat size, const void *matrix, CFTypeRef attrs)
{
    CFMutableDictionaryRef f = gfont ? face_font(gfont, size) : make_font(0, size > 0 ? size : 12.0);
    if (isdict(attrs)) f = with_face(f, face_asked(CFDictionaryGetValue(f, kFontFace), attrs, 0));
    return as_nsfont(f);
}
CFTypeRef CTFontCreateCopyWithAttributes(CFTypeRef font, CGFloat size, const void *matrix, CFTypeRef attrs)
{
    return as_nsfont(asked_font(copy_font(font, size), attrs));
}
/* START_CT_SYMBOLIC_COPY */
/* Bold is a weight of the wght axis. There is no italic face to turn to: the copy stays, never NULL, and the caller
 * sees from its traits that it has to slant it itself. */
CFTypeRef CTFontCreateCopyWithSymbolicTraits(CFTypeRef font, CGFloat size, const void *matrix, unsigned traits, unsigned mask)
{
    CFMutableDictionaryRef f = copy_font(font, size);
    CGFontRef face = CFDictionaryGetValue(f, kFontFace);
    FaceTraits now;
    if ((mask & 2) && face_traits(face, &now) && !(traits & 2) != !(now.weight >= 600))
        f = with_face(f, at_weight(face, traits & 2 ? 700 : 400));
    return as_nsfont(f);
}
/* END_CT_SYMBOLIC_COPY */
/* START_CT_FALLBACK */
/* The font when its face has glyphs for the range of the string, else one of the same size whose installed face has
 * them; the font itself when no installed face has, there being no last resort face: its caller draws the missing
 * glyph. Never NULL. */
CFTypeRef CTFontCreateForStringWithLanguage(CFTypeRef font, CFStringRef str, CFRange range, CFStringRef lang)
{
    CFMutableDictionaryRef own = copy_font(font, 0), other;
    CGFontRef face = CFDictionaryGetValue(own, kFontFace), found, moved;
    CGFontRef (*find)(CGFontRef, const UniChar *, unsigned long, CFStringRef) = sym("O2FontCreateForCharacters");
    CFIndex length = str && CFGetTypeID(str) == CFStringGetTypeID() ? CFStringGetLength(str) : 0;
    UniChar small[64], *text = small;
    double minimum, maximum;
    FaceTraits traits;
    if (range.location < 0 || range.location > length) range.location = length;
    if (range.length < 0 || range.length > length - range.location) range.length = length - range.location;
    if (!face || !find || !range.length) return as_nsfont(own);
    if (range.length > 64 && !(text = malloc((unsigned long)range.length * sizeof *text))) return as_nsfont(own);
    CFStringGetCharacters(str, range, text);
    found = find(face, text, (unsigned long)range.length, lang);
    if (text != small) free(text);
    if (!found || found == face) {
        if (found) CFRelease(found);
        return as_nsfont(own);
    }
    /* a variable face draws at the weight of the font it stands in for */
    if (wght_range(found, &minimum, &maximum) && face_traits(face, &traits)) {
        moved = at_weight(found, traits.weight);
        CFRelease(found);
        found = moved;
    }
    other = face_font(found, font_size(own));
    CFRelease(found);
    CFRelease(own);
    return as_nsfont(other);
}
CFTypeRef CTFontCreateForString(CFTypeRef font, CFStringRef str, CFRange range)
{
    return CTFontCreateForStringWithLanguage(font, str, range, 0);
}
/* END_CT_FALLBACK */
CFTypeRef CTFontCopyGraphicsFont(CFTypeRef font, CFTypeRef *attrs)
{
    CGFontRef face = face_of(font);
    if (attrs) *attrs = 0;
    return face ? CFRetain(face) : open_face(font_name(font));
}
CFTypeRef CTFontCreatePathForGlyph(CFTypeRef font, CGGlyph glyph, const Transform *matrix)
{
    CGFontRef face = face_of(font);
    CFTypeRef (*outline)(CGFontRef, CGGlyph, const Transform *) = face ? sym("O2FontCreateGlyphPath") : 0;
    CFTypeRef (*mk)(void) = sym("CGPathCreateMutable");
    double s = face_scale(face, font_size(font));
    if (outline && s > 0) {
        /* font units to points first, then the caller's matrix */
        Transform t = {1, 0, 0, 1, 0, 0};
        if (matrix) t = *matrix;
        t.a *= s; t.b *= s; t.c *= s; t.d *= s;
        return outline(face, glyph, &t);
    }
    return mk ? mk() : 0;
}

/* ---- font queries ---- */
CFDictionaryRef CTFontCopyTraits(CFTypeRef font) { return make_traits(face_of(font)); }
unsigned CTFontGetSymbolicTraits(CFTypeRef font) { return symbolic_of(face_of(font)); }
CFTypeRef CTFontCopyFontDescriptor(CFTypeRef font) { return font_desc(font); }
CFTypeRef CTFontCopyAttribute(CFTypeRef font, CFStringRef attr)
{
    CFMutableDictionaryRef d = font_desc(font);
    CFTypeRef v = attr ? CFDictionaryGetValue(d, attr) : 0;
    if (v) CFRetain(v);
    CFRelease(d);
    return v;
}
CFStringRef CTFontCopyName(CFTypeRef font, CFStringRef key)
{
    char b[64];
    /* the key is "CTFontFamilyName" or "kCTFontFamilyNameKey" and so on, by who defines the constant */
    if (key && CFGetTypeID(key) == CFStringGetTypeID() && CFStringGetCString(key, b, sizeof b, UTF8)) {
        if (__builtin_strstr(b, "SubFamilyName") || __builtin_strstr(b, "StyleName")) return copy_style(font);
        if (__builtin_strstr(b, "FamilyName")) return copy_family(font);
        if (__builtin_strstr(b, "FullName")) return copy_full_name(font);
    }
    return copy_ps_name(font);
}
CFStringRef CTFontCopyFamilyName(CFTypeRef font) { return copy_family(font); }
CFStringRef CTFontCopyPostScriptName(CFTypeRef font) { return copy_ps_name(font); }
CFStringRef CTFontCopyFullName(CFTypeRef font) { return copy_full_name(font); }
CFStringRef CTFontCopyLocalizedName(CFTypeRef font, CFStringRef key, CFStringRef *language)
{
    if (language) *language = CFSTR("en");
    return CTFontCopyName(font, key);
}
CFArrayRef CTFontCopyAvailableTables(CFTypeRef font, unsigned options)
{
    CGFontRef face = face_of(font);
    unsigned long (*get)(CGFontRef, unsigned *, unsigned long) = face ? sym("O2FontGetTableTags") : 0;
    unsigned tags[128];
    const void *v[128];
    unsigned long i, n = get ? get(face, tags, 128) : 0;
    if (n > 128) n = 128;
    for (i = 0; i < n; i++) v[i] = (const void *)(unsigned long)tags[i];
    return CFArrayCreate(0, v, (CFIndex)n, 0);   /* the elements are the tags, not objects */
}
CFTypeRef CTFontCopyTable(CFTypeRef font, unsigned tag, unsigned options) { return face_table(face_of(font), tag); }
/* START_CT_CHARSET */
/* calls add(arg, first, count) for every run of code points that the cmap gives a glyph; 0 when no subtable is read */
static int cmap_runs(const unsigned char *t, long len, void (*add)(void *, long, long), void *arg)
{
    long i, count, best = -1;
    int best_format = 0;
    if (len < 4) return 0;
    count = be16(t + 2);
    for (i = 0; i < count && 4 + 8 * (i + 1) <= len; i++) {
        unsigned platform = be16(t + 4 + 8 * i), encoding = be16(t + 6 + 8 * i);
        long at = be32(t + 8 + 8 * i);
        int format;
        if (!(platform == 0 || (platform == 3 && (encoding == 1 || encoding == 10))) || at + 16 > len) continue;
        format = (int)be16(t + at);
        if ((format == 4 || format == 12) && format > best_format) { best_format = format; best = at; }
    }
    if (best < 0) return 0;
    t += best;
    len -= best;
    if (best_format == 12) {
        long groups = be32(t + 12);
        for (i = 0; i < groups && 16 + 12 * (i + 1) <= len; i++) {
            const unsigned char *g = t + 16 + 12 * i;
            long first = be32(g), last = be32(g + 4);
            if (!be32(g + 8)) first++;   /* that code point is glyph 0: not mapped */
            if (first <= last && last <= 0x10ffff) add(arg, first, last - first + 1);
        }
    } else {
        long segments = be16(t + 6) / 2;
        long ends = 14, starts = 16 + 2 * segments, deltas = starts + 2 * segments, ranges = deltas + 2 * segments;
        if (ranges + 2 * segments > len) return 0;
        for (i = 0; i < segments; i++) {
            long first = be16(t + starts + 2 * i), last = be16(t + ends + 2 * i), range = be16(t + ranges + 2 * i);
            long c, run = -1;
            unsigned delta = be16(t + deltas + 2 * i);
            for (c = first; c <= last && c < 0xffff; c++) {
                unsigned glyph;
                if (!range) {
                    glyph = (unsigned)(c + delta) & 0xffff;
                } else {
                    long at = ranges + 2 * i + range + 2 * (c - first);
                    glyph = at + 2 <= len ? be16(t + at) : 0;
                    if (glyph) glyph = (glyph + delta) & 0xffff;
                }
                if (glyph && run < 0) run = c;
                if (!glyph && run >= 0) { add(arg, run, c - run); run = -1; }
            }
            if (run >= 0) add(arg, run, c - run);
        }
    }
    return 1;
}
static void add_run(void *set, long first, long count)
{
    CFRange r;
    r.location = first;
    r.length = count;
    CFCharacterSetAddCharactersInRange(set, r);
}
const void *CTFontCopyCharacterSet(CFTypeRef font)
{
    CFTypeRef table = face_table(face_of(font), 0x636d6170 /* 'cmap' */);
    void *set = CFCharacterSetCreateMutable(0);
    /* without a readable character map nothing is known: claim the basic plane, so that text is still tried */
    if (!table || !cmap_runs(CFDataGetBytePtr(table), CFDataGetLength(table), add_run, set)) add_run(set, 0, 0x10000);
    if (table) CFRelease(table);
    return set;
}
/* END_CT_CHARSET */
/* START_CT_CASCADE */
/* descriptors of the faces CTFontCreateForString picks from, for this font and the first of the languages */
CFArrayRef CTFontCopyDefaultCascadeListForLanguages(CFTypeRef font, CFArrayRef languages)
{
    CFArrayRef (*list)(CGFontRef, CFStringRef) = sym("O2FontCopyCascadeList");
    CFMutableDictionaryRef own = copy_font(font, 0);
    CGFontRef face = CFDictionaryGetValue(own, kFontFace);
    CFStringRef language = languages && CFArrayGetCount(languages) > 0 ? CFArrayGetValueAtIndex(languages, 0) : 0;
    CFArrayRef faces = face && list ? list(face, language) : 0;
    CFRelease(own);
    return faces ? faces : empty_array();
}
/* END_CT_CASCADE */
CFDictionaryRef CTFontCopyVariation(CFTypeRef font) { return variation_of(face_of(font)); }
CFArrayRef CTFontCopyVariationAxes(CFTypeRef font)
{
    CGFontRef face = face_of(font);
    unsigned long (*get)(CGFontRef, FaceAxis *, unsigned long) = face ? sym("O2FontGetVariationAxes") : 0;
    FaceAxis axes[16];
    const void *v[16];
    unsigned long i, n = get ? get(face, axes, 16) : 0;
    CFArrayRef result;
    if (n > 16) n = 16;
    for (i = 0; i < n; i++) {
        CFMutableDictionaryRef a = newdict();
        put_named(a, "kCTFontVariationAxisIdentifierKey", inum((int)axes[i].tag));
        put_named(a, "kCTFontVariationAxisMinimumValueKey", dnum(axes[i].minimum));
        put_named(a, "kCTFontVariationAxisDefaultValueKey", dnum(axes[i].def));
        put_named(a, "kCTFontVariationAxisMaximumValueKey", dnum(axes[i].maximum));
        put_named(a, "kCTFontVariationAxisNameKey", cstr(axes[i].name));
        v[i] = a;
    }
    result = CFArrayCreate(0, v, (CFIndex)n, kCFTypeArrayCallBacks);
    for (i = 0; i < n; i++) CFRelease(v[i]);
    return result;
}
CFArrayRef CTFontCopyVariationAxesInternal(CFTypeRef font) { return CTFontCopyVariationAxes(font); }

/* ---- metrics ---- */
/* a metric of the face in points; the given share of the size when there is no face */
static double metric(CFTypeRef font, const char *getter, double share)
{
    CGFontRef face = face_of(font);
    int (*get)(CGFontRef) = face ? sym(getter) : 0;
    double size = font_size(font), s = face_scale(face, size);
    return get && s > 0 ? get(face) * s : size * share;
}
CGFloat CTFontGetSize(CFTypeRef font) { return font_size(font); }
CGFloat CTFontGetAscent(CFTypeRef font) { return metric(font, "CGFontGetAscent", 0.93); }
CGFloat CTFontGetDescent(CFTypeRef font) { return -metric(font, "CGFontGetDescent", -0.22); }
CGFloat CTFontGetLeading(CFTypeRef font) { return metric(font, "CGFontGetLeading", 0.0); }
CGFloat CTFontGetCapHeight(CFTypeRef font) { return metric(font, "CGFontGetCapHeight", 0.72); }
CGFloat CTFontGetXHeight(CFTypeRef font) { return metric(font, "CGFontGetXHeight", 0.52); }
CGFloat CTFontGetSlantAngle(CFTypeRef font) { return slant_of(face_of(font)); }
/* START_CT_UNDERLINE */
/* a field of the post table in points; the given share of the size when the font has no such table */
static double post_metric(CFTypeRef font, int offset, double share)
{
    CFTypeRef table = CTFontCopyTable(font, 0x706f7374 /* 'post' */, 0);
    double size = font_size(font), s = face_scale(face_of(font), size), value = size * share;
    if (table && s > 0 && CFDataGetLength(table) >= 12) {
        const unsigned char *p = CFDataGetBytePtr(table) + offset;
        value = (short)(p[0] << 8 | p[1]) * s;
    }
    if (table) CFRelease(table);
    return value;
}
CGFloat CTFontGetUnderlinePosition(CFTypeRef font) { return post_metric(font, 8, -0.1); }
CGFloat CTFontGetUnderlineThickness(CFTypeRef font) { return post_metric(font, 10, 0.05); }
/* END_CT_UNDERLINE */
unsigned CTFontGetUnitsPerEm(CFTypeRef font)
{
    CGFontRef face = face_of(font);
    int (*get)(CGFontRef) = face ? sym("CGFontGetUnitsPerEm") : 0;
    int units = get ? get(face) : 0;
    return units > 0 ? (unsigned)units : 1000;
}
CFIndex CTFontGetGlyphCount(CFTypeRef font)
{
    CGFontRef face = face_of(font);
    unsigned long (*get)(CGFontRef) = face ? sym("CGFontGetNumberOfGlyphs") : 0;
    return get ? (CFIndex)get(face) : 256;
}
Rect CTFontGetBoundingBox(CFTypeRef font)
{
    CGFontRef face = face_of(font);
    Rect (*get)(CGFontRef) = face ? sym("CGFontGetFontBBox") : 0;
    Rect r; double size = font_size(font), s = face_scale(face, size);
    if (get && s > 0) {
        r = get(face);
        r.x *= s; r.y *= s; r.w *= s; r.h *= s;
    } else {
        r.x = -0.1 * size; r.y = -0.22 * size; r.w = 1.2 * size; r.h = 1.15 * size;
    }
    return r;
}

/* ---- glyphs ---- */
Boolean CTFontGetGlyphsForCharacters(CFTypeRef font, const UniChar *chars, CGGlyph *glyphs, CFIndex count)
{
    CGFontRef face = face_of(font);
    Boolean (*get)(CGFontRef, const UniChar *, CGGlyph *, unsigned long) = face ? sym("O2FontGetGlyphsForUnichars") : 0;
    CFIndex i;
    if (get) return get(face, chars, glyphs, (unsigned long)count);
    for (i = 0; i < count; i++) glyphs[i] = 0;
    return 0;
}
double CTFontGetAdvancesForGlyphs(CFTypeRef font, int orientation, const CGGlyph *glyphs, Rect *advances, CFIndex count)
{
    CGFontRef face = face_of(font);
    Boolean (*get)(CGFontRef, const CGGlyph *, unsigned long, int *) = face ? sym("CGFontGetGlyphAdvances") : 0;
    double size = font_size(font), s = face_scale(face, size), total = 0;
    CGFloat *a = (CGFloat *)advances;   /* CGSize array: width, height */
    int units[128];
    CFIndex i, j, n;
    for (i = 0; i < count; i += n) {
        n = count - i < 128 ? count - i : 128;
        int have = get && s > 0 && get(face, glyphs + i, (unsigned long)n, units);
        for (j = 0; j < n; j++) {
            double width = have ? units[j] * s : size * 0.5;
            if (a) { a[2 * (i + j)] = width; a[2 * (i + j) + 1] = 0; }
            total += width;
        }
    }
    return total;
}
Rect CTFontGetBoundingRectsForGlyphs(CFTypeRef font, int orientation, const CGGlyph *glyphs, Rect *rects, CFIndex count)
{
    CGFontRef face = face_of(font);
    Boolean (*get)(CGFontRef, const CGGlyph *, unsigned long, Rect *) = face ? sym("O2FontGetGlyphBBoxes") : 0;
    double size = font_size(font), s = face_scale(face, size);
    Rect all, r;
    int have = 0;
    CFIndex i;
    all.x = all.y = all.w = all.h = 0;
    for (i = 0; i < count; i++) {
        if (get && s > 0 && get(face, glyphs + i, 1, &r)) {
            r.x *= s; r.y *= s; r.w *= s; r.h *= s;
        } else {
            r.x = 0; r.y = -0.22 * size; r.w = 0.5 * size; r.h = 1.15 * size;
        }
        if (rects) rects[i] = r;
        if (r.w <= 0 && r.h <= 0) continue;
        if (!have) { all = r; have = 1; continue; }
        {
            double right = all.x + all.w > r.x + r.w ? all.x + all.w : r.x + r.w;
            double top = all.y + all.h > r.y + r.h ? all.y + all.h : r.y + r.h;
            if (r.x < all.x) all.x = r.x;
            if (r.y < all.y) all.y = r.y;
            all.w = right - all.x;
            all.h = top - all.y;
        }
    }
    return all;
}
void CTFontDrawGlyphs(CFTypeRef font, const CGGlyph *glyphs, const void *positions, unsigned long count, void *context)
{
    CGFontRef face = face_of(font);
    void (*save)(void *) = sym("CGContextSaveGState");
    void (*restore)(void *) = sym("CGContextRestoreGState");
    void (*set_font)(void *, CGFontRef) = sym("CGContextSetFont");
    void (*set_size)(void *, CGFloat) = sym("CGContextSetFontSize");
    void (*show)(void *, const CGGlyph *, const void *, unsigned long) = sym("CGContextShowGlyphsAtPositions");
    if (!face || !context || !save || !restore || !set_font || !set_size || !show) return;
    save(context);
    set_font(context, face);
    set_size(context, font_size(font));
    show(context, glyphs, positions, count);
    restore(context);
}

/* ---- font descriptors ---- */
unsigned long CTFontDescriptorGetTypeID(void) { return CFDictionaryGetTypeID(); }
CFTypeRef CTFontDescriptorCreateWithAttributes(CFDictionaryRef attrs)
{
    if (!isdict(attrs)) return make_desc(0, 0);
    return CFDictionaryCreateMutableCopy(0, 0, attrs);
}
CFTypeRef CTFontDescriptorCreateWithNameAndSize(CFStringRef name, CGFloat size)
{
    return make_desc(name, size);
}
CFDictionaryRef CTFontDescriptorCopyAttributes(CFTypeRef desc)
{
    return isdict(desc) ? CFDictionaryCreateCopy(0, desc) : make_desc(0, 0);
}
CFTypeRef CTFontDescriptorCopyAttribute(CFTypeRef desc, CFStringRef attr)
{
    CFTypeRef v = isdict(desc) && attr ? CFDictionaryGetValue(desc, attr) : 0;
    return v ? CFRetain(v) : 0;
}
CFTypeRef CTFontDescriptorCopyLocalizedAttribute(CFTypeRef desc, CFStringRef attr, CFStringRef *language)
{
    if (language) *language = 0;
    return CTFontDescriptorCopyAttribute(desc, attr);
}
CFTypeRef CTFontDescriptorCreateMatchingFontDescriptor(CFTypeRef desc, CFTypeRef mandatory)
{
    return matching_desc(desc);
}
CFArrayRef CTFontDescriptorCreateMatchingFontDescriptors(CFTypeRef desc, CFTypeRef mandatory)
{
    CFTypeRef match;
    /* a family and nothing that picks one of its faces: all of them */
    if (isdict(desc) && !CFDictionaryGetValue(desc, kFontFace) && !CFDictionaryGetValue(desc, kCTFontNameAttribute)
        && !CFDictionaryGetValue(desc, kCTFontDisplayNameAttribute) && !asked_variation(desc)
        && CFDictionaryGetValue(desc, kCTFontFamilyNameAttribute) && !asked_weight(desc)) {
        CGFontRef face = face_named(CFDictionaryGetValue(desc, kCTFontFamilyNameAttribute), 1);
        return face ? family_descs(face) : 0;
    }
    match = matching_desc(desc);
    return match ? array_of(match) : 0;
}
Boolean CTFontDescriptorIsSystemUIFont(CFTypeRef desc) { return 0; }
CFTypeRef CTFontManagerCreateFontDescriptorFromData(CFTypeRef data)
{
    void *(*provider_of)(CFTypeRef) = sym("CGDataProviderCreateWithCFData");
    CGFontRef (*mk)(void *) = sym("CGFontCreateWithDataProvider");
    void *provider;
    CGFontRef face;
    CFMutableDictionaryRef font, desc;
    if (!data || !provider_of || !mk || !(provider = provider_of(data))) return 0;
    face = mk(provider);
    CFRelease(provider);
    if (!face) return 0;   /* not a font */
    font = face_font(face, 0);
    desc = font_desc(font);
    CFRelease(font);
    CFRelease(face);
    return desc;
}

/* ---- collections and the font manager ---- */
static CFArrayRef all_descriptors(void)
{
    CGFontRef face = open_face(default_name());
    return face ? family_descs(face) : array_of(make_desc(0, 0));
}
CFTypeRef CTFontCollectionCreateFromAvailableFonts(CFTypeRef options) { return all_descriptors(); }
CFArrayRef CTFontCollectionCreateMatchingFontDescriptors(CFTypeRef collection)
{
    return collection ? CFRetain(collection) : all_descriptors();
}
CFArrayRef CTFontCollectionCreateMatchingFontDescriptorsForFamily(CFTypeRef collection, CFStringRef family, CFTypeRef options)
{
    /* no such family: NULL, and the caller goes on to the next one of its list */
    CGFontRef face = face_named(family, 1);
    return face ? family_descs(face) : 0;
}
CFArrayRef CTFontManagerCopyAvailableFontFamilyNames(void)
{
    const void *v[1];
    v[0] = default_family();
    return CFArrayCreate(0, v, 1, kCFTypeArrayCallBacks);
}
