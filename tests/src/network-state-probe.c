/* network-state-probe: the SystemConfiguration answers follow this host's interfaces and the proxy
 * environment, and their objects and run loop sources are released cleanly. Functions are bound as
 * Chrome binds them: the dynamic store from IOKitExtras.dylib, the rest from SystemConfigurationExtras.
 * PROBE-LINK: System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
 * PROBE-LINK: usr/lib/IOKitExtras.dylib
 * PROBE-LINK: usr/lib/SystemConfigurationExtras.dylib
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * PROBE-LINK: usr/lib/libicucore.A.dylib
 */
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef const void *R;
typedef unsigned char Bool;
struct context { long version; void *info; const void *(*retain)(const void *); void (*release)(const void *); void *describe; };

extern R CFStringCreateWithCString(R, const char *, unsigned int);
extern Bool CFStringGetCString(R, char *, long, unsigned int);
extern R CFArrayCreate(R, const void **, long, const void *);
extern long CFArrayGetCount(R);
extern const void *CFArrayGetValueAtIndex(R, long);
extern const void *CFDictionaryGetValue(R, const void *);
extern long CFDictionaryGetCount(R);
extern void CFDictionaryGetKeysAndValues(R, const void **, const void **);
extern Bool CFNumberGetValue(R, long, void *);
extern unsigned long CFGetTypeID(R), CFStringGetTypeID(void), CFArrayGetTypeID(void);
extern long CFGetRetainCount(R);
extern R CFRetain(R);
extern void CFRelease(R);
extern R CFRunLoopGetCurrent(void);
extern int CFRunLoopRunInMode(R, double, Bool);
extern void CFRunLoopAddSource(R, R, R);
extern void CFRunLoopRemoveSource(R, R, R);
extern const R kCFRunLoopDefaultMode, kCFRunLoopCommonModes, kCFBooleanTrue;
extern const char kCFTypeArrayCallBacks[];

extern R SCDynamicStoreCreate(R, R, void (*)(R, R, void *), struct context *);
extern Bool SCDynamicStoreSetNotificationKeys(R, R, R);
extern R SCDynamicStoreCreateRunLoopSource(R, R, long);
extern R SCDynamicStoreCopyValue(R, R);
extern int SCError(void);
extern R SCDynamicStoreKeyCreateNetworkGlobalEntity(R, R, R);
extern R SCDynamicStoreCopyProxies(R);
extern R SCNetworkReachabilityCreateWithAddress(R, const void *);
extern R SCNetworkReachabilityCreateWithName(R, const char *);
extern Bool SCNetworkReachabilityGetFlags(R, unsigned int *);
extern Bool SCNetworkReachabilitySetCallback(R, void (*)(R, unsigned int, void *), struct context *);
extern Bool SCNetworkReachabilityScheduleWithRunLoop(R, R, R);
extern Bool SCNetworkReachabilityUnscheduleFromRunLoop(R, R, R);
extern R SCNetworkInterfaceCopyAll(void);
extern R SCNetworkInterfaceGetBSDName(R);
extern R SCNetworkInterfaceGetHardwareAddressString(R);
extern const R kSCDynamicStoreDomainState, kSCEntNetIPv4, kSCEntNetIPv6, kSCEntNetInterface;
extern const R kSCPropNetProxiesHTTPEnable, kSCPropNetProxiesHTTPProxy, kSCPropNetProxiesHTTPPort,
	kSCPropNetProxiesHTTPSEnable, kSCPropNetProxiesHTTPSProxy, kSCPropNetProxiesHTTPSPort,
	kSCPropNetProxiesSOCKSEnable, kSCPropNetProxiesSOCKSProxy, kSCPropNetProxiesSOCKSPort,
	kSCPropNetProxiesExceptionsList;

#define UTF8 0x08000100u
#define LOCAL_FLAGS 0x10002u /* Reachable | IsLocalAddress */

