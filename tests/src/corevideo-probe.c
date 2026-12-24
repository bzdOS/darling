/* corevideo-probe.c - the display link and surface-backed pixel buffers as a browser uses them: a link calls back at the
 * screen rate without spinning, stops when told (also from inside its callback), and survives its release; a pixel
 * buffer shows the memory of its surface and a pool makes new ones.
 * The only link dependency is libSystem; CoreFoundation, IOSurface and CoreVideo are loaded at run time.
 * The last line is "PROBE-OK ..." or "PROBE-FAIL ..."; exit code 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <signal.h>
#include <dlfcn.h>
#include <sys/resource.h>

typedef const void *CFRef;

typedef struct {
	int64_t value;
	int32_t scale;
	int32_t flags;
} cv_time;

typedef struct {
	uint32_t version;
	int32_t videoTimeScale;
	int64_t videoTime;
	uint64_t hostTime;
	double rateScalar;
	int64_t videoRefreshPeriod;
	unsigned char smpte[24];
	uint64_t flags;
	uint64_t reserved;
} cv_time_stamp;

typedef int (*link_callback)(CFRef, const cv_time_stamp *, const cv_time_stamp *, uint64_t, uint64_t *, void *);

#define ALREADY_RUNNING (-6671)
#define NOT_RUNNING (-6672)
#define CALLBACKS_NOT_SET (-6673)
#define WOULD_EXCEED_THRESHOLD (-6689)

/* START_IMPORTS */
static CFRef (*cfNumberCreate)(CFRef, long, const void *);
static CFRef (*cfDictionaryCreateMutable)(CFRef, long, const void *, const void *);
static void (*cfDictionarySetValue)(CFRef, const void *, const void *);
static void (*cfRelease)(CFRef);
static const void *dictKeys, *dictValues;

static CFRef (*ioSurfaceCreate)(CFRef);
static void *(*ioSurfaceGetBaseAddress)(CFRef);

#define VIDEO_FUNCTIONS(X) \
	X(int, CVDisplayLinkCreateWithCGDisplay, (uint32_t, CFRef *)) \
	X(uint32_t, CVDisplayLinkGetCurrentCGDisplay, (CFRef)) \
	X(int, CVDisplayLinkSetOutputCallback, (CFRef, link_callback, void *)) \
	X(int, CVDisplayLinkStart, (CFRef)) \
	X(int, CVDisplayLinkStop, (CFRef)) \
	X(unsigned char, CVDisplayLinkIsRunning, (CFRef)) \
	X(cv_time, CVDisplayLinkGetNominalOutputVideoRefreshPeriod, (CFRef)) \
	X(void, CVDisplayLinkRelease, (CFRef)) \
	X(int, CVPixelBufferCreateWithIOSurface, (CFRef, CFRef, CFRef, CFRef *)) \
	X(CFRef, CVPixelBufferGetIOSurface, (CFRef)) \
	X(size_t, CVPixelBufferGetWidth, (CFRef)) \
	X(size_t, CVPixelBufferGetHeight, (CFRef)) \
	X(size_t, CVPixelBufferGetPlaneCount, (CFRef)) \
	X(int, CVPixelBufferLockBaseAddress, (CFRef, uint64_t)) \
	X(int, CVPixelBufferUnlockBaseAddress, (CFRef, uint64_t)) \
	X(void *, CVPixelBufferGetBaseAddress, (CFRef)) \
	X(void, CVPixelBufferRelease, (CFRef)) \
	X(int, CVPixelBufferPoolCreate, (CFRef, CFRef, CFRef, CFRef *)) \
	X(int, CVPixelBufferPoolCreatePixelBuffer, (CFRef, CFRef, CFRef *)) \
	X(int, CVPixelBufferPoolCreatePixelBufferWithAuxAttributes, (CFRef, CFRef, CFRef, CFRef *)) \
	X(void, CVPixelBufferPoolRelease, (CFRef))

