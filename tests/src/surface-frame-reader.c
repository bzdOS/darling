/* surface-frame-reader.c - diagnostic for a wrong video frame without a browser.
 * The only link dependency is libSystem; CoreFoundation and IOSurface are resolved at run time via dlsym.
 * Two processes from one binary: the writer fills NV12 IOSurfaces from a pool of four and
 * publishes the frame number and slot over a pipe; the reader keeps a copy of each surface
 * made when it first saw it (refreshed only when IOSurfaceGetSeed changes) and, on each
 * wrong colour, reads the bytes of that same surface through IOSurfaceLock read-only.
 * Prints one "MISMATCH frame=<n> copy=<r,g,b> locked=<r,g,b>" line per wrong frame and
 * "SURFACE-FRAME-READER mismatches=<k> frames=<n>".
 * copy wrong with locked right: the reader's copy is stale; locked also wrong: the write did not arrive.
 * This diagnostic is not a gate: mismatches on an unpatched tree are the expected measurement. */
#include <dlfcn.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

typedef const void *CFRef;

#define WIDTH 64
#define HEIGHT 64
#define POOL 4
#define FRAMES 40
#define ROW_BYTES 64
#define CHROMA_HEIGHT (HEIGHT / 2)
#define COPY_BYTES (ROW_BYTES * (HEIGHT + CHROMA_HEIGHT))
#define LOCK_READONLY 1
#define UTF8 0x08000100
#define NUMBER_SINT64 4

#define CF_FUNCTIONS(X) \
	X(CFRef, CFStringCreateWithCString, (CFRef, const char *, unsigned)) \
	X(CFRef, CFNumberCreate, (CFRef, long, const void *)) \
	X(CFRef, CFArrayCreateMutable, (CFRef, long, const void *)) \
	X(void, CFArrayAppendValue, (CFRef, const void *)) \
	X(CFRef, CFDictionaryCreateMutable, (CFRef, long, const void *, const void *)) \
	X(void, CFDictionarySetValue, (CFRef, const void *, const void *)) \
	X(void, CFRelease, (CFRef))

#define SURFACE_FUNCTIONS(X) \
	X(CFRef, IOSurfaceCreate, (CFRef)) \
	X(size_t, IOSurfaceAlignProperty, (CFRef, size_t)) \
	X(void *, IOSurfaceGetBaseAddressOfPlane, (CFRef, size_t)) \
	X(size_t, IOSurfaceGetBytesPerRowOfPlane, (CFRef, size_t)) \
	X(uint32_t, IOSurfaceGetSeed, (CFRef)) \
	X(uint32_t, IOSurfaceGetID, (CFRef)) \
	X(uint32_t, IOSurfaceGetPixelFormat, (CFRef)) \
	X(int, IOSurfaceLock, (CFRef, uint32_t, uint32_t *)) \
	X(int, IOSurfaceUnlock, (CFRef, uint32_t, uint32_t *)) \
	X(mach_port_t, IOSurfaceCreateMachPort, (CFRef)) \
	X(CFRef, IOSurfaceLookupFromMachPort, (mach_port_t))

#define DECLARE(type, name, arguments) static type (*name) arguments;
CF_FUNCTIONS(DECLARE)
SURFACE_FUNCTIONS(DECLARE)

static const void *dictKeys, *dictValues, *arrayCallbacks;
static CFRef kWidth, kHeight, kAllocSize, kPixelFormat, kPlaneInfo;
static CFRef kPlaneWidth, kPlaneHeight, kPlaneBytesPerElement, kPlaneBytesPerRow;
static CFRef kPlaneElementWidth, kPlaneElementHeight;

struct colour {
	const char *name;
	int y, u, v;
};

/* BT.601 studio-swing YUV triplets for the five primaries of a frame. */
static const struct colour palette[5] = {
	{ "red", 81, 90, 240 },
	{ "green", 145, 53, 34 },
	{ "blue", 41, 240, 110 },
	{ "white", 235, 128, 128 },
	{ "black", 16, 128, 128 }
};

struct frame_msg {
	uint32_t frame, slot;
};

static int load(void)
{
	void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW);
	void *surface = dlopen("/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface", RTLD_NOW);
	CFRef *constant;
	int missing = 0;

	if (cf == NULL || surface == NULL) {
		printf("dlopen: %s\n", dlerror());
		return 0;
	}
#define NEED(handle, pointer, symbol) do { *(void **)(&pointer) = dlsym(handle, symbol); \
	if (pointer == NULL) { printf("missing symbol %s\n", symbol); missing++; } } while (0)