static int bad;
static void check(const char *name, int ok, const char *detail)
{
	if (ok)
		printf("NETSTATE %s ok\n", name);
	else
		printf("NETSTATE %s FAIL %s\n", name, detail), bad++;
	fflush(stdout);
}

static R str(const char *s) { return CFStringCreateWithCString(0, s, UTF8); }
static const char *text(R s, char *out, long size)
{
	if (!s || !CFStringGetCString(s, out, size, UTF8))
		out[0] = 0;
	return out;
}
static int is_text(R s, const char *want)
{
	char b[256];
	return s && !strcmp(text(s, b, sizeof b), want);
}

/* an address another host can be reached through, the same rule the answers have to follow */
static int usable(const struct ifaddrs *a, int family)
{
	if (!a->ifa_addr || a->ifa_addr->sa_family != family || (a->ifa_flags & IFF_LOOPBACK) ||
	    (a->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING))
		return 0;
	if (family == AF_INET) {
		const unsigned char *p = (const void *)&((const struct sockaddr_in *)a->ifa_addr)->sin_addr;
		return p[0] != 127 && !(p[0] == 169 && p[1] == 254);
	}
	const unsigned char *p = (const void *)&((const struct sockaddr_in6 *)a->ifa_addr)->sin6_addr;
	return !(p[0] == 0xfe && (p[1] & 0xc0) == 0x80);
}

/* START_INTERFACES: one object for each interface name of getifaddrs, with its hardware address */
#define MAX_NAMES 512
static char names[MAX_NAMES][IFNAMSIZ + 1], macs[MAX_NAMES][64];

static int list_names(void)
{
	struct ifaddrs *list, *a;
	int n = 0;
	if (getifaddrs(&list))
		return -1;
	for (a = list; a; a = a->ifa_next) {
		int i = 0;
		while (i < n && strcmp(names[i], a->ifa_name))
			i++;
		if (i == n && n < MAX_NAMES)
			strncpy(names[n], a->ifa_name, IFNAMSIZ), macs[n][0] = 0, n++;
		if (i < MAX_NAMES && a->ifa_addr && a->ifa_addr->sa_family == AF_LINK) {
			const struct sockaddr_dl *d = (const void *)a->ifa_addr;
			const unsigned char *m = (const unsigned char *)d->sdl_data + d->sdl_nlen;
			int k, at = 0;
			for (k = 0; k < d->sdl_alen && at < 60; k++)
				at += sprintf(macs[i] + at, "%s%02x", k ? ":" : "", m[k]);
		}
	}
	freeifaddrs(list);
	return n;
}

static void interfaces(void)
{
	char detail[256] = "the list of getifaddrs kept changing";
	int ok = 0;

	for (int attempt = 0; attempt < 5 && !ok; attempt++) {
		static char seen[MAX_NAMES];
		int n = list_names();
		R all = SCNetworkInterfaceCopyAll();
		long count = all ? CFArrayGetCount(all) : -1;

		ok = n > 0 && count == n;
		if (!ok)
			snprintf(detail, sizeof detail, "getifaddrs=%d interfaces=%ld", n, count);
		memset(seen, 0, sizeof seen);
		for (long i = 0; ok && i < count; i++) {
			char name[64], mac[64];
			R it = CFArrayGetValueAtIndex(all, i), hw = SCNetworkInterfaceGetHardwareAddressString(it);
			int k = 0;
			text(SCNetworkInterfaceGetBSDName(it), name, sizeof name);
			while (k < n && strcmp(names[k], name))
				k++;
			text(hw, mac, sizeof mac);
			if (k == n || seen[k]++ || strcmp(mac, macs[k]) || (!macs[k][0] && hw)) {
				snprintf(detail, sizeof detail, "name=%s mac=%s expected=%s", name, mac,
					k < n ? macs[k] : "(no such interface)");
				ok = 0;
			}
		}
		if (all)
			CFRelease(all);
	}
	check("interface-names", ok, detail);
}
/* END_INTERFACES */

