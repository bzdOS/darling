/* iosurface-color-probe.c - what a browser's GPU process asks of colour spaces before and after it makes a surface:
 * the ICC profile and the name of a named space, the colour space of a display, a space made from a profile,
 * the profile attached to a surface and handed on through a mach port, and the list of displays.
 * The only link dependency is libSystem; CoreFoundation, CoreGraphics and IOSurface are loaded at run time.
 * The last line is "PROBE-OK ..." or "PROBE-FAIL ..."; exit code 0 / 1.
 *
 * What makes each case fail:
 *   srgb-profile    CGColorSpaceCopyICCData returns NULL, or bytes that are no RGB profile, or one without the
 *                   sRGB colorants and curve.
 *   named-profiles  one profile is answered for every name (Display P3 equals sRGB), or a gray space gets an RGB one.
 *   space-names     CGColorSpaceCopyName returns NULL, or the name is not kept by CGColorSpaceCreateWithName.
 *   display-space   CGDisplayCopyColorSpace is missing from CoreGraphics or returns NULL or a space without a profile.
 *   profile-space   CGColorSpaceCreateICCBased returns NULL, loses the profile, or keeps bytes that are none.
 *   surface-profile IOSurfaceSetValue drops the profile, or it does not travel with the surface's mach port.
 *   display-list    CGGetActiveDisplayList raises when there is no window server (the probe dies in this case), or
 *                   CGMainDisplayID hands an error code out as a display. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <dlfcn.h>
#include <mach/mach.h>

typedef const void *CFRef;

#define UTF8 0x08000100
#define NUMBER_SINT32 3

/* START_IMPORTS */
#define CF_FUNCTIONS(X) \
	X(long, CFDataGetLength, (CFRef)) \
	X(const uint8_t *, CFDataGetBytePtr, (CFRef)) \
	X(CFRef, CFDataCreate, (CFRef, const uint8_t *, long)) \
	X(unsigned char, CFEqual, (CFRef, CFRef)) \
	X(CFRef, CFStringCreateWithCString, (CFRef, const char *, unsigned)) \
	X(CFRef, CFNumberCreate, (CFRef, long, const void *)) \
	X(CFRef, CFDictionaryCreateMutable, (CFRef, long, const void *, const void *)) \
	X(void, CFDictionarySetValue, (CFRef, const void *, const void *)) \
	X(void, CFRelease, (CFRef))

#define CG_FUNCTIONS(X) \
	X(CFRef, CGColorSpaceCreateWithName, (CFRef)) \
	X(CFRef, CGColorSpaceCreateICCBased, (size_t, const double *, CFRef, CFRef)) \
	X(CFRef, CGColorSpaceCopyICCData, (CFRef)) \
	X(CFRef, CGColorSpaceCopyName, (CFRef)) \
	X(size_t, CGColorSpaceGetNumberOfComponents, (CFRef)) \
	X(void, CGColorSpaceRelease, (CFRef)) \
	X(CFRef, CGDisplayCopyColorSpace, (uint32_t)) \
	X(int32_t, CGGetActiveDisplayList, (uint32_t, uint32_t *, uint32_t *)) \
	X(uint32_t, CGMainDisplayID, (void)) \
	X(CFRef, CGDataProviderCreateWithCFData, (CFRef)) \
	X(void, CGDataProviderRelease, (CFRef))

#define SURFACE_FUNCTIONS(X) \
	X(CFRef, IOSurfaceCreate, (CFRef)) \
	X(void, IOSurfaceSetValue, (CFRef, CFRef, CFRef)) \
	X(CFRef, IOSurfaceCopyValue, (CFRef, CFRef)) \
	X(mach_port_t, IOSurfaceCreateMachPort, (CFRef)) \
	X(CFRef, IOSurfaceLookupFromMachPort, (mach_port_t))

#define DECLARE(type, name, arguments) static type (*name) arguments;
CF_FUNCTIONS(DECLARE)
CG_FUNCTIONS(DECLARE)
SURFACE_FUNCTIONS(DECLARE)

static const void *dictKeys, *dictValues;
static CFRef sRGB, displayP3, genericGray22;
static CFRef surfaceWidth, surfaceHeight, surfaceBytesPerElement;
/* END_IMPORTS */

static int failures;
static const char *first_failure = "none";
static const char *current_case = "load";

#define CHECK(condition, what) do { if (!(condition)) { \
	printf("check failed: %s (case %s, line %d)\n", what, current_case, __LINE__); \
	if (failures++ == 0) first_failure = what; } } while (0)

/* a crash or a hang still ends in a verdict line that names the case */
static void on_signal(int signal_number)
{
	char line[160];
	int length = snprintf(line, sizeof(line), "PROBE-FAIL %siosurface-color signal=%d case=%s\n",
	    signal_number == SIGALRM ? "timeout " : "", signal_number, current_case);

	write(1, line, length);
	_exit(1);
}

