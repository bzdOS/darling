/* bitmap-order-probe: where the bytes of a pixel lie, for each alpha info and byte order CoreGraphics takes.
 * The default order is big-endian: the components lie in memory in the order the alpha info names them; only the
 * little-endian orders hold them backwards. A bitmap context is checked byte by byte after drawing into it, an image
 * made of bytes by the colour it draws, and the PNG encoder by the colour that comes back from its file.
 * The only link dependency is libSystem; libobjc, CoreFoundation, CoreGraphics and ImageIO are loaded at run time.
 * Prints "ORDER <case> ok|FAIL" and then "PROBE-OK ..." or "PROBE-FAIL ..."; exit code 0 / 1.
 * The float images come last, each announced before it runs: a library without their reader faults on them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define CG_PATH "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics"
#define CF_PATH "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
#define IMAGEIO_PATH "/System/Library/Frameworks/ImageIO.framework/Versions/A/ImageIO"

typedef struct { double x, y, w, h; } R;
typedef void *Ref;

/* CGImageAlphaInfo and CGBitmapInfo */
enum { NONE = 0, PLAST = 1, PFIRST = 2, LAST = 3, FIRST = 4, SKIPLAST = 5, SKIPFIRST = 6, FLOATS = 0x100 };
enum { LITTLE16 = 0x1000, LITTLE32 = 0x2000, BIG16 = 0x3000, BIG32 = 0x4000 };
enum { W = 4, H = 4 };

static Ref (*create)(void *, size_t, size_t, size_t, size_t, Ref, unsigned);
static void (*release)(Ref);
static Ref (*imageCreate)(size_t, size_t, size_t, size_t, size_t, Ref, unsigned, Ref, const double *, _Bool, int);
static void (*imageRelease)(Ref);
static Ref (*providerCreate)(void *, const void *, size_t, void *);
static void (*providerRelease)(Ref);
static void (*drawImage)(Ref, R, Ref);
static void (*setRGB)(Ref, double, double, double, double);
static void (*fill)(Ref, R);