static int flags_of(R target, unsigned int *flags)
{
	*flags = 0xdead;
	return target && SCNetworkReachabilityGetFlags(target, flags);
}

static R any_target(void)
{
	static struct sockaddr_in any;
	any.sin_len = sizeof any;
	any.sin_family = AF_INET;
	return SCNetworkReachabilityCreateWithAddress(0, &any);
}

static void reachability(void)
{
	struct ifaddrs *list, *a;
	unsigned int flags, want = 0, f1, f2, f3;
	struct sockaddr_in v4 = { .sin_len = sizeof v4, .sin_family = AF_INET };
	struct sockaddr_in6 v6 = { .sin6_len = sizeof v6, .sin6_family = AF_INET6 };
	char detail[128];
	R t;

	if (!getifaddrs(&list)) {
		for (a = list; a; a = a->ifa_next)
			if (usable(a, AF_INET) || usable(a, AF_INET6))
				want = 2;
		freeifaddrs(list);
	}
	t = any_target();
	int got = flags_of(t, &flags);
	snprintf(detail, sizeof detail, "call=%d flags=%#x expected=%#x", got, flags, want);
	check("reachability-any", got && flags == want, detail);
	if (t)
		CFRelease(t);

	v4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	v6.sin6_addr.s6_addr[15] = 1;
	R r1 = SCNetworkReachabilityCreateWithAddress(0, &v4), r2 = SCNetworkReachabilityCreateWithAddress(0, &v6);
	R r3 = SCNetworkReachabilityCreateWithName(0, "localhost");
	int ok = flags_of(r1, &f1) & flags_of(r2, &f2) & flags_of(r3, &f3);
	snprintf(detail, sizeof detail, "loopback4=%#x loopback6=%#x localhost=%#x", f1, f2, f3);
	check("reachability-loopback", ok && f1 == LOCAL_FLAGS && f2 == LOCAL_FLAGS && f3 == LOCAL_FLAGS, detail);
	CFRelease(r1), CFRelease(r2), CFRelease(r3);
}

/* START_LIFECYCLE: scheduling keeps an object alive, unscheduling and releasing leave nothing */
struct counts { int retained, released; };
static struct counts of_target, of_store;
static int stray;
static unsigned int first_flags;
static const void *context_retain(const void *p) { __sync_add_and_fetch(&((struct counts *)p)->retained, 1); return p; }
static void context_release(const void *p) { __sync_add_and_fetch(&((struct counts *)p)->released, 1); }

static void on_reachability(R target, unsigned int flags, void *info)
{
	if (info != &of_target || flags == first_flags)
		stray++;
}

static R wanted[3];
static void on_store(R store, R keys, void *info)
{
	for (long i = 0; i < CFArrayGetCount(keys); i++) {
		char k[128], w[128];
		int found = 0;
		text(CFArrayGetValueAtIndex(keys, i), k, sizeof k);
		for (int j = 0; j < 3; j++)
			found |= !strcmp(k, text(wanted[j], w, sizeof w));
		stray += !found || info != &of_store;
	}
}

struct removal { R target, loop; int ok; };
static void *unschedule_elsewhere(void *p)
{
	struct removal *r = p;
	r->ok = SCNetworkReachabilityUnscheduleFromRunLoop(r->target, r->loop, kCFRunLoopCommonModes);
	return 0;
}

