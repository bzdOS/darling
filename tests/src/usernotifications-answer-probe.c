/* usernotifications-answer-probe: UserNotifications always answers, and the answer
 * is a denial. Authorization and add requests reply NO with UNErrorDomain code 1,
 * settings report denied, and fetch handlers reply empty; every handler is called
 * exactly once asynchronously. Handlers run on a background queue, so a semaphore
 * waits for each answer.
 * Prints "UNANSWER <case> ok" / "PROBE-FAIL usernotifications-answer: <case>", then
 * PROBE-OK/PROBE-FAIL; exit 0/1. */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef signed char BOOL;

extern void *dispatch_semaphore_create(long value);
extern long dispatch_semaphore_signal(void *sem);
extern long dispatch_semaphore_wait(void *sem, unsigned long long timeout);
extern unsigned long long dispatch_time(unsigned long long when, long long delta);

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;

static void check(const char *name, int ok)
{
	total++;
	if (ok) {
		printf("UNANSWER %s ok\n", name);
	} else {
		failed++;
		printf("PROBE-FAIL usernotifications-answer: %s\n", name);
	}
	fflush(stdout);
}

static id nsstr(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static long error_code(id error)
{
	return error ? SEND(long)(error, S("code")) : -1;
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *un = dlopen(FW "UserNotifications.framework/Versions/A/UserNotifications", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !un) {
		printf("PROBE-FAIL usernotifications-answer: cannot load frameworks: %s\n", dlerror());
		return 1;
	}
	msg = dlsym(objc, "objc_msgSend");
	getClass = dlsym(objc, "objc_getClass");
	selector = dlsym(objc, "sel_registerName");
	if (!msg || !getClass || !selector) {
		printf("PROBE-FAIL usernotifications-answer: runtime symbols\n");
		return 1;
	}
	void *(*push_pool)(void) = dlsym(objc, "objc_autoreleasePoolPush");
	push_pool();

	id center = SEND(id)(C("UNUserNotificationCenter"), S("currentNotificationCenter"));
	if (!center) {
		printf("PROBE-FAIL usernotifications-answer: no notification center\n");
		return 1;
	}
	const long long FIVE_S = 5LL * 1000000000LL;

	{
		void *sem = dispatch_semaphore_create(0);
		__block int calls = 0;
		__block BOOL granted = 1;
		__block long code = -1;
		void (^handler)(BOOL, id) = ^(BOOL g, id err) {
			calls++;
			granted = g;
			code = error_code(err);
			dispatch_semaphore_signal(sem);
		};
		SEND(void, unsigned long, void (^)(BOOL, id))(center,
			S("requestAuthorizationWithOptions:completionHandler:"), 0, handler);
		long late = dispatch_semaphore_wait(sem, dispatch_time(0, FIVE_S));
		check("authorization-denied-once", !late && calls == 1 && granted == 0 && code == 1);
	}

	{
		void *sem = dispatch_semaphore_create(0);
		__block int calls = 0;
		__block long status = -1;
		void (^handler)(id) = ^(id settings) {
			calls++;
			if (settings)
				status = SEND(long)(settings, S("authorizationStatus"));
			dispatch_semaphore_signal(sem);
		};
		SEND(void, void (^)(id))(center, S("getNotificationSettingsWithCompletionHandler:"), handler);
		long late = dispatch_semaphore_wait(sem, dispatch_time(0, FIVE_S));
		check("settings-denied-once", !late && calls == 1 && status == 1);
	}

	{
		id content = SEND(id)(SEND(id)(C("UNMutableNotificationContent"), S("alloc")), S("init"));
		id request = SEND(id, id, id, id)(C("UNNotificationRequest"),
			S("requestWithIdentifier:content:trigger:"), nsstr("probe-request"), content, 0);
		void *sem = dispatch_semaphore_create(0);
		__block int calls = 0;
		__block long code = -1;
		void (^handler)(id) = ^(id err) {
			calls++;
			code = error_code(err);
			dispatch_semaphore_signal(sem);
		};
		SEND(void, id, void (^)(id))(center,
			S("addNotificationRequest:withCompletionHandler:"), request, handler);
		long late = dispatch_semaphore_wait(sem, dispatch_time(0, FIVE_S));
		check("add-request-denied-once", !late && calls == 1 && code == 1);
	}

	{
		void *sem = dispatch_semaphore_create(0);
		__block int calls = 0;
		__block long count = -1;
		void (^handler)(id) = ^(id notes) {
			calls++;
			if (notes)
				count = SEND(unsigned long)(notes, S("count"));
			dispatch_semaphore_signal(sem);
		};
		SEND(void, void (^)(id))(center, S("getDeliveredNotificationsWithCompletionHandler:"), handler);
		long late = dispatch_semaphore_wait(sem, dispatch_time(0, FIVE_S));
		check("delivered-empty-once", !late && calls == 1 && count == 0);
	}

	{
		void *sem = dispatch_semaphore_create(0);
		__block int calls = 0;
		__block long count = -1;
		void (^handler)(id) = ^(id requests) {
			calls++;
			if (requests)
				count = SEND(unsigned long)(requests, S("count"));
			dispatch_semaphore_signal(sem);
		};
		SEND(void, void (^)(id))(center, S("getPendingNotificationRequestsWithCompletionHandler:"), handler);
		long late = dispatch_semaphore_wait(sem, dispatch_time(0, FIVE_S));
		check("pending-empty-once", !late && calls == 1 && count == 0);
	}

	if (failed)
		printf("PROBE-FAIL usernotifications-answer: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK usernotifications-answer: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
