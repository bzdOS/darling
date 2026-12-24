/* iosurface-probe.c - a surface as two processes of a browser use it: create, write, hand it over as a mach port,
 * read and write it in an exec'ed second process, plus ports that are not surfaces and headers that lie.
 * The second process gets the port through mach_ports_register, which fork and exec carry over.
 * The only link dependency is libSystem; CoreFoundation and IOSurface are loaded at run time.
 * The last line is "PROBE-OK ..." or "PROBE-FAIL ..."; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <dlfcn.h>
#include <sys/wait.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

typedef const void *CFRef;

#define SURFACE_WIDTH 301
#define SURFACE_HEIGHT 200
#define HEADER_BYTES 16384		/* where the pixels start inside the memory entry */
#define HEADER_WORDS 50		/* the fixed geometry at the front of the header */

/* START_IMPORTS */
static CFRef (*cfNumberCreate)(CFRef, long, const void *);
static CFRef (*cfDictionaryCreateMutable)(CFRef, long, const void *, const void *);
static void (*cfDictionarySetValue)(CFRef, const void *, const void *);
static CFRef (*cfStringCreate)(CFRef, const char *, unsigned);
static CFRef (*cfArrayCreate)(CFRef, const void **, long, const void *);
static int (*cfEqual)(CFRef, CFRef);
static unsigned long (*cfGetTypeID)(CFRef);
static void (*cfRelease)(CFRef);
static const void *dictKeys, *dictValues, *arrayCallbacks;

#define SURFACE_FUNCTIONS(X) \
	X(CFRef, IOSurfaceCreate, (CFRef)) \
	X(unsigned long, IOSurfaceGetTypeID, (void)) \
	X(int, IOSurfaceLock, (CFRef, uint32_t, uint32_t *)) \
	X(int, IOSurfaceUnlock, (CFRef, uint32_t, uint32_t *)) \
	X(void *, IOSurfaceGetBaseAddress, (CFRef)) \
	X(void *, IOSurfaceGetBaseAddressOfPlane, (CFRef, size_t)) \
	X(size_t, IOSurfaceGetAllocSize, (CFRef)) \
	X(size_t, IOSurfaceGetWidth, (CFRef)) \
	X(size_t, IOSurfaceGetHeight, (CFRef)) \
	X(size_t, IOSurfaceGetBytesPerRow, (CFRef)) \
	X(size_t, IOSurfaceGetBytesPerElement, (CFRef)) \
	X(size_t, IOSurfaceGetElementHeight, (CFRef)) \
	X(uint32_t, IOSurfaceGetPixelFormat, (CFRef)) \
	X(size_t, IOSurfaceGetPlaneCount, (CFRef)) \
	X(size_t, IOSurfaceGetHeightOfPlane, (CFRef, size_t)) \
	X(size_t, IOSurfaceGetBytesPerRowOfPlane, (CFRef, size_t)) \
	X(size_t, IOSurfaceGetElementHeightOfPlane, (CFRef, size_t)) \
	X(uint32_t, IOSurfaceGetID, (CFRef)) \
	X(uint32_t, IOSurfaceGetSeed, (CFRef)) \
	X(CFRef, IOSurfaceLookup, (uint32_t)) \
	X(mach_port_t, IOSurfaceCreateMachPort, (CFRef)) \
	X(CFRef, IOSurfaceLookupFromMachPort, (mach_port_t)) \
	X(CFRef, IOSurfaceCreateXPCObject, (CFRef)) \
	X(CFRef, IOSurfaceLookupFromXPCObject, (CFRef)) \
	X(void, IOSurfaceSetValue, (CFRef, CFRef, CFRef)) \
	X(CFRef, IOSurfaceCopyValue, (CFRef, CFRef)) \
	X(void, IOSurfaceRemoveValue, (CFRef, CFRef)) \
	X(size_t, IOSurfaceAlignProperty, (CFRef, size_t)) \
	X(void, IOSurfaceIncrementUseCount, (CFRef)) \
	X(void, IOSurfaceDecrementUseCount, (CFRef)) \
	X(int32_t, IOSurfaceGetUseCount, (CFRef)) \
	X(unsigned char, IOSurfaceIsInUse, (CFRef)) \
	X(int, IOSurfaceSetPurgeable, (CFRef, uint32_t, uint32_t *))

