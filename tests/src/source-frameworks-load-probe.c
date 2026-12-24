/* source-frameworks-load-probe: IOBluetooth, LocalAuthentication, SecurityInterface and UserNotifications load from
 * their installed paths, give their main class themselves and answer as a machine without the hardware answers.
 * IOBluetooth: no controller, its power off. LocalAuthentication: a context is an object that keeps what it is told
 * and has evaluated nothing. SecurityInterface: the certificate panel class makes instances. UserNotifications: the
 * two action identifiers have the system's values, also through the wrapper the browser binds them from.
 * Each image provides any compatibility version, as a binary linked against a wrapper of it may require.
 * Red on a stand-in image: no functions, no constants, and -init of its root classes answers nothing.
 * Prints "SRCFW <case> ok" / "PROBE-FAIL source-frameworks-load: <case>", then PROBE-OK/PROBE-FAIL; exit 0/1. */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef void *id;
typedef void *SEL;
typedef signed char BOOL;

#define FRAMEWORK(name) "/System/Library/Frameworks/" name ".framework/Versions/A/" name

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static const char *(*imageName)(id);
#define C(name) getClass(name)
#define S(name) selector(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

/* the parts of <mach-o/loader.h> and <dlfcn.h> read here */
struct header { unsigned int magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, reserved; };
struct command { unsigned int cmd, cmdsize; };
struct id_dylib { unsigned int cmd, cmdsize, name, timestamp, current_version, compatibility_version; };
struct address_info { const char *fname; const void *fbase; const char *sname; const void *saddr; };

/* compatibility_version of the image that holds this address; 0 when it is not an image with an install name */
static unsigned int compatibility_version(const void *address)
{
	int (*addressInfo)(const void *, struct address_info *) =
		(int (*)(const void *, struct address_info *))dlsym(RTLD_DEFAULT, "dladdr");
	struct address_info info;
	const struct header *header;
	const char *at;
	unsigned int i;

	if (!addressInfo || !addressInfo(address, &info) || !info.fbase)
		return 0;
	header = (const struct header *)info.fbase;
	at = (const char *)(header + 1);
	for (i = 0; i < header->ncmds; i++, at += ((const struct command *)at)->cmdsize)
		if (((const struct command *)at)->cmd == 0xd /* LC_ID_DYLIB */)
			return ((const struct id_dylib *)at)->compatibility_version;
	return 0;
}

static int failed, total;
static int check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("SRCFW %s ok\n", name);
	} else {
		failed++;
		printf("PROBE-FAIL source-frameworks-load: %s\n", name);
	}
	fflush(stdout);
	return ok;
}

static id nsstr(const char *s)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

/* the image loads and the class is the one this image defines */
static void *load(const char *path, const char *label, const char *cls, const char *ownImage)
{
	void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	const char *from = 0;
	char name[128];

	if (!handle) {
		printf("SRCFW %s: %s\n", label, dlerror());
		snprintf(name, sizeof name, "%s-loads", label);
		check(name, 0);
		return 0;
	}
	if (C(cls))
		from = imageName(C(cls));
	snprintf(name, sizeof name, "%s-gives-%s", label, cls);
	if (!check(name, from && strstr(from, ownImage))) {
		printf("SRCFW %s is from %s\n", cls, from ? from : "nowhere");
		return handle;
	}
	snprintf(name, sizeof name, "%s-provides-any-version", label);
	check(name, compatibility_version(C(cls)) == 0xffffffffu);
	return handle;
}

static int string_is(id string, const char *wanted)
{
	return string && SEND(BOOL, id)(string, S("isEqualToString:"), nsstr(wanted));
}

static void bluetooth(void)
{
	void *h = load(FRAMEWORK("IOBluetooth"), "iobluetooth", "IOBluetoothHostController",
		"/IOBluetooth.framework/");
	unsigned char (*available)(void);
	int (*power)(void);

	if (!h)
		return;
	available = (unsigned char (*)(void))dlsym(h, "IOBluetoothLocalDeviceAvailable");
	power = (int (*)(void))dlsym(h, "IOBluetoothPreferenceGetControllerPowerState");
	check("iobluetooth-no-controller", available && power && !available() && power() == 0);
}

static void authentication(void)
{
	id context;

	if (!load(FRAMEWORK("LocalAuthentication"), "localauthentication", "LAContext",
			"/LocalAuthentication.framework/"))
		return;
	context = SEND(id)(SEND(id)(C("LAContext"), S("alloc")), S("init"));
	if (!check("localauthentication-context-is-an-object",
			context && SEND(BOOL, id)(context, S("isKindOfClass:"), C("NSObject"))))
		return;
	SEND(void, id)(context, S("setLocalizedFallbackTitle:"), nsstr("probe"));
	check("localauthentication-context-keeps-its-title",
		string_is(SEND(id)(context, S("localizedFallbackTitle")), "probe"));
	check("localauthentication-nothing-evaluated", SEND(id)(context, S("evaluatedPolicyDomainState")) == 0);
}

static void security_interface(void)
{
	id panel;

	if (!load(FRAMEWORK("SecurityInterface"), "securityinterface", "SFCertificatePanel",
			"/SecurityInterface.framework/"))
		return;
	panel = SEND(id)(SEND(id)(C("SFCertificatePanel"), S("alloc")), S("init"));
	check("securityinterface-panel-is-an-instance",
		panel && SEND(BOOL, id)(panel, S("isKindOfClass:"), C("SFCertificatePanel")) &&
		SEND(BOOL, id)(panel, S("isKindOfClass:"), C("NSObject")));
}

static int identifier_is(void *handle, const char *symbol, const char *wanted)
{
	id *constant = handle ? (id *)dlsym(handle, symbol) : 0;

	return constant && string_is(*constant, wanted);
}

static int identifiers(void *handle)
{
	return identifier_is(handle, "UNNotificationDefaultActionIdentifier",
			"com.apple.UNNotificationDefaultActionIdentifier") &&
		identifier_is(handle, "UNNotificationDismissActionIdentifier",
			"com.apple.UNNotificationDismissActionIdentifier");
}

static void notifications(void)
{
	void *h = load(FRAMEWORK("UserNotifications"), "usernotifications", "UNUserNotificationCenter",
		"/UserNotifications.framework/");

	if (!h)
		return;
	check("usernotifications-action-identifiers", identifiers(h));
	check("usernotifications-wrapper-action-identifiers",
		identifiers(dlopen("/usr/lib/UserNotificationsExtras.dylib", RTLD_NOW | RTLD_LOCAL)));
}

/* Foundation first: the runtime and NSString are there whatever an image under test brings with it */
static int runtime(void)
{
	if (!dlopen("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL))
		return 0;
	msg = dlsym(RTLD_DEFAULT, "objc_msgSend");
	getClass = (id (*)(const char *))dlsym(RTLD_DEFAULT, "objc_getClass");
	selector = (SEL (*)(const char *))dlsym(RTLD_DEFAULT, "sel_registerName");
	imageName = (const char *(*)(id))dlsym(RTLD_DEFAULT, "class_getImageName");
	if (!msg || !getClass || !selector || !imageName)
		return 0;
	SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));
	return 1;
}

int main(void)
{
	if (!runtime()) {
		printf("PROBE-FAIL source-frameworks-load: Foundation: %s\n", dlerror());
		return 1;
	}
	bluetooth();
	authentication();
	security_interface();
	notifications();

	if (failed || !total) {
		printf("PROBE-FAIL source-frameworks-load: %d of %d cases\n", failed, total);
		return 1;
	}
	printf("PROBE-OK source-frameworks-load: %d cases\n", total);
	return 0;
}
