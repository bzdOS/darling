/* surface-frame-reader-2.c - diagnostic for a wrong video frame without a browser.
 * START_AI_HEADER
 * MODULE: tests/src/surface-frame-reader-2.c
 * PURPOSE: two processes share a pool of NV12 IOSurfaces and compare what a reader's copy sees against
 *   the writer's reference and against locked bytes of the same surface, to separate a stale reader copy
 *   from a write that never arrived.
 * INTERFACE: diagnostic binary, not a gate; prints MISMATCH frame=<n> copy=<r,g,b> locked=<r,g,b>
 *   followed by SURFACE-FRAME-READER mismatches=<k> frames=<n>.
 * CONTRACT: surface send rights travel in one Mach message over a bootstrap service (no task port slots);
 *   each frame is published with the writer's reference and confirmed before the slot is reused.
 * PROBE-ENV: DYLD_INSERT_LIBRARIES=/usr/lib/darling-bootstrap.dylib
 * END_AI_HEADER */
#include <dlfcn.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern kern_return_t bootstrap_check_in(mach_port_t bp, const char *name, mach_port_t *sp);
extern kern_return_t bootstrap_look_up(mach_port_t bp, const char *name, mach_port_t *sp);

typedef const void *CFRef;

#define WIDTH 64
#define HEIGHT 64
#define POOL 4
#define FRAMES 40
#define ROW_BYTES 64
#define CHROMA_HEIGHT (HEIGHT / 2)
#define COPY_BYTES (ROW_BYTES * (HEIGHT + CHROMA_HEIGHT))
#define LOCK_READONLY 1
#define NUMBER_SINT64 4

#define CF_FUNCTIONS(X) \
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

struct port_message {
	mach_msg_header_t header;
	mach_msg_body_t body;
	mach_msg_port_descriptor_t ports[POOL];
	uint32_t ids[POOL];
};

struct frame_msg {
	uint32_t frame, slot;
	int refY, refU, refV;
};

/* START_LOAD */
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
/* END_LOAD */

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
	if (IOSurfaceUnlock(surface, 0, NULL) != KERN_SUCCESS)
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

static int read_exact(int fd, void *bytes, size_t want)
{
	uint8_t *dst = (uint8_t *)bytes;
	size_t got = 0;

	while (got < want) {
		ssize_t n = read(fd, dst + got, want - got);

		if (n <= 0)
			return 0;
		got += (size_t)n;
	}
	return 1;
}

/* START_TRANSPORT */
/* The pool's send rights go in one complex Mach message, never in task port register slots. */
static kern_return_t send_ports(mach_port_t service, mach_port_t *ports, const uint32_t *ids)
{
	struct port_message msg;
	int i;

	memset(&msg, 0, sizeof(msg));
	msg.header.msgh_bits = MACH_MSGH_BITS_COMPLEX | MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, 0);
	msg.header.msgh_size = sizeof(msg);
	msg.header.msgh_remote_port = service;
	msg.body.msgh_descriptor_count = POOL;
	for (i = 0; i < POOL; i++) {
		msg.ports[i].name = ports[i];
		msg.ports[i].disposition = MACH_MSG_TYPE_COPY_SEND;
		msg.ports[i].type = MACH_MSG_PORT_DESCRIPTOR;
		msg.ids[i] = ids[i];
	}
	return mach_msg(&msg.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(msg), 0,
	    MACH_PORT_NULL, 5000, MACH_PORT_NULL);
}

static kern_return_t receive_ports(mach_port_t service, mach_port_t *ports, uint32_t *ids)
{
	struct port_message msg;
	kern_return_t kr;
	int i;

	memset(&msg, 0, sizeof(msg));
	kr = mach_msg(&msg.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(msg), service, 15000,
	    MACH_PORT_NULL);
	if (kr != MACH_MSG_SUCCESS)
		return kr;
	if (msg.body.msgh_descriptor_count != POOL)
		return KERN_INVALID_ARGUMENT;
	for (i = 0; i < POOL; i++) {
		if (msg.ports[i].type != MACH_MSG_PORT_DESCRIPTOR)
			return KERN_INVALID_ARGUMENT;
		ports[i] = msg.ports[i].name;
		ids[i] = msg.ids[i];
	}
	return MACH_MSG_SUCCESS;
}
/* END_TRANSPORT */