#define DECLARE(type, name, arguments) static type (*name) arguments;
SURFACE_FUNCTIONS(DECLARE)

#define CONSTANTS(X) X(Width) X(Height) X(PixelFormat) X(BytesPerElement) X(BytesPerRow) X(AllocSize) X(PlaneInfo) \
	X(PlaneWidth) X(PlaneHeight) X(PlaneBytesPerRow) X(PlaneBytesPerElement) X(PlaneOffset) X(PlaneSize)
#define DECLARE_KEY(name) static CFRef k##name;
CONSTANTS(DECLARE_KEY)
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
	int length = snprintf(line, sizeof(line), "PROBE-FAIL %siosurface signal=%d case=%s\n",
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
	void *surface = dlopen("/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface", RTLD_NOW);
	Dl_info info;
	int missing = 0;

	if (cf == NULL || surface == NULL) {
		printf("dlopen: %s\n", dlerror());
		return 0;
	}
#define NEED(handle, pointer, symbol) do { *(void **)(&pointer) = dlsym(handle, symbol); \
	if (pointer == NULL) { printf("missing symbol %s\n", symbol); missing++; } } while (0)
	NEED(cf, cfNumberCreate, "CFNumberCreate");
	NEED(cf, cfDictionaryCreateMutable, "CFDictionaryCreateMutable");
	NEED(cf, cfDictionarySetValue, "CFDictionarySetValue");
	NEED(cf, cfStringCreate, "CFStringCreateWithCString");
	NEED(cf, cfArrayCreate, "CFArrayCreate");
	NEED(cf, cfEqual, "CFEqual");
	NEED(cf, cfGetTypeID, "CFGetTypeID");
	NEED(cf, cfRelease, "CFRelease");
	NEED(cf, dictKeys, "kCFTypeDictionaryKeyCallBacks");
	NEED(cf, dictValues, "kCFTypeDictionaryValueCallBacks");
	NEED(cf, arrayCallbacks, "kCFTypeArrayCallBacks");
#define LOAD_FUNCTION(type, name, arguments) NEED(surface, name, #name);
	SURFACE_FUNCTIONS(LOAD_FUNCTION)