#define LOAD_CF(type, name, arguments) NEED(cf, name, #name);
#define LOAD_SURFACE(type, name, arguments) NEED(surface, name, #name);
	CF_FUNCTIONS(LOAD_CF)
	SURFACE_FUNCTIONS(LOAD_SURFACE)
#define LOAD_CONSTANT(handle, variable, symbol) do { constant = dlsym(handle, symbol); \
	if (constant == NULL || *constant == NULL) { printf("missing constant %s\n", symbol); missing++; } \
	else variable = *constant; } while (0)
#define LOAD_STRUCT(handle, variable, symbol) do { \
	void *address = dlsym(handle, symbol); \
	if (address == NULL) { printf("missing constant %s\n", symbol); missing++; } \
	else variable = address; } while (0)
	LOAD_STRUCT(cf, dictKeys, "kCFTypeDictionaryKeyCallBacks");
	LOAD_STRUCT(cf, dictValues, "kCFTypeDictionaryValueCallBacks");
	LOAD_STRUCT(cf, arrayCallbacks, "kCFTypeArrayCallBacks");
	LOAD_CONSTANT(surface, kWidth, "kIOSurfaceWidth");
	LOAD_CONSTANT(surface, kHeight, "kIOSurfaceHeight");
	LOAD_CONSTANT(surface, kAllocSize, "kIOSurfaceAllocSize");
	LOAD_CONSTANT(surface, kPixelFormat, "kIOSurfacePixelFormat");
	LOAD_CONSTANT(surface, kPlaneInfo, "kIOSurfacePlaneInfo");
	LOAD_CONSTANT(surface, kPlaneWidth, "kIOSurfacePlaneWidth");
	LOAD_CONSTANT(surface, kPlaneHeight, "kIOSurfacePlaneHeight");
	LOAD_CONSTANT(surface, kPlaneBytesPerElement, "kIOSurfacePlaneBytesPerElement");
	LOAD_CONSTANT(surface, kPlaneBytesPerRow, "kIOSurfacePlaneBytesPerRow");
	LOAD_CONSTANT(surface, kPlaneElementWidth, "kIOSurfacePlaneElementWidth");
	LOAD_CONSTANT(surface, kPlaneElementHeight, "kIOSurfacePlaneElementHeight");
	return !missing;
}

static CFRef text(const char *s)
{
	return CFStringCreateWithCString(NULL, s, UTF8);
}

static CFRef number(long long value)
{
	return CFNumberCreate(NULL, NUMBER_SINT64, &value);
}

static void set_number(CFRef dictionary, CFRef key, long long value)
{
	CFRef valueRef = number(value);

	CFDictionarySetValue(dictionary, key, valueRef);
	CFRelease(valueRef);
}

static CFRef make_plane(long long width, long long height, long long bytesPerElement,
    long long elementWidth, long long elementHeight)
{
	CFRef plane = CFDictionaryCreateMutable(NULL, 0, dictKeys, dictValues);
	long long columns = (width + elementWidth - 1) / elementWidth;

	set_number(plane, kPlaneWidth, width);
	set_number(plane, kPlaneHeight, height);
	set_number(plane, kPlaneBytesPerElement, bytesPerElement);
	set_number(plane, kPlaneBytesPerRow, IOSurfaceAlignProperty(kPlaneBytesPerRow, columns * bytesPerElement));
	set_number(plane, kPlaneElementWidth, elementWidth);
	set_number(plane, kPlaneElementHeight, elementHeight);
	return plane;
}

/* Two-plane NV12: full-resolution Y plane, half-height interleaved UV plane. */
static CFRef create_nv12_surface(void)
{
	CFRef planes = CFArrayCreateMutable(NULL, 0, arrayCallbacks);
	CFRef yPlane = make_plane(WIDTH, HEIGHT, 1, 1, 1);
	CFRef uvPlane = make_plane(WIDTH, CHROMA_HEIGHT, 2, 2, 1);
	CFRef properties = CFDictionaryCreateMutable(NULL, 0, dictKeys, dictValues);
	CFRef surface;

	CFArrayAppendValue(planes, yPlane);
	CFArrayAppendValue(planes, uvPlane);
	set_number(properties, kWidth, WIDTH);
	set_number(properties, kHeight, HEIGHT);
	set_number(properties, kPixelFormat, '420v');
	CFDictionarySetValue(properties, kPlaneInfo, planes);
	set_number(properties, kAllocSize, IOSurfaceAlignProperty(kAllocSize, COPY_BYTES * 2));
	surface = IOSurfaceCreate(properties);
	CFRelease(properties);
	CFRelease(planes);
	CFRelease(yPlane);
	CFRelease(uvPlane);
	return surface;
}