static void lifecycle(void)
{
	struct context target_context = { 0, &of_target, context_retain, context_release, 0 };
	struct context store_context = { 0, &of_store, context_retain, context_release, 0 };
	R loop = CFRunLoopGetCurrent(), t = any_target(), store, source = 0;
	char detail[200] = "", why[200];
	long rc[5] = { 0 }, store_rc = 0;
	int ok = 1, alive = 0;

#define STEP(cond, what) do { if (ok && !(cond)) ok = 0, snprintf(detail, sizeof detail, "%s", what); } while (0)
	STEP(t && flags_of(t, &first_flags), "no target");
	rc[0] = CFGetRetainCount(t);
	STEP(SCNetworkReachabilitySetCallback(t, on_reachability, &target_context) && of_target.retained == 1,
		"callback not set");
	STEP(SCNetworkReachabilityScheduleWithRunLoop(t, loop, kCFRunLoopDefaultMode), "not scheduled");
	rc[1] = CFGetRetainCount(t);
	CFRetain(t);
	CFRelease(t);
	CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, 0);
	STEP(SCNetworkReachabilityUnscheduleFromRunLoop(t, loop, kCFRunLoopDefaultMode), "not unscheduled");
	rc[2] = CFGetRetainCount(t);
	STEP(SCNetworkReachabilityScheduleWithRunLoop(t, loop, kCFRunLoopCommonModes), "not scheduled again");
	rc[3] = CFGetRetainCount(t);
	struct removal removal = { t, loop, 0 };
	pthread_t thread;
	STEP(!pthread_create(&thread, 0, unschedule_elsewhere, &removal) && !pthread_join(thread, 0) && removal.ok,
		"not unscheduled from another thread");
	rc[4] = CFGetRetainCount(t);
	snprintf(why, sizeof why, "retain counts %ld %ld %ld %ld %ld, expected 1 2 1 2 1", rc[0], rc[1], rc[2], rc[3],
		rc[4]);
	STEP(rc[0] == 1 && rc[1] == 2 && rc[2] == 1 && rc[3] == 2 && rc[4] == 1, why);
	STEP(SCNetworkReachabilityScheduleWithRunLoop(t, loop, kCFRunLoopDefaultMode), "not scheduled a third time");

	wanted[0] = SCDynamicStoreKeyCreateNetworkGlobalEntity(0, kSCDynamicStoreDomainState, kSCEntNetInterface);
	wanted[1] = SCDynamicStoreKeyCreateNetworkGlobalEntity(0, kSCDynamicStoreDomainState, kSCEntNetIPv4);
	wanted[2] = SCDynamicStoreKeyCreateNetworkGlobalEntity(0, kSCDynamicStoreDomainState, kSCEntNetIPv6);
	R keys = CFArrayCreate(0, wanted, 3, kCFTypeArrayCallBacks), name = str("network-state-probe");
	store = SCDynamicStoreCreate(0, name, on_store, &store_context);
	if (store && SCDynamicStoreSetNotificationKeys(store, keys, 0))
		source = SCDynamicStoreCreateRunLoopSource(0, store, 0);
	if (source) {
		store_rc = CFGetRetainCount(store);
		CFRunLoopAddSource(loop, source, kCFRunLoopDefaultMode);
		CFRelease(store); /* as Chrome does: the source keeps it */
	}
	/* one period of the change timer passes with a subscriber of each kind */
	CFRunLoopRunInMode(kCFRunLoopDefaultMode, 6.0, 0);
	if (source) {
		alive = of_store.released < of_store.retained;
		CFRunLoopRemoveSource(loop, source, kCFRunLoopDefaultMode);
		CFRelease(source);
	}
	snprintf(why, sizeof why, "source=%d retain-count=%ld alive=%d context retain=%d release=%d", source != 0,
		store_rc, alive, of_store.retained, of_store.released);
	check("dynamic-store-lifecycle", source && store_rc == 2 && alive && of_store.retained >= 1 &&
		of_store.retained == of_store.released, why);

	STEP(SCNetworkReachabilityUnscheduleFromRunLoop(t, loop, kCFRunLoopDefaultMode), "not unscheduled a third time");
	STEP(CFGetRetainCount(t) == 1, "a reference is left after the last unschedule");
	if (t)
		CFRelease(t);
	STEP(of_target.retained == of_target.released, "a context reference is left");
	STEP(!stray, "a callout reported no change or a key not asked for");
	check("reachability-lifecycle", ok, detail);
	CFRelease(keys), CFRelease(name);
}
/* END_LIFECYCLE */