#define LOAD_KEY(name) do { CFRef *slot = dlsym(surface, "kIOSurface" #name); \
	if (slot == NULL) { printf("missing constant %s\n", #name); missing++; } else k##name = *slot; } while (0);
	CONSTANTS(LOAD_KEY)
	if (missing)
		return 0;
	if (dladdr((const void *)IOSurfaceCreate, &info) == 0 || strstr(info.dli_fname, "IOSurface.framework") == NULL) {
		printf("IOSurfaceCreate does not come from IOSurface.framework\n");
		return 0;
	}
	printf("image: %s\n", info.dli_fname);
	return 1;
}
/* END_LOAD */

static CFRef text(const char *s)
{
	return cfStringCreate(NULL, s, 0x08000100 /* UTF-8 */);
}

static CFRef new_dictionary(void)
{
	return cfDictionaryCreateMutable(NULL, 0, dictKeys, dictValues);
}

static void set_number(CFRef dictionary, CFRef key, long long value)
{
	CFRef number = cfNumberCreate(NULL, 4 /* SInt64 */, &value);

	cfDictionarySetValue(dictionary, key, number);
	cfRelease(number);
}

/* the property set of a software output buffer of the browser */
static CFRef create_surface(long long width, long long height)
{
	CFRef properties = new_dictionary();
	size_t row = IOSurfaceAlignProperty(kBytesPerRow, width * 4);
	CFRef surface;

	set_number(properties, kWidth, width);
	set_number(properties, kHeight, height);
	set_number(properties, kPixelFormat, 'BGRA');
	set_number(properties, kBytesPerElement, 4);
	set_number(properties, kBytesPerRow, row);
	set_number(properties, kAllocSize, IOSurfaceAlignProperty(kAllocSize, row * height));
	surface = IOSurfaceCreate(properties);
	cfRelease(properties);
	return surface;
}

static void fill(CFRef surface, unsigned salt)
{
	unsigned char *base = IOSurfaceGetBaseAddress(surface);
	size_t row = IOSurfaceGetBytesPerRow(surface);
	size_t x, y;

	for (y = 0; y < SURFACE_HEIGHT; y++)
		for (x = 0; x < SURFACE_WIDTH * 4; x++)
			base[y * row + x] = (unsigned char)(x * 7 + y * 13 + salt);
}

static int filled_with(CFRef surface, unsigned salt)
{
	const unsigned char *base = IOSurfaceGetBaseAddress(surface);
	size_t row = IOSurfaceGetBytesPerRow(surface);
	size_t x, y;

	for (y = 0; y < SURFACE_HEIGHT; y++)
		for (x = 0; x < SURFACE_WIDTH * 4; x++)
			if (base[y * row + x] != (unsigned char)(x * 7 + y * 13 + salt))
				return 0;
	return 1;
}

static void check_shape(CFRef surface)
{
	CHECK(IOSurfaceGetWidth(surface) == SURFACE_WIDTH && IOSurfaceGetHeight(surface) == SURFACE_HEIGHT, "size");
	CHECK(IOSurfaceGetBytesPerRow(surface) == 1216, "bytes-per-row");
	CHECK(IOSurfaceGetBytesPerElement(surface) == 4, "bytes-per-element");
	CHECK(IOSurfaceGetPixelFormat(surface) == 'BGRA', "pixel-format");
	CHECK(IOSurfaceGetPlaneCount(surface) == 0, "plane-count");
	CHECK(IOSurfaceGetAllocSize(surface) >= 1216 * SURFACE_HEIGHT, "alloc-size");
	CHECK(((uintptr_t)IOSurfaceGetBaseAddress(surface) & 0xfff) == 0, "base-alignment");
}

/* START_SECOND_PROCESS */
/* runs in the exec'ed process: the port is the only thing it was given */
static int child(uint32_t expected_id, int to_parent, int from_parent)
{
	mach_port_array_t ports = NULL;
	mach_msg_type_number_t count = 0;
	CFRef surface, key, expected, value;
	char byte = 'w';

	current_case = "child-lookup";
	CHECK(mach_ports_lookup(mach_task_self(), &ports, &count) == KERN_SUCCESS && count >= 1, "child-ports-lookup");
	if (failures)
		return 1;
	surface = IOSurfaceLookupFromMachPort(ports[0]);
	CHECK(surface != NULL, "child-lookup-from-port");
	if (surface == NULL)
		return 1;
	check_shape(surface);
	CHECK(IOSurfaceGetID(surface) == expected_id, "child-surface-id");
	CHECK(filled_with(surface, 1), "child-reads-parent-pixels");
	key = text("IOSurfaceColorSpace");
	expected = text("probe-color-space");
	value = IOSurfaceCopyValue(surface, key);
	CHECK(value != NULL && cfEqual(value, expected), "child-reads-value");
	IOSurfaceIncrementUseCount(surface);
	CHECK(IOSurfaceLock(surface, 0, NULL) == KERN_SUCCESS, "child-lock");
	fill(surface, 2);
	CHECK(IOSurfaceUnlock(surface, 0, NULL) == KERN_SUCCESS, "child-unlock");

	write(to_parent, &byte, 1);
	read(from_parent, &byte, 1);
	IOSurfaceDecrementUseCount(surface);
	cfRelease(surface);
	return failures != 0;
}

static void test_second_process(CFRef surface, const char *path)
{
	mach_port_t port = IOSurfaceCreateMachPort(surface);
	int up[2], down[2], status = 0;
	char id[16], up_fd[16], down_fd[16], byte = 0;
	uint32_t seed = IOSurfaceGetSeed(surface);
	pid_t pid;

	begin("second-process");
	CHECK(MACH_PORT_VALID(port), "create-mach-port");
	CHECK(mach_ports_register(mach_task_self(), &port, 1) == KERN_SUCCESS, "ports-register");
	CHECK(pipe(up) == 0 && pipe(down) == 0, "pipe");
	snprintf(id, sizeof(id), "%u", IOSurfaceGetID(surface));
	snprintf(up_fd, sizeof(up_fd), "%d", up[1]);
	snprintf(down_fd, sizeof(down_fd), "%d", down[0]);

	pid = fork();
	CHECK(pid >= 0, "fork");
	if (pid == 0) {
		close(up[0]);
		close(down[1]);
		execl(path, path, "child", id, up_fd, down_fd, (char *)NULL);
		printf("exec %s failed\n", path);
		_exit(2);
	}
	if (pid < 0)
		return;
	close(up[1]);
	close(down[0]);

	if (read(up[0], &byte, 1) == 1) {
		CHECK(filled_with(surface, 2), "parent-sees-child-pixels");
		CHECK(IOSurfaceIsInUse(surface), "in-use-while-child-holds");
		CHECK(IOSurfaceGetUseCount(surface) == 0, "local-use-count-is-local");
		CHECK(IOSurfaceGetSeed(surface) == seed + 1, "seed-after-child-write");
		write(down[1], &byte, 1);
	} else {
		CHECK(0, "child-never-wrote");
	}
	close(up[0]);
	close(down[1]);
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "child-exit");
	CHECK(!IOSurfaceIsInUse(surface), "not-in-use-after-child");

	mach_ports_register(mach_task_self(), NULL, 0);
	mach_port_deallocate(mach_task_self(), port);
}
/* END_SECOND_PROCESS */