#define DECLARE(type, name, arguments) static type (*name) arguments;
VIDEO_FUNCTIONS(DECLARE)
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
	int length = snprintf(line, sizeof(line), "PROBE-FAIL %scorevideo signal=%d case=%s\n",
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
static CFRef constant(void *handle, const char *symbol)
{
	CFRef *slot = dlsym(handle, symbol);

	if (slot == NULL) {
		printf("missing constant %s\n", symbol);
		printf("PROBE-FAIL corevideo load\n");
		exit(1);
	}
	return *slot;
}

static void *surface_library, *video_library;

static int load(void)
{
	void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW);
	Dl_info info;
	int missing = 0;

	surface_library = dlopen("/System/Library/Frameworks/IOSurface.framework/Versions/A/IOSurface", RTLD_NOW);
	video_library = dlopen("/System/Library/Frameworks/CoreVideo.framework/Versions/A/CoreVideo", RTLD_NOW);
	if (cf == NULL || surface_library == NULL || video_library == NULL) {
		printf("dlopen: %s\n", dlerror());
		return 0;
	}
#define NEED(handle, pointer, symbol) do { *(void **)(&pointer) = dlsym(handle, symbol); \
	if (pointer == NULL) { printf("missing symbol %s\n", symbol); missing++; } } while (0)
	NEED(cf, cfNumberCreate, "CFNumberCreate");
	NEED(cf, cfDictionaryCreateMutable, "CFDictionaryCreateMutable");
	NEED(cf, cfDictionarySetValue, "CFDictionarySetValue");
	NEED(cf, cfRelease, "CFRelease");
	NEED(cf, dictKeys, "kCFTypeDictionaryKeyCallBacks");
	NEED(cf, dictValues, "kCFTypeDictionaryValueCallBacks");
	NEED(surface_library, ioSurfaceCreate, "IOSurfaceCreate");
	NEED(surface_library, ioSurfaceGetBaseAddress, "IOSurfaceGetBaseAddress");
#define LOAD_FUNCTION(type, name, arguments) NEED(video_library, name, #name);
	VIDEO_FUNCTIONS(LOAD_FUNCTION)
	if (missing)
		return 0;
	if (dladdr((const void *)CVDisplayLinkStart, &info) == 0 || strstr(info.dli_fname, "CoreVideo.framework") == NULL) {
		printf("CVDisplayLinkStart does not come from CoreVideo.framework\n");
		return 0;
	}
	printf("image: %s\n", info.dli_fname);
	return 1;
}
/* END_LOAD */

/* START_DISPLAY_LINK */
typedef struct {
	volatile int calls;
	volatile int bad_stamps;
	int stop_at, release_at;
} counter;

static int tick(CFRef link, const cv_time_stamp *now, const cv_time_stamp *output, uint64_t flags_in,
    uint64_t *flags_out, void *context)
{
	counter *c = context;
	int call = __sync_add_and_fetch(&c->calls, 1);

	/* a browser keeps the period in 32 bits and divides by the time scale */
	if (now->videoTimeScale <= 0 || now->hostTime == 0 || output->hostTime <= now->hostTime ||
	    output->videoRefreshPeriod <= 0 || output->videoRefreshPeriod > INT32_MAX)
		__sync_add_and_fetch(&c->bad_stamps, 1);
	if (call == c->stop_at)
		CVDisplayLinkStop(link);
	if (call == c->release_at)
		CVDisplayLinkRelease(link);
	return 0;
}

static CFRef new_link(counter *c)
{
	CFRef link = NULL;

	CHECK(CVDisplayLinkCreateWithCGDisplay(1, &link) == 0 && link != NULL, "create display link");
	if (link == NULL) {
		printf("PROBE-FAIL corevideo create\n");
		exit(1);
	}
	if (c != NULL)
		CHECK(CVDisplayLinkSetOutputCallback(link, tick, c) == 0, "set callback");
	return link;
}