static void fill_plane(uint8_t *base, size_t row, int height, int width, int first, int second)
{
	int y, x;

	for (y = 0; y < height; y++) {
		if (second < 0)
			memset(base + y * row, first, width);
		else
			for (x = 0; x < width; x += 2) {
				base[y * row + x] = (uint8_t)first;
				base[y * row + x + 1] = (uint8_t)second;
			}
	}
}

static int write_frame(CFRef surface, const struct colour *colour)
{
	uint8_t *yBase, *uvBase;
	size_t yRow, uvRow;

	if (IOSurfaceLock(surface, 0, NULL) != KERN_SUCCESS)
		return 0;
	yBase = IOSurfaceGetBaseAddressOfPlane(surface, 0);
	uvBase = IOSurfaceGetBaseAddressOfPlane(surface, 1);
	yRow = IOSurfaceGetBytesPerRowOfPlane(surface, 0);
	uvRow = IOSurfaceGetBytesPerRowOfPlane(surface, 1);
	fill_plane(yBase, yRow, HEIGHT, WIDTH, colour->y, -1);
	fill_plane(uvBase, uvRow, CHROMA_HEIGHT, WIDTH, colour->u, colour->v);
	/* Read-only unlock keeps the seed, as when a producer reuses a surface in place. */
	if (IOSurfaceUnlock(surface, LOCK_READONLY, NULL) != KERN_SUCCESS)
		return 0;
	return 1;
}

static int copy_pixels(CFRef surface, uint8_t *dst, size_t capacity)
{
	size_t yRow, uvRow, yBytes, uvBytes;

	if (IOSurfaceLock(surface, LOCK_READONLY, NULL) != KERN_SUCCESS)
		return 0;
	yRow = IOSurfaceGetBytesPerRowOfPlane(surface, 0);
	uvRow = IOSurfaceGetBytesPerRowOfPlane(surface, 1);
	yBytes = yRow * HEIGHT;
	uvBytes = uvRow * CHROMA_HEIGHT;
	if (yBytes + uvBytes > capacity) {
		IOSurfaceUnlock(surface, LOCK_READONLY, NULL);
		return 0;
	}
	memcpy(dst, IOSurfaceGetBaseAddressOfPlane(surface, 0), yBytes);
	memcpy(dst + yBytes, IOSurfaceGetBaseAddressOfPlane(surface, 1), uvBytes);
	IOSurfaceUnlock(surface, LOCK_READONLY, NULL);
	return 1;
}

static int clamp(int value)
{
	return value < 0 ? 0 : value > 255 ? 255 : value;
}

static void rgb_from_yuv(int y, int u, int v, int *r, int *g, int *b)
{
	y -= 16;
	u -= 128;
	v -= 128;
	*r = clamp((298 * y + 409 * v + 128) >> 8);
	*g = clamp((298 * y - 100 * u - 208 * v + 128) >> 8);
	*b = clamp((298 * y + 516 * u + 128) >> 8);
}

static void sample_rgb(const uint8_t *pixels, size_t yRow, size_t uvRow, int *r, int *g, int *b)
{
	const uint8_t *uv = pixels + yRow * HEIGHT;
	int y = pixels[(HEIGHT / 2) * yRow + WIDTH / 2];
	int u = uv[(CHROMA_HEIGHT / 2) * uvRow + WIDTH / 2];
	int v = uv[(CHROMA_HEIGHT / 2) * uvRow + WIDTH / 2 + 1];

	rgb_from_yuv(y, u, v, r, g, b);
}

static void expected_rgb(const struct colour *colour, int *r, int *g, int *b)
{
	rgb_from_yuv(colour->y, colour->u, colour->v, r, g, b);
}

static int read_msg(int fd, struct frame_msg *msg)
{
	uint8_t *bytes = (uint8_t *)msg;
	size_t got = 0;

	while (got < sizeof(*msg)) {
		ssize_t n = read(fd, bytes + got, sizeof(*msg) - got);

		if (n <= 0)
			return 0;
		got += (size_t)n;
	}
	return 1;
}

