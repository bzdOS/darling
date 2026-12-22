/* imageio-probe: outside Chrome, the real ImageIO decodes a generated 8-bit RGBA PNG (4x3) through CGImageSourceCreateWithData /
 * CGImageSourceCreateImageAtIndex with matching width and height; garbage bytes give a NULL source; and
 * +[NSBitmapImageRep canInitWithData:] on garbage answers NO and does not crash (AppKit used to CFRelease the NULL source).
 * Output: "IMAGEIO-R w=<n> h=<n> count=<n> garbage=<null|obj>", "IMGREP-BEGIN", "IMGREP-R canInit=<0|1>", "IMAGEIO-PROBE-DONE".
 * When build-freebsd/probes/imageio-png-gen.sh has produced $DARLING_BUILD_DIR/imageio-png/png-scenario.h
 * (scenario Chrome icon PNG + a generated 1024x1024 8-bit RGBA PNG), each of those is first decoded through
 * the crash chain of the PNG SIGBUS: CGImageSourceCreateImageAtIndex AND -[NSImage initWithData:] ->
 * +[NSBitmapImageRep imageRepsWithData:] -> ImageIO -> Onyx2D load_png_image, printing
 * "SCEN-R name=<n> via=<cgimagesource|nsimage> ..." lines so a crash names the exact input.
 * START_PAK_CHECK_DOC
 * The header also carries icons of the application's resource pack, one per PNG kind, with their straight RGBA
 * pixels. Each prints "PAK-BEGIN name=<kind>", "PAK-R ..." (size; alpha_bad and opaque_bad: pixels that differ
 * from the reference where alpha is wrong or is 0 or 255; semi_bad: semi-transparent pixels that are not the
 * premultiplied reference within 1) and "PAK-NS ... ok=<0|1>" for -[NSImage initWithData:].
 * END_PAK_CHECK_DOC */