static void begin(const char *name)
{
	current_case = name;
	printf("case: %s\n", name);
}

/* START_LOAD */
static int load(void)
{
	void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW);
	void *cg = dlopen("/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW);
	void *surface = dlopen("/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface", RTLD_NOW);
	CFRef *constant;
	int missing = 0;

	if (cf == NULL || cg == NULL || surface == NULL) {
		printf("dlopen: %s\n", dlerror());
		return 0;
	}
#define NEED(handle, pointer, symbol) do { *(void **)(&pointer) = dlsym(handle, symbol); \
	if (pointer == NULL) { printf("missing symbol %s\n", symbol); missing++; } } while (0)
#define LOAD_CF(type, name, arguments) NEED(cf, name, #name);
#define LOAD_CG(type, name, arguments) NEED(cg, name, #name);
#define LOAD_SURFACE(type, name, arguments) NEED(surface, name, #name);
	CF_FUNCTIONS(LOAD_CF)
	CG_FUNCTIONS(LOAD_CG)
	SURFACE_FUNCTIONS(LOAD_SURFACE)
	NEED(cf, dictKeys, "kCFTypeDictionaryKeyCallBacks");
	NEED(cf, dictValues, "kCFTypeDictionaryValueCallBacks");
#define LOAD_CONSTANT(handle, variable, symbol) do { constant = dlsym(handle, symbol); \
	if (constant == NULL || *constant == NULL) { printf("missing constant %s\n", symbol); missing++; } \
	else variable = *constant; } while (0)
	LOAD_CONSTANT(cg, sRGB, "kCGColorSpaceSRGB");
	LOAD_CONSTANT(cg, displayP3, "kCGColorSpaceDisplayP3");
	LOAD_CONSTANT(cg, genericGray22, "kCGColorSpaceGenericGrayGamma2_2");
	LOAD_CONSTANT(surface, surfaceWidth, "kIOSurfaceWidth");
	LOAD_CONSTANT(surface, surfaceHeight, "kIOSurfaceHeight");
	LOAD_CONSTANT(surface, surfaceBytesPerElement, "kIOSurfaceBytesPerElement");
	return !missing;
}
/* END_LOAD */

/* START_PROFILE_READER */
static uint32_t big32(const uint8_t *at)
{
	return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 8 | at[3];
}

static double fixed(const uint8_t *at)
{
	return (int32_t)big32(at) / 65536.0;
}

static int near(double value, double want, double tolerance)
{
	return value > want - tolerance && value < want + tolerance;
}

/* a header an ICC reader accepts, of the given data colour space */
static int profile_is(CFRef data, const char *space)
{
	const uint8_t *bytes;
	long length;

	if (data == NULL)
		return 0;
	bytes = CFDataGetBytePtr(data);
	length = CFDataGetLength(data);
	return length > 132 && (long)big32(bytes) == length && memcmp(bytes + 36, "acsp", 4) == 0 &&
	    memcmp(bytes + 16, space, 4) == 0 && memcmp(bytes + 20, "XYZ ", 4) == 0 &&
	    132 + 12 * (long)big32(bytes + 128) <= length;
}

/* the element of a tag and its size, NULL when the profile has none or it lies outside */
static const uint8_t *tag(CFRef data, const char *signature, uint32_t *size)
{
	const uint8_t *bytes = CFDataGetBytePtr(data);
	uint32_t count = big32(bytes + 128), i;

	for (i = 0; i < count; i++) {
		const uint8_t *entry = bytes + 132 + 12 * i;
		uint32_t offset = big32(entry + 4);

		*size = big32(entry + 8);
		if (memcmp(entry, signature, 4) == 0)
			return (long)offset + *size <= CFDataGetLength(data) && *size >= 12 ? bytes + offset : NULL;
	}
	return NULL;
}

static int colorant(CFRef data, const char *signature, double x, double y, double z)
{
	uint32_t size;
	const uint8_t *element = tag(data, signature, &size);

	return element != NULL && size >= 20 && memcmp(element, "XYZ ", 4) == 0 && near(fixed(element + 8), x, 0.002) &&
	    near(fixed(element + 12), y, 0.002) && near(fixed(element + 16), z, 0.002);
}