static int reader(CFRef *surfaces, int from_parent)
{
	static uint8_t cached[POOL][COPY_BYTES];
	static uint32_t cachedSeed[POOL];
	static int valid[POOL];
	uint8_t locked[COPY_BYTES];
	struct frame_msg msg;
	int mismatches = 0, i;

	for (i = 0; i < FRAMES; i++) {
		int wantR, wantG, wantB, copyR, copyG, copyB, lockR, lockG, lockB;
		CFRef surface;
		uint32_t seed;

		if (!read_msg(from_parent, &msg) || msg.slot >= POOL || msg.frame != (uint32_t)i)
			return 1;
		surface = surfaces[msg.slot];
		seed = IOSurfaceGetSeed(surface);
		if (!valid[msg.slot] || cachedSeed[msg.slot] != seed) {
			if (!copy_pixels(surface, cached[msg.slot], sizeof(cached[msg.slot])))
				return 1;
			cachedSeed[msg.slot] = seed;
			valid[msg.slot] = 1;
		}
		expected_rgb(&palette[msg.frame % 5], &wantR, &wantG, &wantB);
		sample_rgb(cached[msg.slot], ROW_BYTES, ROW_BYTES, &copyR, &copyG, &copyB);
		if (copyR != wantR || copyG != wantG || copyB != wantB) {
			if (!copy_pixels(surface, locked, sizeof(locked)))
				return 1;
			sample_rgb(locked, ROW_BYTES, ROW_BYTES, &lockR, &lockG, &lockB);
			printf("MISMATCH frame=%u copy=%d,%d,%d locked=%d,%d,%d\n",
			    msg.frame, copyR, copyG, copyB, lockR, lockG, lockB);
			mismatches++;
		}
	}
	printf("SURFACE-FRAME-READER mismatches=%d frames=%d\n", mismatches, FRAMES);
	fflush(stdout);
	return 0;
}

static int writer(CFRef *surfaces, int to_child)
{
	struct frame_msg msg;
	int i;

	for (i = 0; i < FRAMES; i++) {
		msg.frame = (uint32_t)i;
		msg.slot = (uint32_t)(i % POOL);
		if (!write_frame(surfaces[msg.slot], &palette[i % 5]))
			return 1;
		if (write(to_child, &msg, sizeof(msg)) != (ssize_t)sizeof(msg))
			return 1;
	}
	return 0;
}

int main(void)
{
	CFRef surfaces[POOL];
	mach_port_t ports[POOL];
	uint32_t expectedIDs[POOL];
	mach_port_array_t inherited = NULL;
	mach_msg_type_number_t inheritedCount = 0;
	int pipeFD[2], status = 0, i, failed = 0;
	pid_t pid;

	if (!load())
		return 2;
	for (i = 0; i < POOL; i++) {
		surfaces[i] = create_nv12_surface();
		if (surfaces[i] == NULL || IOSurfaceGetPixelFormat(surfaces[i]) != '420v') {
			printf("SURFACE-FRAME-READER setup-failed surface\n");
			return 2;
		}
		ports[i] = IOSurfaceCreateMachPort(surfaces[i]);
		expectedIDs[i] = IOSurfaceGetID(surfaces[i]);
	}
	if (mach_ports_register(mach_task_self(), ports, POOL) != KERN_SUCCESS || pipe(pipeFD) != 0) {
		printf("SURFACE-FRAME-READER setup-failed ports\n");
		return 2;
	}
	pid = fork();
	if (pid < 0) {
		printf("SURFACE-FRAME-READER setup-failed fork\n");
		return 2;
	}
	if (pid == 0) {
		CFRef childSurfaces[POOL];

		close(pipeFD[1]);
		if (mach_ports_lookup(mach_task_self(), &inherited, &inheritedCount) != KERN_SUCCESS ||
		    inheritedCount < POOL) {
			printf("SURFACE-FRAME-READER setup-failed lookup\n");
			_exit(2);
		}
		for (i = 0; i < POOL; i++) {
			childSurfaces[i] = IOSurfaceLookupFromMachPort(inherited[i]);
			if (childSurfaces[i] == NULL || IOSurfaceGetID(childSurfaces[i]) != expectedIDs[i]) {
				printf("SURFACE-FRAME-READER setup-failed child-surface\n");
				_exit(2);
			}
		}
		failed = reader(childSurfaces, pipeFD[0]);
		close(pipeFD[0]);
		_exit(failed ? 1 : 0);
	}
	close(pipeFD[0]);
	failed = writer(surfaces, pipeFD[1]);
	close(pipeFD[1]);
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0 || failed) {
		printf("SURFACE-FRAME-READER setup-failed child-status=%d\n", status);
		return 1;
	}
	mach_ports_register(mach_task_self(), NULL, 0);
	return 0;
}
