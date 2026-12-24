/* corewlan-no-interface-probe: CoreWLAN on a machine with no Wi-Fi hardware.
 * Reached through objc_msgSend like the neighboring AppKit probes; no window, no device.
 * Prints "COREWLAN <case> ok" / "PROBE-FAIL corewlan-no-interface: <case>" and a final
 * "PROBE-OK corewlan-no-interface: N cases"; exit 0/1.
 * Red half: on the old forwarding-only CWWiFiClient, +sharedWiFiClient is a class message
 * the instance-based forwardInvocation: does not catch, so the runtime raises
 * doesNotRecognizeSelector: and the shared-client case is red before any answer is checked. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *id;
typedef void *SEL;
typedef signed char BOOL;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define C(name) getClass(name)
#define S(name) selector(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static void check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("COREWLAN %s ok\n", name);
	} else {
		failed++;
		printf("PROBE-FAIL corewlan-no-interface: %s\n", name);
	}
	fflush(stdout);
}

static id nsstr(const char *s)
{
	static id nsstring = 0;
	if (!nsstring)
		nsstring = getClass("NSString");
	return SEND(id, const char *)(nsstring, S("stringWithUTF8String:"), s);
}

int main(void)
{
	void *rt;
	id client, names, ifaces, err, en0, cwcls;

	dlopen("/System/Library/Frameworks/CoreWLAN.framework/CoreWLAN", RTLD_NOW | RTLD_GLOBAL);
	rt = dlopen(0, RTLD_NOW | RTLD_GLOBAL);
	if (!rt) { printf("PROBE-FAIL corewlan-no-interface: dlopen runtime\n"); return 1; }
	msg = dlsym(rt, "objc_msgSend");
	getClass = (id (*)(const char *))dlsym(rt, "objc_getClass");
	selector = (SEL (*)(const char *))dlsym(rt, "sel_registerName");
	if (!msg || !getClass || !selector) {
		printf("PROBE-FAIL corewlan-no-interface: runtime symbols\n");
		return 1;
	}

	if (!C("CWWiFiClient") || !C("CWInterface")) {
		printf("PROBE-FAIL corewlan-no-interface: CoreWLAN classes missing (image not staged?)\n");
		return 1;
	}

	/* 1. the shared client is one object, answered by the class (not a forward miss) */
	client = SEND(id)(C("CWWiFiClient"), S("sharedWiFiClient"));
	check("shared-client-singleton", client != 0 &&
		client == SEND(id)(C("CWWiFiClient"), S("sharedWiFiClient")));

	/* 2. class interface names: empty array */
	names = SEND(id)(C("CWWiFiClient"), S("interfaceNames"));
	check("client-class-interface-names-empty", names != 0 &&
		SEND(BOOL, id)(names, S("isKindOfClass:"), C("NSArray")) &&
		SEND(unsigned long)(names, S("count")) == 0);

	/* 3. instance accessors: no interface, no names, no interfaces */
	check("client-interface-nil", SEND(id)(client, S("interface")) == 0);
	ifaces = SEND(id)(client, S("interfaces"));
	check("client-interfaces-empty", ifaces != 0 &&
		SEND(unsigned long)(ifaces, S("count")) == 0);
	en0 = nsstr("en0");
	check("client-interface-with-name-nil",
		SEND(id, id)(client, S("interfaceWithName:"), en0) == 0);

	/* 4. monitoring cannot start: NO plus an error; stopping what never started is YES */
	err = 0;
	check("start-monitoring-fails-with-error",
		SEND(BOOL, long, id *)(client, S("startMonitoringEventWithType:error:"), 0L, &err) == 0 &&
		err != 0);
	check("stop-one-monitoring-without-start-ok",
		SEND(BOOL, long, id *)(client, S("stopMonitoringEventWithType:error:"), 0L, (id *)0) == 1);
	check("stop-all-monitoring-without-start-ok",
		SEND(BOOL, id *)(client, S("stopMonitoringAllEventsAndReturnError:"), (id *)0) == 1);

	/* 5. legacy CWInterface class accessors: nil, empty, nil */
	cwcls = C("CWInterface");
	check("cwinterface-legacy-interface-nil", SEND(id)(cwcls, S("interface")) == 0);
	names = SEND(id)(cwcls, S("interfaceNames"));
	check("cwinterface-legacy-names-empty", names != 0 &&
		SEND(BOOL, id)(names, S("isKindOfClass:"), C("NSSet")) &&
		SEND(unsigned long)(names, S("count")) == 0);
	check("cwinterface-legacy-with-name-nil",
		SEND(id, id)(cwcls, S("interfaceWithName:"), en0) == 0);

	if (failed) {
		printf("PROBE-FAIL corewlan-no-interface: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK corewlan-no-interface: %d cases\n", total);
	return 0;
}