/* whether the curve of a tag is the sRGB one, or a pure power of the given exponent, in either form of the format */
static int curve_is(CFRef data, const char *signature, double exponent, int srgb)
{
	uint32_t size, count;
	const uint8_t *element = tag(data, signature, &size);

	if (element == NULL)
		return 0;
	if (memcmp(element, "para", 4) == 0) {
		int function = element[8] << 8 | element[9];

		if (!srgb)
			return function == 0 && size >= 16 && near(fixed(element + 12), exponent, 0.01);
		return function == 3 && size >= 32 && near(fixed(element + 12), 2.4, 0.001) &&
		    near(fixed(element + 16), 1 / 1.055, 0.001) && near(fixed(element + 20), 0.055 / 1.055, 0.001) &&
		    near(fixed(element + 24), 1 / 12.92, 0.001) && near(fixed(element + 28), 0.04045, 0.001);
	}
	if (memcmp(element, "curv", 4) != 0)
		return 0;
	count = big32(element + 8);
	if (count == 1)
		return !srgb && near((element[12] << 8 | element[13]) / 256.0, exponent, 0.01);
	if (count < 2 || size < 12 + 2 * count || !srgb)
		return 0;
	/* sRGB at one half is 0.2140 */
	{
		uint32_t low = (count - 1) / 2, high = count / 2;
		double a = (element[12 + 2 * low] << 8 | element[13 + 2 * low]) / 65535.0;
		double b = (element[12 + 2 * high] << 8 | element[13 + 2 * high]) / 65535.0;

		return near((a + b) / 2, 0.2140, 0.002);
	}
}
/* END_PROFILE_READER */

static CFRef profile_of(CFRef name)
{
	CFRef space = CGColorSpaceCreateWithName(name);
	CFRef data = space != NULL ? CGColorSpaceCopyICCData(space) : NULL;

	if (space != NULL)
		CGColorSpaceRelease(space);
	return data;
}

static void srgb_profile(void)
{
	CFRef data;

	begin("srgb-profile");
	data = profile_of(sRGB);
	CHECK(data != NULL, "sRGB has no ICC data");
	CHECK(profile_is(data, "RGB "), "the sRGB data is no RGB profile");
	if (!profile_is(data, "RGB "))
		return;
	CHECK(colorant(data, "rXYZ", 0.4361, 0.2225, 0.0139), "sRGB red colorant");
	CHECK(colorant(data, "gXYZ", 0.3851, 0.7169, 0.0971), "sRGB green colorant");
	CHECK(colorant(data, "bXYZ", 0.1431, 0.0606, 0.7141), "sRGB blue colorant");
	CHECK(curve_is(data, "rTRC", 0, 1), "sRGB red curve");
	CHECK(curve_is(data, "gTRC", 0, 1), "sRGB green curve");
	CHECK(curve_is(data, "bTRC", 0, 1), "sRGB blue curve");
	CFRelease(data);
}

static void named_profiles(void)
{
	CFRef p3, srgb, gray;

	begin("named-profiles");
	p3 = profile_of(displayP3);
	srgb = profile_of(sRGB);
	gray = profile_of(genericGray22);
	CHECK(profile_is(p3, "RGB "), "Display P3 has no RGB profile");
	if (profile_is(p3, "RGB "))
		CHECK(colorant(p3, "rXYZ", 0.5151, 0.2412, -0.0010), "Display P3 red colorant");
	CHECK(p3 != NULL && srgb != NULL && !CFEqual(p3, srgb), "Display P3 and sRGB have the same profile");
	CHECK(profile_is(gray, "GRAY"), "gray 2.2 has no gray profile");
	if (profile_is(gray, "GRAY"))
		CHECK(curve_is(gray, "kTRC", 2.2, 0), "gray 2.2 curve");
	if (p3 != NULL)
		CFRelease(p3);
	if (srgb != NULL)
		CFRelease(srgb);
	if (gray != NULL)
		CFRelease(gray);
}

static void space_names(void)
{
	CFRef names[3], space, name;
	int i;

	begin("space-names");
	names[0] = sRGB;
	names[1] = displayP3;
	names[2] = genericGray22;
	for (i = 0; i < 3; i++) {
		space = CGColorSpaceCreateWithName(names[i]);
		CHECK(space != NULL, "a named space is not created");
		if (space == NULL)
			continue;
		name = CGColorSpaceCopyName(space);
		CHECK(name != NULL && CFEqual(name, names[i]), "a named space does not tell its name");
		if (name != NULL)
			CFRelease(name);
		CGColorSpaceRelease(space);
	}
}

static void display_space(void)
{
	CFRef space, data;

	begin("display-space");
	/* the first display: the guest of a probe has no window server to list displays */
	space = CGDisplayCopyColorSpace(1);
	CHECK(space != NULL, "a display has no colour space");
	if (space == NULL)
		return;
	CHECK(CGColorSpaceGetNumberOfComponents(space) == 3, "the display space is not RGB");
	data = CGColorSpaceCopyICCData(space);
	CHECK(profile_is(data, "RGB "), "the display space has no RGB profile");
	if (data != NULL)
		CFRelease(data);
	CGColorSpaceRelease(space);
}