/* START_FRAME_LOOP */
/* The reader refreshes its cached copy by frame sequence, compares it with the writer's reference,
 * and reads locked bytes of the same surface on every mismatch. A frame is confirmed before reuse. */
static int reader(CFRef *surfaces, int from_parent, int to_parent)
{
	static uint8_t cached[POOL][COPY_BYTES];
	static uint32_t cachedSeq[POOL];
	static int valid[POOL];
	uint8_t locked[COPY_BYTES];
	struct frame_msg msg;
	int mismatches = 0, hypA = 0, hypB = 0, i;

	for (i = 0; i < FRAMES; i++) {
		int wantR, wantG, wantB, copyR, copyG, copyB, lockR, lockG, lockB;
		CFRef surface;
		char ack = 'A';

		if (!read_exact(from_parent, &msg, sizeof(msg)) || msg.slot >= POOL || msg.frame != (uint32_t)i)
			return 1;
		surface = surfaces[msg.slot];
		if (!valid[msg.slot] || cachedSeq[msg.slot] != msg.frame) {
			if (!copy_pixels(surface, cached[msg.slot], sizeof(cached[msg.slot])))
				return 1;
			cachedSeq[msg.slot] = msg.frame;
			valid[msg.slot] = 1;
		}
		rgb_from_yuv(msg.refY, msg.refU, msg.refV, &wantR, &wantG, &wantB);
		sample_rgb(cached[msg.slot], ROW_BYTES, ROW_BYTES, &copyR, &copyG, &copyB);
		if (copyR != wantR || copyG != wantG || copyB != wantB) {
			if (!copy_pixels(surface, locked, sizeof(locked)))
				return 1;
			sample_rgb(locked, ROW_BYTES, ROW_BYTES, &lockR, &lockG, &lockB);
			if (lockR == wantR && lockG == wantG && lockB == wantB)
				hypA++;
			else
				hypB++;
			printf("MISMATCH frame=%u copy=%d,%d,%d locked=%d,%d,%d ref=%d,%d,%d hyp=%c\n",
			    msg.frame, copyR, copyG, copyB, lockR, lockG, lockB, wantR, wantG, wantB,
			    (lockR == wantR && lockG == wantG && lockB == wantB) ? 'A' : 'B');
			mismatches++;
		}
		if (write(to_parent, &ack, 1) != 1)
			return 1;
	}
	printf("HYPOTHESIS A-copy-stale=%d B-write-missing=%d\n", hypA, hypB);
	printf("SURFACE-FRAME-READER mismatches=%d frames=%d\n", mismatches, FRAMES);
	fflush(stdout);
	return 0;
}

/* The writer publishes the reference with each frame and waits for the reader's confirmation. */
static int writer(CFRef *surfaces, int to_child, int from_child)
{
	struct frame_msg msg;
	char ack = 0;
	int i;

	for (i = 0; i < FRAMES; i++) {
		const struct colour *colour = &palette[i % 5];

		msg.frame = (uint32_t)i;
		msg.slot = (uint32_t)(i % POOL);
		msg.refY = colour->y;
		msg.refU = colour->u;
		msg.refV = colour->v;
		if (!write_frame(surfaces[msg.slot], colour))
			return 1;
		if (write(to_child, &msg, sizeof(msg)) != (ssize_t)sizeof(msg))
			return 1;
		if (!read_exact(from_child, &ack, 1) || ack != 'A')
			return 1;
	}
	return 0;
}
/* END_FRAME_LOOP */

/* START_BOOTSTRAP_PORT */
/* The bootstrap port of this task. A forked child has its own port name space: ask the task for its
 * bootstrap port instead of passing the number the parent held. */
static mach_port_t own_bootstrap_port(void)
{
	mach_port_t port = MACH_PORT_NULL;

	task_get_special_port(mach_task_self(), TASK_BOOTSTRAP_PORT, &port);
	return port;
}
/* END_BOOTSTRAP_PORT */