static int bad;
static void res(const char *name, int ok)
{
	printf("ORDER %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	if (!ok)
		bad++;
}

/* four bytes, each within two steps of the expected value */
static int same(const unsigned char *got, const unsigned char *want)
{
	int i, ok = 1;
	for (i = 0; i < 4; i++)
		if (abs((int)got[i] - (int)want[i]) > 2)
			ok = 0;
	if (!ok)
		printf("ORDER   got %u %u %u %u, want %u %u %u %u\n", got[0], got[1], got[2], got[3], want[0], want[1],
		       want[2], want[3]);
	return ok;
}

/* the bytes of a pixel whose colour is rgba, laid out as `layout` says; an unused byte X is `unused` */
static void lay(const char *layout, const unsigned char rgba[4], unsigned char unused, unsigned char *out)
{
	int i;
	for (i = 0; layout[i]; i++)
		out[i] = layout[i] == 'R' ? rgba[0] : layout[i] == 'G' ? rgba[1] : layout[i] == 'B' ? rgba[2]
			 : layout[i] == 'A' ? rgba[3] : unused;
}

/* START_WRITTEN_BYTES */
/* Red over the left two columns, then half-transparent blue over the middle two: the second column mixes the two,
 * which needs the bytes read back the way they were written, and the third holds blue over an empty pixel. */
static void written(const char *name, Ref rgb, unsigned info, const char *layout)
{
	static const unsigned char red[4] = {255, 0, 0, 255}, mix[4] = {128, 0, 127, 255}, blue[4] = {0, 0, 128, 128};
	unsigned char out[W * H * 4], want[4];
	int ok = 0;

	memset(out, 0, sizeof(out));
	Ref c = create(out, W, H, 8, W * 4, rgb, info);
	if (c) {
		setRGB(c, 1.0, 0.0, 0.0, 1.0);
		fill(c, (R){0, 0, 2, H});
		setRGB(c, 0.0, 0.0, 1.0, 0.5);
		fill(c, (R){1, 0, 2, H});
		lay(layout, red, 255, want);
		ok = same(out + W * 4, want);
		lay(layout, mix, 255, want);
		ok &= same(out + W * 4 + 4, want);
		lay(layout, blue, 255, want);
		ok &= same(out + W * 4 + 8, want);
		release(c);
	}
	res(name, ok);
}
/* END_WRITTEN_BYTES */

/* an image of W x H copies of one pixel; NULL when the layout is refused */
static Ref image_of(Ref space, size_t bpc, size_t bpp, unsigned info, const unsigned char *px, const double *decode)
{
	size_t n = bpp / 8, i;
	/* room for a reader that takes four bytes of a three-byte pixel */
	unsigned char *bytes = calloc(W * H + 1, n + 4);

	for (i = 0; i < W * H; i++)
		memcpy(bytes + i * n, px, n);
	Ref provider = providerCreate(0, bytes, W * H * n, 0);
	Ref image = imageCreate(W, H, bpc, bpp, W * n, space, info, provider, decode, 0, 0);
	providerRelease(provider);
	return image;
}

/* the image drawn into a B,G,R,A bitmap gives the colour rgba */
static int draws(Ref rgb, Ref image, const unsigned char rgba[4])
{
	unsigned char out[W * H * 4], want[4];
	int ok = 0;

	memset(out, 0, sizeof(out));
	Ref to = create(out, W, H, 8, W * 4, rgb, PFIRST | LITTLE32);
	if (to && image) {
		drawImage(to, (R){0, 0, W, H}, image);
		lay("BGRA", rgba, 0, want);
		ok = same(out + W * 4 + 4, want);
	}
	if (to)
		release(to);
	return ok;
}

static const unsigned char colour[4] = {51, 102, 153, 255};

static void readAs(const char *name, Ref rgb, Ref space, size_t bpc, size_t bpp, unsigned info,
                   const unsigned char *px, const double *decode, const unsigned char want[4])
{
	Ref image = image_of(space, bpc, bpp, info, px, decode);

	res(name, draws(rgb, image, want));
	if (image)
		imageRelease(image);
}

/* START_PNG_ROUND_TRIP */
static Ref (*string)(Ref, const char *, unsigned);
static Ref (*dataCreate)(Ref, long);
static long (*dataLength)(Ref);
static Ref (*destinationCreate)(Ref, Ref, size_t, Ref);
static void (*destinationAdd)(Ref, Ref, Ref);
static _Bool (*destinationFinalize)(Ref);
static Ref (*sourceCreate)(Ref, Ref);
static Ref (*sourceImage)(Ref, size_t, Ref);

/* the image written to a PNG file and read back is the same colour */
static void png(const char *name, Ref rgb, Ref space, size_t bpp, unsigned info, const unsigned char *px,
                const unsigned char want[4])
{
	Ref image = image_of(space, 8, bpp, info, px, 0), back = 0;
	int ok = 0;

	if (image) {
		Ref data = dataCreate(0, 0);
		Ref destination = destinationCreate(data, string(0, "public.png", 0x08000100), 1, 0);
		if (destination) {
			destinationAdd(destination, image, 0);
			if (destinationFinalize(destination) && dataLength(data) > 0) {
				Ref source = sourceCreate(data, 0);
				back = source ? sourceImage(source, 0, 0) : 0;
			}
		}
		ok = draws(rgb, back, want);
		imageRelease(image);
	}
	res(name, ok);
}
/* END_PNG_ROUND_TRIP */

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW), *cg = dlopen(CG_PATH, RTLD_NOW);
	void *cf = dlopen(CF_PATH, RTLD_NOW), *io = dlopen(IMAGEIO_PATH, RTLD_NOW);
	if (!objc || !cg || !cf || !io) {
		printf("PROBE-FAIL bitmap-order cannot load: %s\n", dlerror());
		return 1;
	}
	void *(*poolPush)(void) = (void *(*)(void))dlsym(objc, "objc_autoreleasePoolPush");
	if (poolPush)
		poolPush();
