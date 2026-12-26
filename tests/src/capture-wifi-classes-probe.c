/* capture-wifi-classes-probe: the ten capture classes are compiled once and loaded in two images.
 * Both AVFoundation and the wrapper the browser binds its two-level classes from are opened; dladdr
 * proves the class objects come from different images, and the class and instance method lists
 * (selector name and type encoding) of each of the ten classes are compared between them.
 * The capture authorization and the empty device list are answered alike by both images.
 * Prints "CAPTURE-CLASSES <case> ok" / "PROBE-FAIL capture-wifi-classes-probe: <case>", then
 * PROBE-OK/PROBE-FAIL; exit 0/1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *Class;
typedef void *SEL;
typedef void *Method;
typedef void *id;
typedef signed char BOOL;

static id (*msgSend)(id, SEL, ...);
static SEL (*selRegister)(const char *);
static const char *(*selName)(SEL);
static Class (*objectGetClass)(id);
static Method *(*getInstanceMethod)(Class, SEL);
static Method *(*copyMethods)(Class, unsigned int *);
static SEL (*methodName)(Method);
static const char *(*methodTypes)(Method);

extern void *dispatch_semaphore_create(long value);
extern long dispatch_semaphore_signal(void *semaphore);
extern long dispatch_semaphore_wait(void *semaphore, unsigned long long timeout);
extern unsigned long long dispatch_time(unsigned long long when, long long delta);

static int failed, total;

static void check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("CAPTURE-CLASSES %s ok\n", name);
	} else {
		failed++;
		printf("PROBE-FAIL capture-wifi-classes-probe: %s\n", name);
	}
	fflush(stdout);
}

struct entry { const char *name, *types; };

static int cmp_entry(const void *a, const void *b)
{
	const struct entry *x = a, *y = b;
	int c = strcmp(x->name, y->name);
	return c ? c : strcmp(x->types, y->types);
}

static int collect(Class c, SEL (*getName)(Method), const char *(*getTypes)(Method),
                   struct entry *out, unsigned int cap)
{
	unsigned int n = 0, i;
	Method *list = copyMethods(c, &n);
	if (n > cap) { free(list); return -1; }
	for (i = 0; i < n; i++) {
		out[i].name = selName(getName(list[i]));
		out[i].types = getTypes(list[i]);
	}
	free(list);
	qsort(out, n, sizeof out[0], cmp_entry);
	return (int)n;
}

static int same_methods(Class a, Class b, int instance)
{
	Class ca = instance ? a : objectGetClass(a), cb = instance ? b : objectGetClass(b);
	struct entry ea[64], eb[64];
	int na = collect(ca, methodName, methodTypes, ea, 64);
	int nb = collect(cb, methodName, methodTypes, eb, 64);
	if (na < 0 || nb < 0 || na != nb) return 0;
	for (int i = 0; i < na; i++)
		if (strcmp(ea[i].name, eb[i].name) || strcmp(ea[i].types, eb[i].types)) return 0;
	return 1;
}

static const char *const names[10] = {
	"AVCaptureDevice", "AVCaptureDeviceDiscoverySession", "AVCaptureDeviceInput",
	"AVCapturePhotoOutput", "AVCapturePhotoSettings", "AVCaptureSession",
	"AVCaptureVideoDataOutput", "AVSampleBufferAudioRenderer", "AVSampleBufferDisplayLayer",
	"AVSampleBufferRenderSynchronizer",
};

int main(void)
{
	static const char *const images[2] = {
		"/System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation",
		"/usr/lib/AVFoundationExtras.dylib",
	};
	void *h[2], *runtime;
	Class cls[2][10];
	Dl_info info[2];
	char name[128];
	int i;

	runtime = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	if (!runtime) { printf("PROBE-FAIL capture-wifi-classes-probe: libobjc %s\n", dlerror()); return 1; }
	msgSend = dlsym(RTLD_DEFAULT, "objc_msgSend");
	selRegister = dlsym(RTLD_DEFAULT, "sel_registerName");
	selName = dlsym(RTLD_DEFAULT, "sel_getName");
	objectGetClass = dlsym(RTLD_DEFAULT, "object_getClass");
	getInstanceMethod = dlsym(RTLD_DEFAULT, "class_getInstanceMethod");
	copyMethods = dlsym(RTLD_DEFAULT, "class_copyMethodList");
	methodName = dlsym(RTLD_DEFAULT, "method_getName");
	methodTypes = dlsym(RTLD_DEFAULT, "method_getTypeEncoding");
	if (!msgSend || !selRegister || !selName || !objectGetClass || !getInstanceMethod ||
	    !copyMethods || !methodName || !methodTypes) {
		printf("PROBE-FAIL capture-wifi-classes-probe: runtime symbols\n");
		return 1;
	}
	for (i = 0; i < 2; i++) {
		h[i] = dlopen(images[i], RTLD_NOW | RTLD_LOCAL);
		if (!h[i]) { printf("PROBE-FAIL capture-wifi-classes-probe: dlopen %s\n", dlerror()); return 1; }
	}
	for (i = 0; i < 10; i++) {
		snprintf(name, sizeof name, "OBJC_CLASS_$_%s", names[i]);
		cls[0][i] = dlsym(h[0], name);
		cls[1][i] = dlsym(h[1], name);
		if (!cls[0][i] || !cls[1][i]) {
			printf("PROBE-FAIL capture-wifi-classes-probe: %s missing in an image\n", names[i]);
			return 1;
		}
	}
	if (!dladdr(cls[0][0], &info[0]) || !dladdr(cls[1][0], &info[1]) ||
	    !info[0].dli_fname || !info[1].dli_fname ||
	    !strcmp(info[0].dli_fname, info[1].dli_fname) ||
	    !strstr(info[0].dli_fname, "AVFoundation.framework") ||
	    !strstr(info[1].dli_fname, "AVFoundationExtras.dylib")) {
		printf("PROBE-FAIL capture-wifi-classes-probe: distinct-images %s / %s\n",
			info[0].dli_fname ? info[0].dli_fname : "(null)",
			info[1].dli_fname ? info[1].dli_fname : "(null)");
		return 1;
	}
	check("distinct-images", 1);
	/* START_REALIZE_CLASSES
	 * Contract: class_copyMethodList reads class_rw_t::ro_or_rw_ext and assumes the class is
	 * realized. These stub classes have no +load, so _read_images leaves their bits pointing to
	 * class_ro_t in __objc_const; class_getInstanceMethod realizes a class and its metaclass
	 * without +initialize before their method lists are inspected.
	 * END_REALIZE_CLASSES */
	SEL sRealize = selRegister("self");
	for (i = 0; i < 2; i++)
		for (int j = 0; j < 10; j++)
			getInstanceMethod(cls[i][j], sRealize);
	for (i = 0; i < 10; i++) {
		snprintf(name, sizeof name, "class-methods-%s", names[i]);
		check(name, same_methods(cls[0][i], cls[1][i], 0));
		snprintf(name, sizeof name, "instance-methods-%s", names[i]);
		check(name, same_methods(cls[0][i], cls[1][i], 1));
	}
	SEL sStatus = selRegister("authorizationStatusForMediaType:");
	SEL sRequest = selRegister("requestAccessForMediaType:completionHandler:");
	SEL sDiscovery = selRegister("discoverySessionWithDeviceTypes:mediaType:position:");
	SEL sDevices = selRegister("devices");
	SEL sCount = selRegister("count");
	for (i = 0; i < 2; i++) {
		const char *tag = i ? "Extras" : "AVFoundation";
		long status = (long)msgSend(cls[i][0], sStatus, 0);
		snprintf(name, sizeof name, "status-denied-%s", tag);
		check(name, status == 2);
		__block int granted = -1;
		void *answered = dispatch_semaphore_create(0);
		msgSend(cls[i][0], sRequest, 0, ^(BOOL allowed) {
			granted = allowed;
			dispatch_semaphore_signal(answered);
		});
		long late = dispatch_semaphore_wait(answered, dispatch_time(0, 10LL * 1000000000LL));
		snprintf(name, sizeof name, "request-answers-no-%s", tag);
		check(name, !late && granted == 0);
		id session = msgSend(cls[i][1], sDiscovery, 0, 0, 0);
		id list = session ? msgSend(session, sDevices) : 0;
		long count = list ? (long)msgSend(list, sCount) : -1;
		snprintf(name, sizeof name, "devices-empty-%s", tag);
		check(name, count == 0);
	}
	if (failed) {
		printf("PROBE-FAIL capture-wifi-classes-probe: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK capture-wifi-classes-probe: %d cases\n", total);
	return 0;
}
