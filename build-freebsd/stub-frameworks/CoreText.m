/* Minimal CoreText stub for AppKit link-time dependency.
 *
 * Provides CTFont* symbols that AppKit references during linking.
 * Return values are nil/NULL/default — sufficient for link resolution;
 * at runtime the behaviors framework overrides with real implementations. */

#include <stddef.h>
#include <stdint.h>

/* CoreFoundation base types (matching macOS/macOS SDK layout). */
typedef const void *CFTypeRef;
typedef const void *CFStringRef;
typedef const void *CFAllocatorRef;
typedef const void *CFDictionaryRef;
typedef const void *CFArrayRef;
typedef const void *CFDataRef;
typedef const void *CFCharacterSetRef;
typedef const void *CFSetRef;
typedef const void *CGFontRef;
typedef long CFIndex;
typedef unsigned int CFTypeID;
typedef unsigned int uint32_t_ct;
typedef unsigned short UniChar;
typedef unsigned short CGGlyph;
typedef int NSInteger;
typedef unsigned int CTFontSymbolicTraits;
typedef unsigned int CTFontTableOptions;
typedef unsigned int CTFontTableTag;
typedef int CTFontOrientation;
typedef double CGFloat;
typedef unsigned char Boolean;
#define TRUE 1
#define FALSE 0
typedef struct { CGFloat x, y; } CGPoint;
typedef struct { CGFloat width, height; } CGSize;
typedef struct { CGPoint origin; CGSize size; } CGRect;
typedef struct { CFIndex location; CFIndex length; } CFRange;
typedef struct { CGFloat a, b, c, d, tx, ty; } CGAffineTransform;

typedef CFTypeRef CTFontRef;
typedef CFTypeRef CTFontDescriptorRef;
typedef CFTypeRef CTFontCollectionRef;

/* Apple signatures — stubs return nil/NULL/default to satisfy the linker. */

CTFontRef CTFontCreateUIFontForLanguage(NSInteger uiType, CGFloat size,
    CFStringRef language)
{
    return NULL;
}

CTFontRef CTFontCreateWithGraphicsFont(CFTypeRef gfont, CGFloat size,
    const void *matrix, CFTypeRef attrs)
{
    return NULL;
}

CTFontRef CTFontCreatePathForGlyph(CTFontRef font, CGGlyph glyph,
    const void *matrix)
{
    return NULL;
}

CGFloat CTFontGetBoundingBox(CTFontRef font)
{
    return 0.0;
}

CGFloat CTFontGetSize(CTFontRef font)
{
    return 12.0;
}

double CTFontGetUnderlinePosition(CTFontRef font)
{
    return -1.0;
}

double CTFontGetUnderlineThickness(CTFontRef font)
{
    return 1.0;
}

double CTFontGetAscent(CTFontRef font)
{
    return 12.0;
}

double CTFontGetDescent(CTFontRef font)
{
    return 3.0;
}

double CTFontGetLeading(CTFontRef font)
{
    return 0.0;
}

double CTFontGetSlantAngle(CTFontRef font)
{
    return 0.0;
}

double CTFontGetXHeight(CTFontRef font)
{
    return 6.0;
}

double CTFontGetCapHeight(CTFontRef font)
{
    return 9.0;
}

CFIndex CTFontGetGlyphCount(CTFontRef font, const CGGlyph *glyphs,
    CFIndex count)
{
    return (count > 0) ? 0 : 0;
}

Boolean CTFontGetGlyphsForCharacters(CTFontRef font, const UniChar *chars,
    CGGlyph *glyphs, CFIndex count)
{
    return TRUE;
}

CFStringRef CTFontCopyFullName(CTFontRef font)
{
    return NULL;
}

void CTFontGetAdvancesForGlyphs(CTFontRef font, int orientation,
    const CGGlyph *glyphs, CGPoint *advances, CFIndex count)
{
    for (CFIndex i = 0; i < count; i++) { advances[i].x = 0; advances[i].y = 0; }
}

/* ---- symbols requested by Chrome Framework (dyld audit) ---- */

CFArrayRef CTFontCollectionCreateFromAvailableFonts(CFDictionaryRef options)
{
	return NULL;
}

CFArrayRef CTFontCollectionCreateMatchingFontDescriptors(CTFontCollectionRef collection)
{
	return NULL;
}

CFArrayRef CTFontCollectionCreateMatchingFontDescriptorsForFamily(CTFontCollectionRef collection, CFStringRef family, CFDictionaryRef options)
{
	return NULL;
}

CFTypeRef CTFontCopyAttribute(CTFontRef font, CFStringRef attribute)
{
	return NULL;
}

CFArrayRef CTFontCopyAvailableTables(CTFontRef font, CTFontTableOptions options)
{
	return NULL;
}

CFCharacterSetRef CTFontCopyCharacterSet(CTFontRef font)
{
	return NULL;
}

CFArrayRef CTFontCopyDefaultCascadeListForLanguages(CTFontRef font, CFArrayRef languagePrefList)
{
	return NULL;
}