#define LOAD(lib, var, name) \
	*(void **)&var = dlsym(lib, #name); \
	if (!var) { printf("PROBE-FAIL bitmap-order missing " #name "\n"); return 1; }
	Ref (*deviceRGB)(void), (*deviceGray)(void), (*deviceCMYK)(void);
	LOAD(cg, deviceRGB, CGColorSpaceCreateDeviceRGB)
	LOAD(cg, deviceGray, CGColorSpaceCreateDeviceGray)
	LOAD(cg, deviceCMYK, CGColorSpaceCreateDeviceCMYK)
	LOAD(cg, create, CGBitmapContextCreate)
	LOAD(cg, release, CGContextRelease)
	LOAD(cg, imageCreate, CGImageCreate)
	LOAD(cg, imageRelease, CGImageRelease)
	LOAD(cg, providerCreate, CGDataProviderCreateWithData)
	LOAD(cg, providerRelease, CGDataProviderRelease)
	LOAD(cg, drawImage, CGContextDrawImage)
	LOAD(cg, setRGB, CGContextSetRGBFillColor)
	LOAD(cg, fill, CGContextFillRect)
	LOAD(cf, string, CFStringCreateWithCString)
	LOAD(cf, dataCreate, CFDataCreateMutable)
	LOAD(cf, dataLength, CFDataGetLength)
	LOAD(io, destinationCreate, CGImageDestinationCreateWithData)
	LOAD(io, destinationAdd, CGImageDestinationAddImage)
	LOAD(io, destinationFinalize, CGImageDestinationFinalize)
	LOAD(io, sourceCreate, CGImageSourceCreateWithData)
	LOAD(io, sourceImage, CGImageSourceCreateImageAtIndex)

	Ref rgb = deviceRGB(), gray = deviceGray(), cmyk = deviceCMYK();

	/* what a bitmap context writes: every 8-bit RGB layout it can be made with */
	written("write-premultiplied-last-default", rgb, PLAST, "RGBA");
	written("write-premultiplied-last-32big", rgb, PLAST | BIG32, "RGBA");
	written("write-premultiplied-last-32little", rgb, PLAST | LITTLE32, "ABGR");
	written("write-premultiplied-first-default", rgb, PFIRST, "ARGB");
	written("write-premultiplied-first-32big", rgb, PFIRST | BIG32, "ARGB");
	written("write-premultiplied-first-32little", rgb, PFIRST | LITTLE32, "BGRA");
	written("write-skip-last-default", rgb, SKIPLAST, "RGBX");
	written("write-skip-last-32big", rgb, SKIPLAST | BIG32, "RGBX");
	written("write-skip-last-32little", rgb, SKIPLAST | LITTLE32, "XBGR");
	written("write-skip-first-default", rgb, SKIPFIRST, "XRGB");
	written("write-skip-first-32big", rgb, SKIPFIRST | BIG32, "XRGB");
	written("write-skip-first-32little", rgb, SKIPFIRST | LITTLE32, "BGRX");

	/* red in CMYK: no cyan, full magenta and yellow, no black */
	{
		static const unsigned infos[] = {NONE, NONE | BIG32};
		static const char *names[] = {"write-cmyk-default", "write-cmyk-32big"};
		unsigned i;
		for (i = 0; i < 2; i++) {
			unsigned char out[W * H * 4];
			int ok = 0;
			memset(out, 0x11, sizeof(out));
			Ref c = create(out, W, H, 8, W * 4, cmyk, infos[i]);
			if (c) {
				setRGB(c, 1.0, 0.0, 0.0, 1.0);
				fill(c, (R){0, 0, W, H});
				ok = same(out + W * 4 + 4, (const unsigned char[4]){0, 255, 255, 0});
				release(c);
			}
			res(names[i], ok);
		}
	}

	/* what an image reads: every 8-bit RGB layout */
	{
		static const struct {
			const char *name;
			unsigned info;
			const char *layout;
		} layouts[] = {
			{"read-premultiplied-last-default", PLAST, "RGBA"},
			{"read-premultiplied-last-32big", PLAST | BIG32, "RGBA"},
			{"read-premultiplied-last-32little", PLAST | LITTLE32, "ABGR"},
			{"read-premultiplied-first-default", PFIRST, "ARGB"},
			{"read-premultiplied-first-32big", PFIRST | BIG32, "ARGB"},
			{"read-premultiplied-first-32little", PFIRST | LITTLE32, "BGRA"},
			{"read-last-default", LAST, "RGBA"},
			{"read-last-32big", LAST | BIG32, "RGBA"},
			{"read-last-32little", LAST | LITTLE32, "ABGR"},
			{"read-first-default", FIRST, "ARGB"},
			{"read-first-32big", FIRST | BIG32, "ARGB"},
			{"read-first-32little", FIRST | LITTLE32, "BGRA"},
			{"read-skip-last-default", SKIPLAST, "RGBX"},
			{"read-skip-last-32big", SKIPLAST | BIG32, "RGBX"},
			{"read-skip-last-32little", SKIPLAST | LITTLE32, "XBGR"},
			{"read-skip-first-default", SKIPFIRST, "XRGB"},
			{"read-skip-first-32big", SKIPFIRST | BIG32, "XRGB"},
			{"read-skip-first-32little", SKIPFIRST | LITTLE32, "BGRX"},
		};
		unsigned i;
		for (i = 0; i < sizeof layouts / sizeof layouts[0]; i++) {
			unsigned char px[4];
			lay(layouts[i].layout, colour, 0, px);
			readAs(layouts[i].name, rgb, rgb, 8, 32, layouts[i].info, px, 0, colour);
		}
	}

	/* a half-transparent premultiplied pixel: alpha is where the layout says */
	{
		static const unsigned char half[4] = {25, 51, 76, 128};
		unsigned char px[4];
		lay("ARGB", half, 0, px);
		readAs("read-translucent-first-default", rgb, rgb, 8, 32, PFIRST, px, 0, half);
		lay("RGBA", half, 0, px);
		readAs("read-translucent-last-default", rgb, rgb, 8, 32, PLAST, px, 0, half);
	}

	/* three bytes, five-bit colours, CMYK and gray */
	{
		static const unsigned char three[4] = {51, 102, 153, 0}, grayPx[1] = {102};
		/* red 6, green 12, blue 19 of 31, the high byte first and then last */
		static const unsigned char be555[2] = {0x19, 0x93}, le555[2] = {0x93, 0x19};
		static const unsigned char five[4] = {48, 96, 152, 255}, magenta[4] = {255, 0, 255, 255};
		static const unsigned char magentaCMYK[4] = {0, 255, 0, 0}, flat[4] = {102, 102, 102, 255};

		readAs("read-24-default", rgb, rgb, 8, 24, NONE, three, 0, colour);
		readAs("read-24-32big", rgb, rgb, 8, 24, NONE | BIG32, three, 0, colour);
		readAs("read-555-default", rgb, rgb, 5, 16, SKIPFIRST, be555, 0, five);
		readAs("read-555-16big", rgb, rgb, 5, 16, SKIPFIRST | BIG16, be555, 0, five);
		readAs("read-555-16little", rgb, rgb, 5, 16, SKIPFIRST | LITTLE16, le555, 0, five);
		readAs("read-cmyk-default", rgb, cmyk, 8, 32, NONE, magentaCMYK, 0, magenta);
		readAs("read-cmyk-32big", rgb, cmyk, 8, 32, NONE | BIG32, magentaCMYK, 0, magenta);
		readAs("read-gray", rgb, gray, 8, 8, NONE, grayPx, 0, flat);
	}

	/* the decode array maps the samples */
	{
		static const double inverted[2] = {1.0, 0.0}, redInverted[6] = {1.0, 0.0, 0.0, 1.0, 0.0, 1.0};
		static const unsigned char grayPx[1] = {51}, px[4] = {51, 102, 153, 0};

		readAs("read-decode-gray", rgb, gray, 8, 8, NONE, grayPx, inverted,
		       (const unsigned char[4]){204, 204, 204, 255});
		readAs("read-decode-rgb", rgb, rgb, 8, 32, SKIPLAST, px, redInverted,
		       (const unsigned char[4]){204, 102, 153, 255});
	}

	/* the PNG encoder finds the channels of the layout it is given */
	{
		unsigned char px[4];
		static const unsigned char grayPx[1] = {102}, flat[4] = {102, 102, 102, 255};

		lay("ARGB", colour, 0, px);
		png("png-premultiplied-first-default", rgb, rgb, 32, PFIRST, px, colour);
		png("png-premultiplied-first-32big", rgb, rgb, 32, PFIRST | BIG32, px, colour);
		lay("RGBA", colour, 0, px);
		png("png-premultiplied-last-default", rgb, rgb, 32, PLAST, px, colour);
		png("png-24-default", rgb, rgb, 24, NONE, px, colour);
		lay("BGRX", colour, 0, px);
		png("png-skip-first-32little", rgb, rgb, 32, SKIPFIRST | LITTLE32, px, colour);
		png("png-gray", rgb, gray, 8, NONE, grayPx, flat);
	}

	/* 32-bit float components: big-endian words by default */
	{
		static const float values[4] = {0.2f, 0.4f, 0.6f, 1.0f};
		unsigned char big[16], little[16];
		int i, j;

		memcpy(little, values, 16);
		for (i = 0; i < 16; i += 4)
			for (j = 0; j < 4; j++)
				big[i + j] = little[i + 3 - j];
		static const struct {
			const char *name;
			unsigned info;
			int little;
		} floats[] = {
			{"read-float-default", PLAST | FLOATS, 0},
			{"read-float-32big", PLAST | FLOATS | BIG32, 0},
			{"read-float-32little", PLAST | FLOATS | LITTLE32, 1},
		};
		for (i = 0; i < 3; i++) {
			printf("ORDER %s start\n", floats[i].name);
			fflush(stdout);
			readAs(floats[i].name, rgb, rgb, 32, 128, floats[i].info, floats[i].little ? little : big, 0, colour);
		}
	}

	printf("%s bitmap-order fail=%d\n", bad ? "PROBE-FAIL" : "PROBE-OK", bad);
	fflush(stdout);
	return bad != 0;
}
