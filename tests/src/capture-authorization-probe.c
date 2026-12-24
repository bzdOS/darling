/* capture-authorization-probe: the capture authorization of a machine with no camera and no microphone.
 * AVCaptureDevice is defined by AVFoundation and by the wrapper the browser binds it from, so both class objects are
 * asked: the status is denied, and a request calls its handler with NO.
 * Prints "CAPTURE <image> <case> ok" / "PROBE-FAIL capture-authorization: <image> <case>", then
 * PROBE-OK/PROBE-FAIL; exit 0/1. */
#include <dlfcn.h>
#include <stdio.h>

typedef void *SEL;
typedef signed char BOOL;

extern void *dispatch_semaphore_create(long value);
extern long dispatch_semaphore_signal(void *semaphore);
extern long dispatch_semaphore_wait(void *semaphore, unsigned long long timeout);
extern unsigned long long dispatch_time(unsigned long long when, long long delta);

static int failed, total;
static void check(const char *image, const char *name, int ok)
{
	total++;
	if (ok) {
		printf("CAPTURE %s %s ok\n", image, name);
	} else {
		failed++;
		printf("PROBE-FAIL capture-authorization: %s %s\n", image, name);
	}
	fflush(stdout);
}

int main(void)
{
	static const char *const images[][2] = {
		{"AVFoundation", "/System/Library/Frameworks/AVFoundation.framework/Versions/A/AVFoundation"},
		{"AVFoundationExtras", "/usr/lib/AVFoundationExtras.dylib"},
	};
	void *msg;
	SEL (*selector)(const char *);
	int i;

	for (i = 0; i < 2; i++) {
		const char *image = images[i][0];
		void *handle = dlopen(images[i][1], RTLD_NOW | RTLD_LOCAL);
		void *cls = handle ? dlsym(handle, "OBJC_CLASS_$_AVCaptureDevice") : 0;
		__block int granted = -1;
		void *answered;
		long status, late;

		if (!cls) {
			printf("PROBE-FAIL capture-authorization: %s: %s\n", image, dlerror());
			return 1;
		}
		msg = dlsym(RTLD_DEFAULT, "objc_msgSend");
		selector = (SEL (*)(const char *))dlsym(RTLD_DEFAULT, "sel_registerName");
		if (!msg || !selector) {
			printf("PROBE-FAIL capture-authorization: runtime symbols\n");
			return 1;
		}

		status = ((long (*)(void *, SEL, void *))msg)(cls, selector("authorizationStatusForMediaType:"), 0);
		check(image, "status-denied", status == 2);

		answered = dispatch_semaphore_create(0);
		((void (*)(void *, SEL, void *, void (^)(BOOL)))msg)(cls,
			selector("requestAccessForMediaType:completionHandler:"), 0,
			^(BOOL allowed) {
				granted = allowed;
				dispatch_semaphore_signal(answered);
			});
		late = dispatch_semaphore_wait(answered, dispatch_time(0, 10LL * 1000000000LL));
		check(image, "request-answers-no", !late && granted == 0);
	}

	if (failed) {
		printf("PROBE-FAIL capture-authorization: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK capture-authorization: %d cases\n", total);
	return 0;
}