CFStringRef CTFontCopyFamilyName(CTFontRef font)
{
	return NULL;
}

CTFontDescriptorRef CTFontCopyFontDescriptor(CTFontRef font)
{
	return NULL;
}

CGFontRef CTFontCopyGraphicsFont(CTFontRef font, CTFontDescriptorRef *attributes)
{
	if (attributes) *attributes = NULL;
	return NULL;
}

CFStringRef CTFontCopyLocalizedName(CTFontRef font, CFStringRef nameKey, CFStringRef *actualLanguage)
{
	if (actualLanguage) *actualLanguage = NULL;
	return NULL;
}

CFStringRef CTFontCopyName(CTFontRef font, CFStringRef nameKey)
{
	return NULL;
}

CFStringRef CTFontCopyPostScriptName(CTFontRef font)
{
	return NULL;
}

CFDataRef CTFontCopyTable(CTFontRef font, CTFontTableTag table, CTFontTableOptions options)
{
	return NULL;
}

CFDictionaryRef CTFontCopyTraits(CTFontRef font)
{
	return NULL;
}

CFDictionaryRef CTFontCopyVariation(CTFontRef font)
{
	return NULL;
}

CFArrayRef CTFontCopyVariationAxes(CTFontRef font)
{
	return NULL;
}

CFArrayRef CTFontCopyVariationAxesInternal(CTFontRef font)
{
	return NULL;
}

CTFontRef CTFontCreateCopyWithAttributes(CTFontRef font, CGFloat size, const CGAffineTransform *matrix, CTFontDescriptorRef attributes)
{
	return NULL;
}

CTFontRef CTFontCreateCopyWithSymbolicTraits(CTFontRef font, CGFloat size, const CGAffineTransform *matrix, CTFontSymbolicTraits symTraitValue, CTFontSymbolicTraits symTraitMask)
{
	return NULL;
}

CTFontRef CTFontCreateForString(CTFontRef currentFont, CFStringRef string, CFRange range)
{
	return NULL;
}

CTFontRef CTFontCreateForStringWithLanguage(CTFontRef currentFont, CFStringRef string, CFRange range, CFStringRef language)
{
	return NULL;
}

CTFontRef CTFontCreateWithFontDescriptor(CTFontDescriptorRef descriptor, CGFloat size, const CGAffineTransform *matrix)
{
	return NULL;
}

CTFontRef CTFontCreateWithName(CFStringRef name, CGFloat size, const CGAffineTransform *matrix)
{
	return NULL;
}

CFTypeRef CTFontDescriptorCopyAttribute(CTFontDescriptorRef descriptor, CFStringRef attribute)
{
	return NULL;
}

CFDictionaryRef CTFontDescriptorCopyAttributes(CTFontDescriptorRef descriptor)
{
	return NULL;
}

CFTypeRef CTFontDescriptorCopyLocalizedAttribute(CTFontDescriptorRef descriptor, CFStringRef attribute, CFStringRef *language)
{
	if (language) *language = NULL;
	return NULL;
}

CTFontDescriptorRef CTFontDescriptorCreateMatchingFontDescriptor(CTFontDescriptorRef descriptor, CFSetRef mandatoryAttributes)
{
	return NULL;
}

CFArrayRef CTFontDescriptorCreateMatchingFontDescriptors(CTFontDescriptorRef descriptor, CFSetRef mandatoryAttributes)
{
	return NULL;
}

CTFontDescriptorRef CTFontDescriptorCreateWithAttributes(CFDictionaryRef attributes)
{
	return NULL;
}

CTFontDescriptorRef CTFontDescriptorCreateWithNameAndSize(CFStringRef name, CGFloat size)
{
	return NULL;
}

CFTypeID CTFontDescriptorGetTypeID(void)
{
	return 0;
}

Boolean CTFontDescriptorIsSystemUIFont(CTFontDescriptorRef descriptor)
{
	return FALSE;
}

void CTFontDrawGlyphs(CTFontRef font, const CGGlyph *glyphs, const CGPoint *positions, CFIndex count, void *context)
{
	(void)font; (void)glyphs; (void)positions; (void)count; (void)context;
}

CGRect CTFontGetBoundingRectsForGlyphs(CTFontRef font, int orientation, const CGGlyph *glyphs, CGRect *boundingRects, CFIndex count)
{
	CGRect zero = {{0,0},{0,0}};
	for (CFIndex i = 0; i < count; i++) { if (boundingRects) boundingRects[i] = zero; }
	return zero;
}

CTFontSymbolicTraits CTFontGetSymbolicTraits(CTFontRef font)
{
	(void)font;
	return 0;
}

unsigned int CTFontGetUnitsPerEm(CTFontRef font)
{
	(void)font;
	return 1000;
}

CFArrayRef CTFontManagerCopyAvailableFontFamilyNames(void)
{
	return NULL;
}

CTFontDescriptorRef CTFontManagerCreateFontDescriptorFromData(CFDataRef data)
{
	return NULL;
}