static void profile_space(void)
{
	static const uint8_t junk[256];
	CFRef data, provider, space, kept, bytes;

	begin("profile-space");
	data = profile_of(displayP3);
	CHECK(data != NULL, "no profile to make a space from");
	if (data == NULL)
		return;
	provider = CGDataProviderCreateWithCFData(data);
	space = CGColorSpaceCreateICCBased(3, NULL, provider, NULL);
	CHECK(space != NULL, "a space is not made from a profile");
	if (space != NULL) {
		CHECK(CGColorSpaceGetNumberOfComponents(space) == 3, "the profile space is not RGB");
		kept = CGColorSpaceCopyICCData(space);
		CHECK(kept != NULL && CFEqual(kept, data), "the space does not keep its profile");
		if (kept != NULL)
			CFRelease(kept);
		CGColorSpaceRelease(space);
	}
	CGDataProviderRelease(provider);
	bytes = CFDataCreate(NULL, junk, sizeof(junk));
	provider = CGDataProviderCreateWithCFData(bytes);
	space = CGColorSpaceCreateICCBased(3, NULL, provider, NULL);
	/* a system may answer nothing or a device space; it never hands the bytes back as a profile */
	if (space != NULL) {
		kept = CGColorSpaceCopyICCData(space);
		CHECK(kept == NULL || !CFEqual(kept, bytes), "bytes that are no profile are kept as one");
		if (kept != NULL)
			CFRelease(kept);
		CGColorSpaceRelease(space);
	}
	CGDataProviderRelease(provider);
	CFRelease(bytes);
	CFRelease(data);
}

static CFRef number(int32_t value)
{
	return CFNumberCreate(NULL, NUMBER_SINT32, &value);
}

static void surface_profile(void)
{
	CFRef data, properties, surface, key, value, other;
	mach_port_t port;

	begin("surface-profile");
	data = profile_of(sRGB);
	CHECK(data != NULL, "no profile to attach");
	properties = CFDictionaryCreateMutable(NULL, 0, dictKeys, dictValues);
	CFDictionarySetValue(properties, surfaceWidth, number(64));
	CFDictionarySetValue(properties, surfaceHeight, number(64));
	CFDictionarySetValue(properties, surfaceBytesPerElement, number(4));
	surface = IOSurfaceCreate(properties);
	CHECK(surface != NULL, "no surface");
	if (data == NULL || surface == NULL)
		return;
	key = CFStringCreateWithCString(NULL, "IOSurfaceColorSpace", UTF8);
	IOSurfaceSetValue(surface, key, data);
	value = IOSurfaceCopyValue(surface, key);
	CHECK(value != NULL && CFEqual(value, data), "the surface does not keep its profile");
	port = IOSurfaceCreateMachPort(surface);
	other = port != MACH_PORT_NULL ? IOSurfaceLookupFromMachPort(port) : NULL;
	CHECK(other != NULL, "the surface is not found by its port");
	if (other != NULL) {
		CFRef seen = IOSurfaceCopyValue(other, key);

		CHECK(seen != NULL && CFEqual(seen, data), "the profile does not travel with the surface");
		if (seen != NULL)
			CFRelease(seen);
		CFRelease(other);
	}
	if (port != MACH_PORT_NULL)
		mach_port_deallocate(mach_task_self(), port);
	if (value != NULL)
		CFRelease(value);
	CFRelease(key);
	CFRelease(surface);
	CFRelease(properties);
	CFRelease(data);
}

static void display_list(void)
{
	uint32_t count = 0, main_display;
	int32_t error;

	begin("display-list");
	/* what follows the sRGB profile: an answer, which is an error when there is no window server */
	error = CGGetActiveDisplayList(0, NULL, &count);
	main_display = CGMainDisplayID();
	printf("display list: error=%d count=%u main=%u\n", error, count, main_display);
	if (error == 0)
		CHECK(count == 0 || main_display != 0, "there are displays and no main one");
	else
		CHECK(main_display == 0, "a failed connection has a main display");
}

int main(void)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGSEGV, on_signal);
	signal(SIGBUS, on_signal);
	signal(SIGABRT, on_signal);
	signal(SIGILL, on_signal);
	signal(SIGTRAP, on_signal);
	signal(SIGALRM, on_signal);
	alarm(45);
	if (!load()) {
		printf("PROBE-FAIL iosurface-color cannot load\n");
		return 1;
	}
	srgb_profile();
	named_profiles();
	space_names();
	display_space();
	profile_space();
	surface_profile();
	display_list();
	if (failures != 0) {
		printf("PROBE-FAIL iosurface-color failures=%d first=\"%s\"\n", failures, first_failure);
		return 1;
	}
	printf("PROBE-OK iosurface-color cases=7\n");
	return 0;
}