static mach_port_urefs_t send_refs(mach_port_t port)
{
	mach_port_urefs_t refs = 0;

	mach_port_get_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, &refs);
	return refs;
}

static mach_port_t memory_entry(mach_vm_size_t size, unsigned char **mapped)
{
	memory_object_size_t entry_size = size;
	mach_port_t entry = MACH_PORT_NULL;
	mach_vm_address_t address = 0;

	if (mach_make_memory_entry_64(mach_task_self(), &entry_size, 0, MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
				      &entry, MACH_PORT_NULL) != KERN_SUCCESS)
		return MACH_PORT_NULL;
	if (mach_vm_map(mach_task_self(), &address, entry_size, 0, VM_FLAGS_ANYWHERE, entry, 0, FALSE,
			VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE) != KERN_SUCCESS)
		return MACH_PORT_NULL;
	if (mapped != NULL)
		*mapped = (unsigned char *)(uintptr_t)address;
	return entry;
}

static void expect_refused(mach_port_t port, const char *what)
{
	CFRef surface;

	begin(what);
	surface = IOSurfaceLookupFromMachPort(port);
	CHECK(surface == NULL, what);
	if (surface != NULL)
		cfRelease(surface);
}

/* everything the accessors of an accepted surface promise must be memory we can touch */
static void touch(CFRef surface)
{
	size_t planes = IOSurfaceGetPlaneCount(surface);
	size_t i, count = planes ? planes : 1;

	for (i = 0; i < count; i++) {
		volatile unsigned char *base = IOSurfaceGetBaseAddressOfPlane(surface, i);
		size_t step = IOSurfaceGetElementHeightOfPlane(surface, i);
		size_t rows = step ? (IOSurfaceGetHeightOfPlane(surface, i) + step - 1) / step : 0;
		size_t bytes = rows * IOSurfaceGetBytesPerRowOfPlane(surface, i);

		CHECK(base != NULL && bytes != 0 && bytes <= IOSurfaceGetAllocSize(surface), "accepted-plane-in-bounds");
		if (base != NULL && bytes != 0 && bytes <= IOSurfaceGetAllocSize(surface)) {
			(void)base[0];
			(void)base[bytes - 1];
		}
	}
}