static void store_values(void)
{
	struct ifaddrs *list, *a;
	char lo[IFNAMSIZ + 1] = "", key[128], detail[256], name[64] = "";
	char loop4[INET_ADDRSTRLEN] = "";
	struct in_addr la = { htonl(INADDR_LOOPBACK) };
	int has4 = 0, primary_ok = 0, lo_ok = 0, link_ok = 0, none_ok;

	inet_ntop(AF_INET, &la, loop4, sizeof loop4);
	if (!getifaddrs(&list)) {
		for (a = list; a; a = a->ifa_next) {
			if (a->ifa_flags & IFF_LOOPBACK)
				strncpy(lo, a->ifa_name, IFNAMSIZ);
			has4 |= usable(a, AF_INET);
		}
		freeifaddrs(list);
	}
	snprintf(key, sizeof key, "State:/Network/Interface/%s/IPv4", lo);
	R k = str(key), v = SCDynamicStoreCopyValue(0, k);
	R all = v ? CFDictionaryGetValue(v, str("Addresses")) : 0;
	for (long i = 0; all && i < CFArrayGetCount(all); i++)
		lo_ok |= is_text(CFArrayGetValueAtIndex(all, i), loop4);
	if (v)
		CFRelease(v);
	CFRelease(k);
	snprintf(key, sizeof key, "State:/Network/Interface/%s/Link", lo);
	v = SCDynamicStoreCopyValue(0, str(key));
	link_ok = v && CFDictionaryGetValue(v, str("Active")) == kCFBooleanTrue;
	if (v)
		CFRelease(v);
	v = SCDynamicStoreCopyValue(0, str("State:/Network/Global/IPv4"));
	if (v)
		text(CFDictionaryGetValue(v, str("PrimaryInterface")), name, sizeof name);
	if (!getifaddrs(&list)) {
		for (a = list; a; a = a->ifa_next)
			primary_ok |= usable(a, AF_INET) && !strcmp(a->ifa_name, name);
		freeifaddrs(list);
	}
	if (!has4)
		primary_ok = !v && SCError() == 1004;
	if (v)
		CFRelease(v);
	none_ok = !SCDynamicStoreCopyValue(0, str("State:/Network/Global/DNS")) && SCError() == 1004;
	snprintf(detail, sizeof detail, "loopback=%s address=%d link=%d primary=%s ok=%d absent-key=%d", lo, lo_ok,
		link_ok, name, primary_ok, none_ok);
	check("dynamic-store-value", lo_ok && link_ok && primary_ok && none_ok, detail);
}

/* START_PROXIES */
static const char *const proxy_names[] = { "http_proxy", "HTTP_PROXY", "https_proxy", "HTTPS_PROXY", "all_proxy",
	"ALL_PROXY", "no_proxy", "NO_PROXY" };

static long number(R d, R key)
{
	R v = d ? CFDictionaryGetValue(d, key) : 0;
	int n = -1;
	if (v)
		CFNumberGetValue(v, 3 /* kCFNumberSInt32Type */, &n);
	return n;
}

static int leaks(R v)
{
	char b[512];
	if (CFGetTypeID(v) == CFStringGetTypeID()) {
		text(v, b, sizeof b);
		return strstr(b, "probe-user") || strstr(b, "probe-secret");
	}
	if (CFGetTypeID(v) == CFArrayGetTypeID())
		for (long i = 0; i < CFArrayGetCount(v); i++)
			if (leaks(CFArrayGetValueAtIndex(v, i)))
				return 1;
	return 0;
}

