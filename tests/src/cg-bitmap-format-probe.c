/* cg-bitmap-format-probe: CGBitmapContextCreate either returns a context that can be drawn into and read
 * back, or returns NULL. Covers the 8-bit formats with an unused alpha byte in both byte orders, gray,
 * CMYK, combinations that must be refused, and colour spaces asked for by name.
 * The only link dependency is libSystem; libobjc, CoreFoundation and CoreGraphics are loaded at run time.
 * Prints "BITMAP <case> ok|FAIL" and then "PROBE-OK ..." or "PROBE-FAIL ..."; exit code 0 / 1.
 * The cases that can fault on a broken library come last, each announced before it runs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define CG_PATH "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"
#define CF_PATH "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"

typedef struct { double x, y, w, h; } R;
typedef void *Ref;

enum { NONE = 0, PREMUL_LAST = 1, SKIP_LAST = 5, SKIP_FIRST = 6, LITTLE = 0x2000, BIG = 0x4000 };
enum { W = 4, H = 4 };

static Ref (*create)(void *, size_t, size_t, size_t, size_t, Ref, unsigned);
static void (*release)(Ref);
static void *(*data)(Ref);
static size_t (*width)(Ref);
static size_t (*bpp)(Ref);
static Ref (*makeImage)(Ref);
static void (*imageRelease)(Ref);
static void (*drawImage)(Ref, R, Ref);
static void (*setRGB)(Ref, double, double, double, double);
static void (*setGray)(Ref, double, double);
static void (*fill)(Ref, R);
static void (*clipToRect)(Ref, R);
static R (*intersection)(R, R);

static int bad;
static void res(const char *name, int ok)
{
	printf("BITMAP %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	if (!ok)
		bad++;
}

static void start(const char *name)
{
	printf("BITMAP %s start\n", name);
	fflush(stdout);
}

/* the pixel at (1,1), each byte within one step of the expected value */
static int pixel(const unsigned char *p, const unsigned char *want, int n)
{
	int i, ok = 1;
	p += W * 4 + n;
	for (i = 0; i < n; i++)
		if (abs((int)p[i] - (int)want[i]) > 1)
			ok = 0;
	if (!ok) {
		printf("BITMAP   got");
		for (i = 0; i < n; i++)
			printf(" %u", p[i]);
		printf("\n");
	}
	return ok;
}

/* an image made from a buffer written by hand must come out as the same colour, opaque */
static void readback(const char *name, Ref rgb, unsigned info, const unsigned char src[4])
{
	static const unsigned char want[4] = {51, 102, 153, 255};
	unsigned char in[W * H * 4], out[W * H * 4];
	int i, ok = 0;
	for (i = 0; i < W * H; i++)
		memcpy(in + 4 * i, src, 4);
	memset(out, 0, sizeof(out));
	Ref from = create(in, W, H, 8, W * 4, rgb, info);
	Ref to = create(out, W, H, 8, W * 4, rgb, PREMUL_LAST | BIG);
	Ref image = from ? makeImage(from) : 0;
	if (to && image) {
		drawImage(to, (R){0, 0, W, H}, image);
		ok = pixel(out, want, 4);
	}
	res(name, ok);
	if (image)
		imageRelease(image);
	if (from)
		release(from);
	if (to)
		release(to);
}

static void filled(const char *name, Ref space, unsigned info, double r, double g, double b,
                   const unsigned char want[4])
{
	unsigned char out[W * H * 4];
	int ok = 0;
	start(name);
	memset(out, 0x11, sizeof(out));
	Ref c = create(out, W, H, 8, W * 4, space, info);
	if (c) {
		setRGB(c, r, g, b, 1.0);
		fill(c, (R){0, 0, W, H});
		ok = pixel(out, want, 4);
		release(c);
	}
	res(name, ok);
}

/* fills the whole bitmap through a clip that is the intersection of the bitmap and `other` */
static void clipped(const char *name, Ref rgb, R other, int drawn)
{
	unsigned char out[W * H * 4];
	int ok = 0;
	start(name);
	memset(out, 0, sizeof(out));
	Ref c = create(out, W, H, 8, W * 4, rgb, PREMUL_LAST | BIG);
	if (c) {
		clipToRect(c, intersection((R){0, 0, W, H}, other));
		setRGB(c, 1.0, 1.0, 1.0, 1.0);
		fill(c, (R){0, 0, W, H});
		ok = (out[(W + 1) * 4 + 3] != 0) == drawn;
		release(c);
	}
	res(name, ok);
}