/* START_FOREIGN_PORTS */
static void test_foreign_ports(CFRef surface)
{
	mach_port_t ordinary = MACH_PORT_NULL, receive = MACH_PORT_NULL, entry, port;
	unsigned char *bytes = NULL, *real = NULL;
	uint32_t original, words[2] = { 0xffffffffu, 0 };
	mach_vm_address_t address = 0;
	int i, k, accepted = 0;

	expect_refused(MACH_PORT_NULL, "port-null");
	expect_refused(MACH_PORT_DEAD, "port-dead");
	expect_refused((mach_port_t)0x7fffff03, "port-unknown-name");

	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &receive);
	expect_refused(receive, "port-receive-only");
	mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &ordinary);
	mach_port_insert_right(mach_task_self(), ordinary, ordinary, MACH_MSG_TYPE_MAKE_SEND);
	expect_refused(ordinary, "port-not-memory");
	CHECK(send_refs(ordinary) == 1, "refused-lookup-keeps-rights");

	entry = memory_entry(65536, &bytes);
	CHECK(entry != MACH_PORT_NULL, "junk-entry");
	if (entry != MACH_PORT_NULL) {
		memset(bytes, 0xaa, 65536);
		expect_refused(entry, "entry-of-junk");
	}
	entry = memory_entry(4096, NULL);
	CHECK(entry != MACH_PORT_NULL, "small-entry");
	if (entry != MACH_PORT_NULL)
		expect_refused(entry, "entry-smaller-than-header");

	port = IOSurfaceCreateMachPort(surface);
	CHECK(mach_vm_map(mach_task_self(), &address, HEADER_BYTES, 0, VM_FLAGS_ANYWHERE, port, 0, FALSE,
			  VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE) == KERN_SUCCESS,
	      "map-real-header");
	if (address == 0)
		return;
	real = (unsigned char *)(uintptr_t)address;

	/* a genuine header in an entry that lacks the pixels it names */
	entry = memory_entry(HEADER_BYTES, &bytes);
	if (entry != MACH_PORT_NULL) {
		memcpy(bytes, real, HEADER_BYTES);
		expect_refused(entry, "header-without-pixels");
	}

	begin("header-words");
	for (i = 0; i < HEADER_WORDS; i++) {
		for (k = 0; k < 2; k++) {
			CFRef found;

			memcpy(&original, real + 4 * i, 4);
			if (original == words[k])
				continue;
			memcpy(real + 4 * i, &words[k], 4);
			found = IOSurfaceLookupFromMachPort(port);
			if (found != NULL) {
				accepted++;
				touch(found);
				cfRelease(found);
			}
			memcpy(real + 4 * i, &original, 4);
		}
	}
	printf("header words: %d altered headers accepted, all in bounds unless a check failed\n", accepted);
	mach_vm_deallocate(mach_task_self(), address, HEADER_BYTES);
	mach_port_deallocate(mach_task_self(), port);
}
/* END_FOREIGN_PORTS */

/* what the browser process does for every frame */
static void test_frames(CFRef surface)
{
	mach_port_t port = IOSurfaceCreateMachPort(surface);
	mach_port_urefs_t before = send_refs(port);
	CFRef previous = NULL;
	int i, ok = 0;

	begin("frames");
	for (i = 0; i < 200; i++) {
		mach_port_t frame = IOSurfaceCreateMachPort(surface);
		CFRef found = IOSurfaceLookupFromMachPort(frame);

		if (found != NULL && found != surface && found != previous && IOSurfaceGetID(found) == IOSurfaceGetID(surface))
			ok++;
		if (previous != NULL)
			cfRelease(previous);
		previous = found;
		mach_port_deallocate(mach_task_self(), frame);
	}
	if (previous != NULL)
		cfRelease(previous);
	CHECK(ok == 200, "lookup-per-frame");
	CHECK(send_refs(port) == before, "no-send-right-leak");
	mach_port_deallocate(mach_task_self(), port);
}