static double cpu_seconds(void)
{
	struct rusage usage;

	getrusage(RUSAGE_SELF, &usage);
	return usage.ru_utime.tv_sec + usage.ru_stime.tv_sec + (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
}

static int test_running(void)
{
	static counter c;
	CFRef link;
	cv_time period;
	double seconds, cpu;
	int rate, stopped_at;

	begin("idle link");
	link = new_link(NULL);
	CHECK(CVDisplayLinkGetCurrentCGDisplay(link) == 1, "current display");
	CHECK(!CVDisplayLinkIsRunning(link), "new link is not running");
	CHECK(CVDisplayLinkStart(link) == CALLBACKS_NOT_SET, "start without a callback is refused");
	CHECK(CVDisplayLinkStop(link) == NOT_RUNNING, "stop of an idle link is refused");
	period = CVDisplayLinkGetNominalOutputVideoRefreshPeriod(link);
	seconds = period.scale > 0 ? (double)period.value / period.scale : 0;
	CHECK(seconds > 0.004 && seconds < 0.05, "nominal refresh period");

	begin("running link");
	CHECK(CVDisplayLinkSetOutputCallback(link, tick, &c) == 0, "set callback");
	CHECK(CVDisplayLinkStart(link) == 0, "start");
	CHECK(CVDisplayLinkStart(link) == ALREADY_RUNNING, "second start is refused");
	CHECK(CVDisplayLinkIsRunning(link), "started link is running");
	cpu = cpu_seconds();
	sleep(1);
	cpu = cpu_seconds() - cpu;
	rate = c.calls;
	printf("callbacks in one second: %d, cpu %.3f s, period %lld/%d\n", rate, cpu, (long long)period.value,
	    period.scale);
	CHECK(rate >= 30 && rate <= 250, "callbacks come at a screen rate");
	CHECK(cpu < 0.3, "the link does not spin");
	CHECK(c.bad_stamps == 0, "time stamps");

	begin("stop and start again");
	CHECK(CVDisplayLinkStop(link) == 0, "stop");
	CHECK(!CVDisplayLinkIsRunning(link), "stopped link is not running");
	stopped_at = c.calls;
	usleep(200000);
	CHECK(c.calls == stopped_at, "no callback after stop");
	CHECK(CVDisplayLinkStart(link) == 0, "start again");
	usleep(200000);
	CHECK(c.calls > stopped_at, "callbacks come back");
	CHECK(CVDisplayLinkStop(link) == 0, "stop again");
	CVDisplayLinkRelease(link);
	return rate;
}

static void test_endings(void)
{
	static counter stopping, releasing, dropped;
	CFRef link;
	int seen;

	begin("stop from the callback");
	stopping.stop_at = 3;
	link = new_link(&stopping);
	CHECK(CVDisplayLinkStart(link) == 0, "start");
	usleep(300000);
	CHECK(stopping.calls == 3, "no callback after a stop inside one");
	CHECK(!CVDisplayLinkIsRunning(link), "stopped from the callback");
	CVDisplayLinkRelease(link);

	begin("release from the callback");
	releasing.release_at = 3;
	link = new_link(&releasing);
	CHECK(CVDisplayLinkStart(link) == 0, "start");
	usleep(300000);
	CHECK(releasing.calls == 3, "no callback after a release inside one");

	begin("release while running");
	link = new_link(&dropped);
	CHECK(CVDisplayLinkStart(link) == 0, "start");
	usleep(100000);
	CVDisplayLinkRelease(link);
	seen = dropped.calls;
	usleep(200000);
	CHECK(dropped.calls == seen, "no callback after release");
}
/* END_DISPLAY_LINK */

/* START_PIXEL_BUFFERS */
static void set_number(CFRef dictionary, CFRef key, long long value)
{
	CFRef number = cfNumberCreate(NULL, 4 /* SInt64 */, &value);

	cfDictionarySetValue(dictionary, key, number);
	cfRelease(number);
}

static CFRef new_dictionary(void)
{
	return cfDictionaryCreateMutable(NULL, 0, dictKeys, dictValues);
}

static void test_surface_buffer(void)
{
	CFRef properties, surface, buffer = NULL;

	begin("pixel buffer over a surface");
	properties = new_dictionary();
	set_number(properties, constant(surface_library, "kIOSurfaceWidth"), 64);
	set_number(properties, constant(surface_library, "kIOSurfaceHeight"), 32);
	set_number(properties, constant(surface_library, "kIOSurfaceBytesPerElement"), 4);
	set_number(properties, constant(surface_library, "kIOSurfacePixelFormat"), 'BGRA');
	surface = ioSurfaceCreate(properties);
	cfRelease(properties);
	CHECK(surface != NULL, "create surface");
	if (surface == NULL)
		return;
	CHECK(CVPixelBufferCreateWithIOSurface(NULL, surface, NULL, &buffer) == 0 && buffer != NULL, "wrap surface");
	if (buffer != NULL) {
		CHECK(CVPixelBufferGetIOSurface(buffer) == surface, "buffer keeps its surface");
		CHECK(CVPixelBufferGetWidth(buffer) == 64 && CVPixelBufferGetHeight(buffer) == 32, "buffer size");
		CHECK(CVPixelBufferLockBaseAddress(buffer, 0) == 0, "lock");
		CHECK(CVPixelBufferGetBaseAddress(buffer) == ioSurfaceGetBaseAddress(surface), "same memory");
		CHECK(CVPixelBufferUnlockBaseAddress(buffer, 0) == 0, "unlock");
		CVPixelBufferRelease(buffer);
	}
	cfRelease(surface);
}

static void test_pool(void)
{
	CFRef attributes, limit, pool = NULL, first = NULL, second = NULL;

	begin("pixel buffer pool");
	attributes = new_dictionary();
	set_number(attributes, constant(video_library, "kCVPixelBufferWidthKey"), 64);
	set_number(attributes, constant(video_library, "kCVPixelBufferHeightKey"), 32);
	set_number(attributes, constant(video_library, "kCVPixelBufferPixelFormatTypeKey"), '420v');
	CHECK(CVPixelBufferPoolCreate(NULL, NULL, attributes, &pool) == 0 && pool != NULL, "create pool");
	cfRelease(attributes);
	if (pool == NULL)
		return;
	CHECK(CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &first) == 0 && first != NULL, "buffer from pool");
	if (first != NULL) {
		CHECK(CVPixelBufferGetPlaneCount(first) == 2, "two planes");
		CHECK(CVPixelBufferGetIOSurface(first) != NULL, "pool buffer has a surface");
	}
	limit = new_dictionary();
	set_number(limit, constant(video_library, "kCVPixelBufferPoolAllocationThresholdKey"), 1);
	CHECK(CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(NULL, pool, limit, &second) == WOULD_EXCEED_THRESHOLD,
	    "allocation threshold");
	cfRelease(limit);
	if (first != NULL)
		CVPixelBufferRelease(first);
	CVPixelBufferPoolRelease(pool);
}
/* END_PIXEL_BUFFERS */

int main(void)
{
	int rate;

	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGSEGV, on_signal);
	signal(SIGBUS, on_signal);
	signal(SIGABRT, on_signal);
	signal(SIGILL, on_signal);
	signal(SIGTRAP, on_signal);
	signal(SIGALRM, on_signal);
	alarm(30);

	if (!load()) {
		printf("PROBE-FAIL corevideo load\n");
		return 1;
	}
	rate = test_running();
	test_endings();
	test_surface_buffer();
	test_pool();

	if (failures != 0) {
		printf("PROBE-FAIL corevideo failures=%d first=%s\n", failures, first_failure);
		return 1;
	}
	printf("PROBE-OK corevideo display link %d callbacks per second, pixel buffers follow their surfaces\n", rate);
	return 0;
}