/* START_CHILD_EXIT */
/* A child that leaves through _exit does not flush stdio: say why it failed before it goes. */
static void child_exit(int code)
{
	fflush(stdout);
	_exit(code);
}
/* END_CHILD_EXIT */

/* START_SETUP */
int main(void)
{
	CFRef surfaces[POOL];
	mach_port_t ports[POOL], service = MACH_PORT_NULL;
	uint32_t expectedIDs[POOL];
	int readyFD[2], frameFD[2], ackFD[2], status = 0, failed = 0;
	char name[96], ready = 0;
	kern_return_t kr = MACH_MSG_SUCCESS;
	pid_t pid;
	int i;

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
	if (pipe(readyFD) != 0 || pipe(frameFD) != 0 || pipe(ackFD) != 0) {
		printf("SURFACE-FRAME-READER setup-failed pipe\n");
		return 2;
	}
	pid = fork();
	if (pid < 0) {
		printf("SURFACE-FRAME-READER setup-failed fork\n");
		return 2;
	}
	if (pid == 0) {
		CFRef childSurfaces[POOL];
		mach_port_t childPorts[POOL], service = MACH_PORT_NULL;
		uint32_t childIDs[POOL];

		close(readyFD[0]);
		close(frameFD[1]);
		close(ackFD[0]);
		snprintf(name, sizeof(name), "surface-frame-reader.%ld", (long)getpid());
		kr = bootstrap_check_in(own_bootstrap_port(), name, &service);
		if (kr != KERN_SUCCESS || !MACH_PORT_VALID(service)) {
			printf("SURFACE-FRAME-READER setup-failed check-in kr=%d\n", kr);
			child_exit(2);
		}
		if (write(readyFD[1], "R", 1) != 1) {
			printf("SURFACE-FRAME-READER setup-failed ready\n");
			child_exit(2);
		}
		kr = receive_ports(service, childPorts, childIDs);
		if (kr != MACH_MSG_SUCCESS) {
			printf("SURFACE-FRAME-READER setup-failed receive-ports kr=%d\n", kr);
			child_exit(2);
		}
		for (i = 0; i < POOL; i++) {
			childSurfaces[i] = IOSurfaceLookupFromMachPort(childPorts[i]);
			if (childSurfaces[i] == NULL || IOSurfaceGetID(childSurfaces[i]) != childIDs[i]) {
				printf("SURFACE-FRAME-READER setup-failed child-surface\n");
				child_exit(2);
			}
		}
		failed = reader(childSurfaces, frameFD[0], ackFD[1]);
		close(frameFD[0]);
		close(ackFD[1]);
		child_exit(failed ? 1 : 0);
	}
	close(readyFD[1]);
	close(frameFD[0]);
	close(ackFD[0]);
	if (!read_exact(readyFD[0], &ready, 1) || ready != 'R') {
		printf("SURFACE-FRAME-READER setup-failed ready-wait\n");
		return 2;
	}
	snprintf(name, sizeof(name), "surface-frame-reader.%ld", (long)pid);
	kr = bootstrap_look_up(own_bootstrap_port(), name, &service);
	if (kr != KERN_SUCCESS || !MACH_PORT_VALID(service)) {
		printf("SURFACE-FRAME-READER setup-failed look-up kr=%d\n", kr);
		return 2;
	}
	kr = send_ports(service, ports, expectedIDs);
	if (kr != MACH_MSG_SUCCESS) {
		printf("SURFACE-FRAME-READER setup-failed send-ports kr=%d\n", kr);
		return 2;
	}
	failed = writer(surfaces, frameFD[1], ackFD[0]);
	close(readyFD[0]);
	close(frameFD[1]);
	close(ackFD[0]);
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0 || failed) {
		printf("SURFACE-FRAME-READER setup-failed child-status=%d failed=%d\n", status, failed);
		return 1;
	}
	for (i = 0; i < POOL; i++)
		mach_port_deallocate(mach_task_self(), ports[i]);
	mach_port_deallocate(mach_task_self(), service);
	return 0;
}
/* END_SETUP */