static void proxies(void)
{
	char detail[256], h[128], s[128], so[128];
	const void *keys[32], *values[32];
	int leaked = 0;

	for (int i = 0; i < 8; i++)
		unsetenv(proxy_names[i]);
	setenv("http_proxy", "http://probe-user:probe-secret@proxy.example:3128", 1);
	setenv("HTTPS_PROXY", "probe-user:probe@probe-secret@secure.example:8443/", 1);
	setenv("all_proxy", "socks5://probe-user:probe/secret@[2001:db8::7]:1081", 1);
	setenv("no_proxy", "localhost, .internal.example,fd00::/8", 1);
	R d = SCDynamicStoreCopyProxies(0);
	R list = d ? CFDictionaryGetValue(d, kSCPropNetProxiesExceptionsList) : 0;
	text(d ? CFDictionaryGetValue(d, kSCPropNetProxiesHTTPProxy) : 0, h, sizeof h);
	text(d ? CFDictionaryGetValue(d, kSCPropNetProxiesHTTPSProxy) : 0, s, sizeof s);
	text(d ? CFDictionaryGetValue(d, kSCPropNetProxiesSOCKSProxy) : 0, so, sizeof so);
	if (d && CFDictionaryGetCount(d) <= 32) {
		CFDictionaryGetKeysAndValues(d, keys, values);
		for (long i = 0; i < CFDictionaryGetCount(d); i++)
			leaked |= leaks(values[i]);
	}
	int ok = number(d, kSCPropNetProxiesHTTPEnable) == 1 && !strcmp(h, "proxy.example") &&
		number(d, kSCPropNetProxiesHTTPPort) == 3128 && number(d, kSCPropNetProxiesHTTPSEnable) == 1 &&
		!strcmp(s, "secure.example") && number(d, kSCPropNetProxiesHTTPSPort) == 8443 &&
		number(d, kSCPropNetProxiesSOCKSEnable) == 1 && !strcmp(so, "2001:db8::7") &&
		number(d, kSCPropNetProxiesSOCKSPort) == 1081 && list && CFArrayGetCount(list) == 3 &&
		is_text(CFArrayGetValueAtIndex(list, 0), "localhost") &&
		is_text(CFArrayGetValueAtIndex(list, 1), ".internal.example") &&
		is_text(CFArrayGetValueAtIndex(list, 2), "fd00::/8") && !leaked;
	/* the values are not printed: a leak would put the password in the log */
	snprintf(detail, sizeof detail, "http=%d https=%d socks=%d exceptions=%ld leaked=%d",
		(int)number(d, kSCPropNetProxiesHTTPEnable), (int)number(d, kSCPropNetProxiesHTTPSEnable),
		(int)number(d, kSCPropNetProxiesSOCKSEnable), list ? CFArrayGetCount(list) : -1, leaked);
	check("proxies-env", ok, detail);
	if (d)
		CFRelease(d);

	for (int i = 0; i < 8; i++)
		unsetenv(proxy_names[i]);
	d = SCDynamicStoreCopyProxies(0);
	ok = number(d, kSCPropNetProxiesHTTPEnable) == 0 && number(d, kSCPropNetProxiesHTTPSEnable) == 0 &&
		!CFDictionaryGetValue(d, kSCPropNetProxiesHTTPProxy) &&
		!CFDictionaryGetValue(d, kSCPropNetProxiesSOCKSEnable) &&
		!CFDictionaryGetValue(d, kSCPropNetProxiesExceptionsList);
	snprintf(detail, sizeof detail, "http=%d https=%d entries=%ld", (int)number(d, kSCPropNetProxiesHTTPEnable),
		(int)number(d, kSCPropNetProxiesHTTPSEnable), d ? CFDictionaryGetCount(d) : -1);
	check("proxies-none", ok, detail);
	if (d)
		CFRelease(d);
}
/* END_PROXIES */

int main(void)
{
	{ extern char __CFInitialized; extern void __CFInitialize(void); if (!__CFInitialized) __CFInitialize(); }
	interfaces();
	reachability();
	lifecycle();
	store_values();
	proxies();
	if (bad)
		printf("PROBE-FAIL network-state-probe: %d check(s) failed\n", bad);
	else
		printf("PROBE-OK network-state-probe\n");
	fflush(stdout);
	return bad != 0;
}