#include <stdio.h>
#include <string.h>
typedef void *id;
typedef const void *CFTypeRef;
extern id objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern id objc_msgSend(id, void *, ...);
extern CFTypeRef CFDataCreate(void *, const unsigned char *, long);
extern void CFRelease(CFTypeRef);
extern CFTypeRef CGImageSourceCreateWithData(CFTypeRef, CFTypeRef);
extern CFTypeRef CGImageSourceCreateImageAtIndex(CFTypeRef, unsigned long, CFTypeRef);
extern unsigned long CGImageSourceGetCount(CFTypeRef);
extern unsigned long CGImageGetWidth(CFTypeRef);
extern unsigned long CGImageGetHeight(CFTypeRef);
extern void NSApplicationLoad(void);
#if __has_include("png-scenario.h")
#include "png-scenario.h"
#define PNG_SCENARIO_PROBE 1
#endif
static const unsigned char png[] = { 0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x03,0x08,0x06,0x00,0x00,0x00,0xb4,0xf4,0xae,0xc6,0x00,0x00,0x00,0x2a,0x49,0x44,0x41,0x54,0x78,0x9c,0x15,0xc8,0x31,0x01,0x00,0x20,0x10,0xc4,0xb0,0x0a,0x43,0xc4,0xcb,0xb9,0x11,0x29,0x88,0x38,0x7f,0x50,0x86,0x2c,0x01,0xf6,0x5d,0x8a,0x2a,0x18,0x43,0x51,0xe7,0xc7,0x31,0x14,0x55,0x0f,0x50,0x09,0x19,0xed,0x8a,0xb8,0xb6,0x3d,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,0x44,0xae,0x42,0x60,0x82 };
#ifdef PNG_SCENARIO_PROBE
static void scen_decode(const char *name, const unsigned char *bytes, unsigned long n)
{
	unsigned long w = 0, h = 0, c = 0;
	CFTypeRef d = CFDataCreate(0, bytes, n);
	CFTypeRef s = CGImageSourceCreateWithData(d, 0);
	if (s) {
		c = CGImageSourceGetCount(s);
		CFTypeRef im = CGImageSourceCreateImageAtIndex(s, 0, 0);
		if (im) { w = CGImageGetWidth(im); h = CGImageGetHeight(im); }
	}
	printf("SCEN-R name=%s via=cgimagesource n=%lu w=%lu h=%lu count=%lu\n", name, n, w, h, c);
	fflush(stdout);
	id cls = objc_getClass("NSImage");
	if (cls) {
		id img = ((id (*)(id, void *))objc_msgSend)((id)cls, sel_registerName("alloc"));
		id im = ((id (*)(id, void *, id))objc_msgSend)(img, sel_registerName("initWithData:"), (id)d);
		printf("SCEN-R name=%s via=nsimage ok=%d\n", name, im ? 1 : 0);
	} else {
		printf("SCEN-R name=%s via=nsimage ok=-1 [no NSImage class]\n", name);
	}
	fflush(stdout);
}
/* START_PAK_CHECK */
#if PNG_PAK_N > 0
extern void *CGImageGetDataProvider(CFTypeRef);
extern CFTypeRef CGDataProviderCopyData(void *);
extern const unsigned char *CFDataGetBytePtr(CFTypeRef);
extern long CFDataGetLength(CFTypeRef);
extern unsigned long CGImageGetBytesPerRow(CFTypeRef);
extern unsigned long CGImageGetBitsPerPixel(CFTypeRef);
static void pak_check(const struct pak_png *p)
{
	unsigned long w = 0, h = 0, bpp = 0, bpr = 0, x, y, k;
	unsigned long alpha_bad = 0, opaque_bad = 0, semi = 0, semi_bad = 0;
	int have = 0;
	printf("PAK-BEGIN name=%s id=%u\n", p->name, p->id);
	fflush(stdout);
	CFTypeRef d = CFDataCreate(0, p->png, p->n);
	CFTypeRef s = CGImageSourceCreateWithData(d, 0);
	CFTypeRef im = s ? CGImageSourceCreateImageAtIndex(s, 0, 0) : 0;
	CFTypeRef px = 0;
	if (im) {
		w = CGImageGetWidth(im);
		h = CGImageGetHeight(im);
		bpp = CGImageGetBitsPerPixel(im);
		bpr = CGImageGetBytesPerRow(im);
		px = CGDataProviderCopyData(CGImageGetDataProvider(im));
	}
	if (px && w == p->w && h == p->h && bpp == 32 && bpr >= w * 4 && CFDataGetLength(px) >= (long)(bpr * h)) {
		const unsigned char *got = CFDataGetBytePtr(px);
		have = 1;
		for (y = 0; y < h; y++) {
			for (x = 0; x < w; x++) {
				/* the image is declared premultiplied RGBA */
				const unsigned char *g = got + y * bpr + x * 4, *want = p->rgba + (y * w + x) * 4;
				unsigned a = want[3];
				int part = a > 0 && a < 255, bad = 0;
				if (g[3] != a) {
					alpha_bad++;
					continue;
				}
				for (k = 0; k < 3; k++) {
					int diff = g[k] - (int)((want[k] * a + 127) / 255);
					if (diff < -part || diff > part)
						bad = 1;
				}
				if (part) {
					semi++;
					semi_bad += bad;
				} else {
					opaque_bad += bad;
				}
			}
		}
	}
	printf("PAK-R name=%s id=%u w=%lu h=%lu bpp=%lu read=%d alpha_bad=%lu opaque_bad=%lu semi=%lu semi_bad=%lu\n",
	       p->name, p->id, w, h, bpp, have, alpha_bad, opaque_bad, semi, semi_bad);
	fflush(stdout);
	id cls = objc_getClass("NSImage");
	id img = cls ? ((id (*)(id, void *))objc_msgSend)((id)cls, sel_registerName("alloc")) : 0;
	id ni = img ? ((id (*)(id, void *, id))objc_msgSend)(img, sel_registerName("initWithData:"), (id)d) : 0;
	printf("PAK-NS name=%s ok=%d\n", p->name, ni ? 1 : 0);
	fflush(stdout);
}
#endif
/* END_PAK_CHECK */
#endif
int main(void)
{
	unsigned long w = 0, h = 0, n = 0;
#ifdef PNG_SCENARIO_PROBE
	scen_decode("scenario_icon", png_scenario_icon, PNG_SCENARIO_ICON_N);
	scen_decode("scenario_big", png_scenario_big, PNG_SCENARIO_BIG_N);
#if PNG_PAK_N > 0
	for (int i = 0; i < PNG_PAK_N; i++)
		pak_check(&png_pak[i]);
#endif
#endif
	CFTypeRef d = CFDataCreate(0, png, sizeof png);
	CFTypeRef s = CGImageSourceCreateWithData(d, 0);
	if (s) {
		n = CGImageSourceGetCount(s);
		CFTypeRef im = CGImageSourceCreateImageAtIndex(s, 0, 0);
		if (im) { w = CGImageGetWidth(im); h = CGImageGetHeight(im); }
	}
	unsigned char junk[64];
	memset(junk, 0x5a, sizeof junk);
	CFTypeRef jd = CFDataCreate(0, junk, sizeof junk);
	CFTypeRef js = CGImageSourceCreateWithData(jd, 0);
	printf("IMAGEIO-R w=%lu h=%lu count=%lu garbage=%s\n", w, h, n, js ? "obj" : "null");
	fflush(stdout);
	/* applications load their resource images this way, and abort when it answers nil */
	id img = ((id (*)(id, void *))objc_msgSend)(objc_getClass("NSImage"), sel_registerName("alloc"));
	id im = ((id (*)(id, void *, id))objc_msgSend)(img, sel_registerName("initWithData:"), (id)d);
	printf("IMAGEIO-NSIMAGE ok=%d\n", im ? 1 : 0);
	printf("IMGREP-BEGIN\n");
	fflush(stdout);
	id cls = objc_getClass("NSBitmapImageRep");
	long ok = cls ? (long)((unsigned char (*)(id, void *, id))objc_msgSend)(cls, sel_registerName("canInitWithData:"), (id)jd) : -1;
	printf("IMGREP-R canInit=%ld\n", ok);
	printf("IMAGEIO-PROBE-DONE\n");
	fflush(stdout);
	return 0;
}