/* START_NAMED_SPACES */
/* A standard name gives a space of the model the name says, and a colour can be made and painted in it.
 * A colour in a missing space ends the process, so it is made only in a space that came back. */
static void namedSpaces(void *cf, void *cg, Ref rgb)
{
	static const struct {
		const char *label, *name;
		size_t components;
	} spaces[] = {
		{"named-extended-srgb", "kCGColorSpaceExtendedSRGB", 3},
		{"named-extended-linear-2020", "kCGColorSpaceExtendedLinearITUR_2020", 3},
		{"named-generic-gray", "kCGColorSpaceGenericGrayGamma2_2", 1},
		{"named-unknown", "kCGColorSpaceNoSuchSpace", 0},
	};
	const double blue[4] = {0x20 / 255.0, 0x40 / 255.0, 0xc0 / 255.0, 1.0};
	Ref (*string)(Ref, const char *, unsigned);
	Ref (*withName)(Ref);
	size_t (*components)(Ref);
	void (*spaceRelease)(Ref);
	Ref (*colorCreate)(Ref, const double *);
	void (*colorRelease)(Ref);
	void (*setColor)(Ref, Ref);
	unsigned char out[W * H * 4];
	unsigned i;
	int ok = 0;

	*(void **)&string = dlsym(cf, "CFStringCreateWithCString");
	*(void **)&withName = dlsym(cg, "CGColorSpaceCreateWithName");
	*(void **)&components = dlsym(cg, "CGColorSpaceGetNumberOfComponents");
	*(void **)&spaceRelease = dlsym(cg, "CGColorSpaceRelease");
	*(void **)&colorCreate = dlsym(cg, "CGColorCreate");
	*(void **)&colorRelease = dlsym(cg, "CGColorRelease");
	*(void **)&setColor = dlsym(cg, "CGContextSetFillColorWithColor");
	if (!string || !withName || !components || !spaceRelease || !colorCreate || !colorRelease || !setColor) {
		res("named-symbols", 0);
		return;
	}
	for (i = 0; i < sizeof spaces / sizeof spaces[0]; i++) {
		Ref space = withName(string(0, spaces[i].name, 0x08000100));
		size_t got = space ? components(space) : 0;

		res(spaces[i].label, got == spaces[i].components);
		if (space)
			spaceRelease(space);
	}

	start("named-space-fill");
	Ref space = withName(string(0, "kCGColorSpaceExtendedSRGB", 0x08000100));
	Ref colour = space ? colorCreate(space, blue) : 0;
	memset(out, 0, sizeof(out));
	Ref c = create(out, W, H, 8, W * 4, rgb, PREMUL_LAST | BIG);
	if (c && colour) {
		setColor(c, colour);
		fill(c, (R){0, 0, W, H});
		ok = pixel(out, (const unsigned char[4]){32, 64, 192, 255}, 4);
	}
	res("named-space-fill", ok);
	if (c)
		release(c);
	if (colour)
		colorRelease(colour);
	if (space)
		spaceRelease(space);
}
/* END_NAMED_SPACES */

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW), *cg = dlopen(CG_PATH, RTLD_NOW);
	void *cf = dlopen(CF_PATH, RTLD_NOW);
	if (!objc || !cg || !cf) {
		printf("PROBE-FAIL cg-bitmap-format cannot load: %s\n", dlerror());
		return 1;
	}
	void *(*poolPush)(void) = (void *(*)(void))dlsym(objc, "objc_autoreleasePoolPush");
	if (poolPush)
		poolPush();