static void test_values_and_counts(CFRef surface)
{
	CFRef key = text("IOSurfaceColorSpace"), value = text("probe-color-space"), other = text("probe-other"), got;
	uint32_t old = 99, seed, after = 0;

	begin("values");
	IOSurfaceSetValue(surface, key, value);
	got = IOSurfaceCopyValue(surface, key);
	CHECK(got != NULL && cfEqual(got, value), "copy-value");
	CHECK(IOSurfaceCopyValue(surface, other) == NULL, "absent-value");
	IOSurfaceSetValue(surface, other, value);
	IOSurfaceRemoveValue(surface, other);
	CHECK(IOSurfaceCopyValue(surface, other) == NULL, "removed-value");
	got = IOSurfaceCopyValue(surface, key);
	CHECK(got != NULL && cfEqual(got, value), "value-survives-removal-of-another");

	begin("use-count");
	CHECK(!IOSurfaceIsInUse(surface), "new-surface-not-in-use");
	IOSurfaceIncrementUseCount(surface);
	IOSurfaceIncrementUseCount(surface);
	CHECK(IOSurfaceGetUseCount(surface) == 2 && IOSurfaceIsInUse(surface), "use-count-two");
	IOSurfaceDecrementUseCount(surface);
	IOSurfaceDecrementUseCount(surface);
	IOSurfaceDecrementUseCount(surface);
	CHECK(IOSurfaceGetUseCount(surface) == 0 && !IOSurfaceIsInUse(surface), "use-count-back-to-zero");

	begin("lock");
	seed = IOSurfaceGetSeed(surface);
	CHECK(IOSurfaceLock(surface, 1 /* read only */, NULL) == KERN_SUCCESS, "lock-read-only");
	CHECK(IOSurfaceUnlock(surface, 1, &after) == KERN_SUCCESS && after == seed, "read-only-keeps-seed");
	CHECK(IOSurfaceUnlock(surface, 0, NULL) != KERN_SUCCESS, "unlock-without-lock");
	CHECK(IOSurfaceLock(surface, 0x80, NULL) != KERN_SUCCESS, "lock-unknown-option");

	begin("purgeable");
	CHECK(IOSurfaceSetPurgeable(surface, 1 /* volatile */, &old) == KERN_SUCCESS && old == 0, "purgeable-volatile");
	CHECK(IOSurfaceSetPurgeable(surface, 3 /* keep current */, &old) == KERN_SUCCESS && old == 1, "purgeable-keep");
	CHECK(IOSurfaceSetPurgeable(surface, 0, NULL) == KERN_SUCCESS, "purgeable-non-volatile");
	CHECK(IOSurfaceSetPurgeable(surface, 4, NULL) != KERN_SUCCESS, "purgeable-bad-state");
}

static void test_lookups(CFRef surface)
{
	CFRef found, object;
	uint32_t id = IOSurfaceGetID(surface);

	begin("lookup-by-id");
	found = IOSurfaceLookup(id);
	CHECK(found != NULL && IOSurfaceGetID(found) == id, "lookup-by-id");
	if (found != NULL)
		cfRelease(found);
	CHECK(IOSurfaceLookup(0) == NULL, "lookup-unknown-id");

	begin("xpc");
	object = IOSurfaceCreateXPCObject(surface);
	CHECK(object != NULL, "create-xpc-object");
	if (object != NULL) {
		found = IOSurfaceLookupFromXPCObject(object);
		CHECK(found != NULL && IOSurfaceGetID(found) == id, "lookup-from-xpc-object");
		if (found != NULL)
			cfRelease(found);
	}
	CHECK(IOSurfaceLookupFromXPCObject(NULL) == NULL, "lookup-from-no-object");
}

/* START_PLANES */
static CFRef plane_info(long width, long height, long element, long row, long offset)
{
	CFRef plane = new_dictionary();

	set_number(plane, kPlaneWidth, width);
	set_number(plane, kPlaneHeight, height);
	set_number(plane, kPlaneBytesPerElement, element);
	set_number(plane, kPlaneBytesPerRow, row);
	set_number(plane, kPlaneOffset, offset);
	set_number(plane, kPlaneSize, row * height);
	return plane;
}

