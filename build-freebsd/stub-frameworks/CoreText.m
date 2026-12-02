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
typedef long CFIndex;
typedef unsigned short UniChar;
typedef unsigned short CGGlyph;
typedef int NSInteger;
typedef double CGFloat;
typedef unsigned char Boolean;
#define TRUE 1
#define FALSE 0
typedef struct { CGFloat x, y; } CGPoint;
typedef struct { CGFloat width, height; } CGSize;
typedef struct { CGPoint origin; CGSize size; } CGRect;

typedef CFTypeRef CTFontRef;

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
