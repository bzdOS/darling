/* corelocation-answer-probe: CoreLocation always answers, and the answer is a
 * denial. Location services are off and authorization is denied; the delegate
 * gets the authorization-changed callback after setDelegate: and authorization
 * requests, start/request location fail with kCLErrorDenied, and a callback queued
 * for a delegate that was removed or replaced before delivery is not sent to the
 * old delegate. Main-queue callbacks are pumped with the run loop.
 * Prints "CLANSWER <case> ok" / "PROBE-FAIL corelocation-answer: <case>", then
 * PROBE-OK/PROBE-FAIL; exit 0/1. */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef signed char BOOL;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static long g_auth, g_fail, g_code;
static char g_domain[128];

static void check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("CLANSWER %s ok\n", name);
	} else {
		failed++;
		printf("PROBE-FAIL corelocation-answer: %s (auth=%ld fail=%ld code=%ld domain=%s)\n",
		       name, g_auth, g_fail, g_code, g_domain);
	}
	fflush(stdout);
}

static void did_change_auth(id self, SEL cmd, id manager)
{
	(void)self;
	(void)cmd;
	(void)manager;
	g_auth++;
}

static void did_fail(id self, SEL cmd, id manager, id error)
{
	(void)self;
	(void)cmd;
	(void)manager;
	g_fail++;
	g_code = SEND(long)(error, S("code"));
	id domain = SEND(id)(error, S("domain"));
	if (domain) {
		const char *s = SEND(const char *)(domain, S("UTF8String"));
		if (s) {
			strncpy(g_domain, s, sizeof(g_domain) - 1);
			g_domain[sizeof(g_domain) - 1] = '\0';
		}
	}
}

static void pump(double seconds)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), seconds);
	while (SEND(double)(until, S("timeIntervalSinceNow")) > 0) {
		id runloop = SEND(id)(C("NSRunLoop"), S("currentRunLoop"));
		SEND(void, id)(runloop, S("runUntilDate:"), until);
	}
}

static id new_manager(void)
{
	return SEND(id)(SEND(id)(C("CLLocationManager"), S("alloc")), S("init"));
}

static id new_delegate(void)
{
	return SEND(id)(SEND(id)(C("CLAnswerDelegate"), S("alloc")), S("init"));
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *cl = dlopen(FW "CoreLocation.framework/Versions/A/CoreLocation", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !cf || !foundation || !cl) {
		printf("PROBE-FAIL corelocation-answer: cannot load frameworks: %s\n", dlerror());
		return 1;
	}
	msg = dlsym(objc, "objc_msgSend");
	getClass = dlsym(objc, "objc_getClass");
	selector = dlsym(objc, "sel_registerName");
	id (*allocate_class)(id, const char *, size_t) = dlsym(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = dlsym(objc, "class_addMethod");
	void (*register_class)(id) = dlsym(objc, "objc_registerClassPair");
	void *(*push_pool)(void) = dlsym(objc, "objc_autoreleasePoolPush");
	void *(*class_get_class_method)(id, SEL) = dlsym(objc, "class_getClassMethod");
	if (!msg || !getClass || !selector || !allocate_class || !add_method || !register_class || !class_get_class_method) {
		printf("PROBE-FAIL corelocation-answer: runtime symbols\n");
		return 1;
	}
	push_pool();

	id delegate_cls = allocate_class(C("NSObject"), "CLAnswerDelegate", 0);
	add_method(delegate_cls, S("locationManagerDidChangeAuthorization:"), (void *)did_change_auth, "v24@0:8@16");
	add_method(delegate_cls, S("locationManager:didFailWithError:"), (void *)did_fail, "v32@0:8@16@24");
	register_class(delegate_cls);

	if (!class_get_class_method(C("CLLocationManager"), S("locationServicesEnabled"))) {
		printf("PROBE-FAIL corelocation-answer: services-disabled (no method)\n");
		return 1;
	}
	if (!class_get_class_method(C("CLLocationManager"), S("authorizationStatus"))) {
		printf("PROBE-FAIL corelocation-answer: class-status-denied (no method)\n");
		return 1;
	}
	long enabled = SEND(signed char)(C("CLLocationManager"), S("locationServicesEnabled"));
	check("services-disabled", enabled == 0);
	long class_status = SEND(long)(C("CLLocationManager"), S("authorizationStatus"));
	check("class-status-denied", class_status == 2);
	id m0 = new_manager();
	long inst_status = SEND(long)(m0, S("authorizationStatus"));
	check("instance-status-denied", inst_status == 2);

	id m1 = new_manager();
	id d1 = new_delegate();
	g_auth = 0;
	SEND(void, id)(m1, S("setDelegate:"), d1);
	pump(1.0);
	check("set-delegate-auth-once", g_auth == 1);

	id m2 = new_manager();
	id d2 = new_delegate();
	g_auth = 0;
	SEND(void, id)(m2, S("setDelegate:"), d2);
	SEND(void, id)(m2, S("setDelegate:"), 0);
	pump(1.0);
	check("delegate-nil-before-delivery-zero-calls", g_auth == 0);

	id m3 = new_manager();
	id d3 = new_delegate();
	SEND(void, id)(m3, S("setDelegate:"), d3);
	pump(0.6);
	g_auth = 0;
	SEND(void)(m3, S("requestWhenInUseAuthorization"));
	pump(1.0);
	check("authorization-request-callback-once", g_auth == 1);

	id m4 = new_manager();
	id d4 = new_delegate();
	SEND(void, id)(m4, S("setDelegate:"), d4);
	pump(0.6);
	g_fail = 0;
	g_code = 0;
	g_domain[0] = '\0';
	SEND(void)(m4, S("startUpdatingLocation"));
	pump(1.0);
	check("start-updating-denied-once", g_fail == 1 && g_code == 1 && strcmp(g_domain, "kCLErrorDomain") == 0);

	id m5 = new_manager();
	id d5 = new_delegate();
	SEND(void, id)(m5, S("setDelegate:"), d5);
	pump(0.6);
	g_fail = 0;
	g_code = 0;
	g_domain[0] = '\0';
	SEND(void)(m5, S("requestLocation"));
	pump(1.0);
	check("request-location-denied-once", g_fail == 1 && g_code == 1 && strcmp(g_domain, "kCLErrorDomain") == 0);

	if (failed)
		printf("PROBE-FAIL corelocation-answer: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK corelocation-answer: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