static void test_planes(void)
{
	const void *planes[2];
	CFRef properties = new_dictionary(), array, surface, found;
	mach_port_t port;

	begin("planes");
	planes[0] = plane_info(64, 48, 1, 64, 0);
	planes[1] = plane_info(32, 24, 2, 64, 64 * 48);
	array = cfArrayCreate(NULL, planes, 2, arrayCallbacks);
	set_number(properties, kWidth, 64);
	set_number(properties, kHeight, 48);
	set_number(properties, kPixelFormat, '420v');
	set_number(properties, kAllocSize, 64 * 48 + 64 * 24);
	cfDictionarySetValue(properties, kPlaneInfo, array);
	surface = IOSurfaceCreate(properties);
	CHECK(surface != NULL, "create-planar");
	if (surface == NULL)
		return;
	port = IOSurfaceCreateMachPort(surface);
	found = IOSurfaceLookupFromMachPort(port);
	CHECK(found != NULL, "lookup-planar");
	if (found != NULL) {
		CHECK(IOSurfaceGetPlaneCount(found) == 2, "planar-count");
		CHECK(IOSurfaceGetHeightOfPlane(found, 1) == 24 && IOSurfaceGetBytesPerRowOfPlane(found, 1) == 64, "planar-shape");
		CHECK((char *)IOSurfaceGetBaseAddressOfPlane(found, 1) - (char *)IOSurfaceGetBaseAddressOfPlane(found, 0) == 64 * 48,
		      "planar-offset");
		CHECK(IOSurfaceGetBaseAddressOfPlane(found, 2) == NULL, "planar-index-out-of-range");
		touch(found);
		cfRelease(found);
	}
	mach_port_deallocate(mach_task_self(), port);
	cfRelease(surface);
}
/* END_PLANES */

static void test_bad_properties(void)
{
	CFRef properties = new_dictionary(), surface;

	begin("bad-properties");
	CHECK(IOSurfaceCreate(properties) == NULL, "create-empty");
	set_number(properties, kWidth, 100000);
	set_number(properties, kHeight, 10);
	CHECK(IOSurfaceCreate(properties) == NULL, "create-too-wide");
	set_number(properties, kWidth, 100);
	set_number(properties, kBytesPerElement, 4);
	set_number(properties, kBytesPerRow, 16);
	CHECK(IOSurfaceCreate(properties) == NULL, "create-row-too-short");
	set_number(properties, kBytesPerRow, 400);
	set_number(properties, kAllocSize, 100);
	CHECK(IOSurfaceCreate(properties) == NULL, "create-allocation-too-small");
	set_number(properties, kAllocSize, 4000);
	surface = IOSurfaceCreate(properties);
	CHECK(surface != NULL, "create-exact-allocation");
	if (surface != NULL)
		cfRelease(surface);
}

int main(int argc, char **argv)
{
	static char path[4096];
	uint32_t path_size = sizeof(path);
	CFRef surface;
	int signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGALRM, SIGTRAP };
	size_t i;

	setvbuf(stdout, NULL, _IONBF, 0);
	for (i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
		signal(signals[i], on_signal);
	alarm(90);

	if (!load()) {
		if (argc > 1)
			return 1;
		printf("PROBE-FAIL iosurface load\n");
		return 1;
	}
	if (argc == 5 && strcmp(argv[1], "child") == 0)
		return child((uint32_t)strtoul(argv[2], NULL, 10), atoi(argv[3]), atoi(argv[4]));

	begin("create");
	surface = create_surface(SURFACE_WIDTH, SURFACE_HEIGHT);
	CHECK(surface != NULL, "create");
	if (surface == NULL) {
		printf("PROBE-FAIL iosurface create\n");
		return 1;
	}
	CHECK(cfGetTypeID(surface) == IOSurfaceGetTypeID(), "type-id");
	check_shape(surface);
	CHECK(IOSurfaceLock(surface, 0, NULL) == KERN_SUCCESS, "lock");
	fill(surface, 1);
	CHECK(IOSurfaceUnlock(surface, 0, NULL) == KERN_SUCCESS, "unlock");
	CHECK(filled_with(surface, 1), "read-back");

	test_values_and_counts(surface);
	test_lookups(surface);
	test_frames(surface);
	CHECK(_NSGetExecutablePath(path, &path_size) == 0, "executable-path");
	test_second_process(surface, path);
	test_foreign_ports(surface);
	test_planes();
	test_bad_properties();

	cfRelease(surface);
	if (failures)
		printf("PROBE-FAIL iosurface failures=%d first=%s\n", failures, first_failure);
	else
		printf("PROBE-OK iosurface two processes share a surface, foreign ports are refused\n");
	return failures != 0;
}