#define LOAD(var, name) \
	*(void **)&var = dlsym(cg, #name); \
	if (!var) { printf("PROBE-FAIL cg-bitmap-format missing " #name "\n"); return 1; }
	Ref (*deviceRGB)(void), (*deviceGray)(void), (*deviceCMYK)(void);
	LOAD(deviceRGB, CGColorSpaceCreateDeviceRGB)
	LOAD(deviceGray, CGColorSpaceCreateDeviceGray)
	LOAD(deviceCMYK, CGColorSpaceCreateDeviceCMYK)
	LOAD(create, CGBitmapContextCreate)
	LOAD(release, CGContextRelease)
	LOAD(data, CGBitmapContextGetData)
	LOAD(width, CGBitmapContextGetWidth)
	LOAD(bpp, CGBitmapContextGetBitsPerPixel)
	LOAD(makeImage, CGBitmapContextCreateImage)
	LOAD(imageRelease, CGImageRelease)
	LOAD(drawImage, CGContextDrawImage)
	LOAD(setRGB, CGContextSetRGBFillColor)
	LOAD(setGray, CGContextSetGrayFillColor)
	LOAD(fill, CGContextFillRect)
	LOAD(clipToRect, CGContextClipToRect)
	LOAD(intersection, CGRectIntersection)

	Ref rgb = deviceRGB(), gray = deviceGray(), cmyk = deviceCMYK();
	unsigned char scratch[W * H * 4];

	/* refused combinations give no context at all */
	Ref c = create(0, W, H, 8, 0, rgb, NONE);
	res("refuse-rgb-alpha-none", c == 0);
	c = create(0, W, H, 3, 0, rgb, PREMUL_LAST);
	res("refuse-bpc-3", c == 0);
	c = create(scratch, W, H, 8, W * 2, rgb, PREMUL_LAST | BIG);
	res("refuse-short-row", c == 0);
	res("null-context", width(0) == 0 && bpp(0) == 0 && data(0) == 0 && makeImage(0) == 0);

	c = create(0, W, H, 8, 0, gray, NONE);
	res("gray-context", c != 0 && width(c) == W && bpp(c) == 8);
	c = create(0, W, H, 8, 0, rgb, SKIP_FIRST | LITTLE);
	res("skip-first-context", c != 0 && width(c) == W && bpp(c) == 32);
	c = create(0, W, H, 8, 0, rgb, SKIP_LAST | BIG);
	res("skip-last-context", c != 0 && width(c) == W && bpp(c) == 32);

	readback("read-skip-last-big", rgb, SKIP_LAST | BIG, (const unsigned char[4]){51, 102, 153, 0});
	readback("read-skip-first-big", rgb, SKIP_FIRST | BIG, (const unsigned char[4]){0, 51, 102, 153});
	readback("read-skip-last-little", rgb, SKIP_LAST | LITTLE, (const unsigned char[4]){0, 153, 102, 51});
	readback("read-skip-first-little", rgb, SKIP_FIRST | LITTLE, (const unsigned char[4]){153, 102, 51, 0});

	filled("fill-skip-first-little", rgb, SKIP_FIRST | LITTLE, 0.2, 0.4, 0.6,
	       (const unsigned char[4]){153, 102, 51, 255});
	filled("fill-skip-last-big", rgb, SKIP_LAST | BIG, 0.2, 0.4, 0.6,
	       (const unsigned char[4]){51, 102, 153, 255});
	filled("fill-skip-first-big", rgb, SKIP_FIRST | BIG, 0.2, 0.4, 0.6,
	       (const unsigned char[4]){255, 51, 102, 153});
	filled("fill-skip-last-little", rgb, SKIP_LAST | LITTLE, 0.2, 0.4, 0.6,
	       (const unsigned char[4]){255, 153, 102, 51});

	/* two rectangles that do not meet have the null rectangle in common: nothing is drawn through it */
	clipped("clip-common-part", rgb, (R){0, 0, 3, 3}, 1);
	clipped("clip-nothing-in-common", rgb, (R){20, 20, 5, 5}, 0);

	start("fill-gray");
	{
		unsigned char out[W * H];
		int ok = 0;
		c = create(out, W, H, 8, W, gray, NONE);
		if (c) {
			setGray(c, 1.0, 1.0);
			fill(c, (R){0, 0, W, H});
			ok = out[W + 1] >= 254;
			setGray(c, 0.0, 1.0);
			fill(c, (R){0, 0, W, H});
			ok = ok && out[W + 1] == 0;
			release(c);
		}
		res("fill-gray", ok);
	}
	/* red into a CMYK bitmap: no cyan, full magenta and yellow */
	filled("fill-cmyk-big", cmyk, BIG, 1.0, 0.0, 0.0, (const unsigned char[4]){0, 255, 255, 0});

	namedSpaces(cf, cg, rgb);

	printf("%s cg-bitmap-format fail=%d\n", bad ? "PROBE-FAIL" : "PROBE-OK", bad);
	fflush(stdout);
	return bad != 0;
}
