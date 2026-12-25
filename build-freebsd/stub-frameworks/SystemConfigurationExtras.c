/* SystemConfigurationExtras.dylib: the SystemConfiguration entry points and constants Chrome
 * uses, answered from this host instead of configd. Interfaces, addresses and reachability come
 * from getifaddrs(), proxies from the conventional environment variables. Nothing announces a
 * network change here (no routing socket, no netdev kevent), so the list is read again every few
 * seconds while somebody is subscribed. Chrome binds the dynamic store from IOKitExtras.dylib,
 * which forwards to this image. Nothing here returns NULL where a caller dereferences the result.
 * Freestanding (no SDK headers): CF types are opaque pointers. Built by build-suppl-stubs.sh;
 * checked by sc-stubs-check.sh. */

/* START_SC_SNAPSHOT */
/* The interface list as read once, and what differs between two readings. Plain data, no calls:
 * sc-stubs-check.sh builds this part alone (SC_SNAPSHOT_ONLY) and runs it on given lists. */
#define SC_AF_INET 2
#define SC_AF_LINK 18
#define SC_AF_INET6 30
#define SC_IFF_UP 0x1
#define SC_IFF_LOOPBACK 0x8
#define SC_IFF_RUNNING 0x40
#define SC_REACHABLE 0x2         /* kSCNetworkReachabilityFlagsReachable */
#define SC_LOCAL_ADDRESS 0x10000 /* kSCNetworkReachabilityFlagsIsLocalAddress */

/* one line of the list: the link itself (SC_AF_LINK, addr is the hardware address) or one address */
struct sc_entry {
	char name[16];
	unsigned int flags;        /* of the interface */
	unsigned char family, len; /* len: bytes used in addr */
	unsigned char addr[16];
};
struct sc_snapshot {
	const struct sc_entry *entry;
	int count;
	char primary4[16], primary6[16]; /* the interface of the default route, empty if none */
};

static int sc_same(const void *a, const void *b, int n)
{
	const unsigned char *x = a, *y = b;
	while (n-- > 0)
		if (*x++ != *y++)
			return 0;
	return 1;
}

static int sc_name_is(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

static int sc_active(const struct sc_entry *e)
{
	return (e->flags & (SC_IFF_UP | SC_IFF_RUNNING)) == (SC_IFF_UP | SC_IFF_RUNNING);
}

static int sc_link_local(int family, const unsigned char *a)
{
	if (family == SC_AF_INET)
		return a[0] == 169 && a[1] == 254;
	return family == SC_AF_INET6 && a[0] == 0xfe && (a[1] & 0xc0) == 0x80;
}

static int sc_loopback(int family, const unsigned char *a)
{
	static const unsigned char one[16] = { [15] = 1 }, mapped[12] = { [10] = 0xff, [11] = 0xff };
	if (family == SC_AF_INET)
		return a[0] == 127;
	if (family != SC_AF_INET6)
		return 0;
	return sc_same(a, one, 16) || (sc_same(a, mapped, 12) && a[12] == 127);
}

/* an address through which another host can be reached */
static int sc_usable(const struct sc_entry *e)
{
	return (e->family == SC_AF_INET || e->family == SC_AF_INET6) && sc_active(e) &&
		!(e->flags & SC_IFF_LOOPBACK) && !sc_loopback(e->family, e->addr) &&
		!sc_link_local(e->family, e->addr);
}

/* reachability of one destination; family 0 is a name or the unspecified address: any family will do */
static unsigned int sc_flags(const struct sc_snapshot *s, int family, const unsigned char *addr)
{
	int len = family == SC_AF_INET ? 4 : 16;

	if (sc_loopback(family, addr))
		return SC_REACHABLE | SC_LOCAL_ADDRESS;
	for (int i = 0; family && i < s->count; i++) {
		const struct sc_entry *e = &s->entry[i];
		if (e->family == family && sc_active(e) && sc_same(e->addr, addr, len))
			return SC_REACHABLE | SC_LOCAL_ADDRESS;
	}
	for (int i = 0; i < s->count; i++) {
		const struct sc_entry *e = &s->entry[i];
		if (family && e->family != family)
			continue;
		if (sc_usable(e))
			return SC_REACHABLE;
		/* a link-local destination needs no more than a link-local address */
		if (family && sc_link_local(family, addr) && sc_active(e) && !(e->flags & SC_IFF_LOOPBACK))
			return SC_REACHABLE;
	}
	return 0;
}

/* is there an entry of a, of this interface and family, that b does not have? name 0: any
 * interface; usable: only the addresses the network is reached through */
static int sc_lost(const struct sc_snapshot *a, const struct sc_snapshot *b, const char *name,
	int family, int usable)
{
	for (int i = 0; i < a->count; i++) {
		const struct sc_entry *e = &a->entry[i];
		int found = 0;
		if (e->family != family || (name && !sc_name_is(e->name, name)) || (usable && !sc_usable(e)))
			continue;
		for (int j = 0; j < b->count && !found; j++) {
			const struct sc_entry *f = &b->entry[j];
			found = f->family == family && sc_name_is(e->name, f->name) && e->len == f->len &&
				sc_same(e->addr, f->addr, e->len) &&
				(usable ? sc_usable(f) : sc_active(e) == sc_active(f));
		}
		if (!found)
			return 1;
	}
	return 0;
}

static int sc_differs(const struct sc_snapshot *a, const struct sc_snapshot *b, const char *name,
	int family, int usable)
{
	return sc_lost(a, b, name, family, usable) || sc_lost(b, a, name, family, usable);
}

/* index of the first entry of that interface, -1 if it is not there */
static int sc_find(const struct sc_snapshot *s, const char *name)
{
	for (int i = 0; i < s->count; i++)
		if (sc_name_is(s->entry[i].name, name))
			return i;
	return -1;
}

static void sc_interface_changes(const struct sc_snapshot *a, const struct sc_snapshot *b,
	const char *name, void (*emit)(void *, const char *), void *ctx)
{
	static const struct { int family; const char *entity; } kind[3] = {
		{ SC_AF_LINK, "/Link" }, { SC_AF_INET, "/IPv4" }, { SC_AF_INET6, "/IPv6" } };

	for (int k = 0; k < 3; k++) {
		const char *part[3] = { "State:/Network/Interface/", name, kind[k].entity };
		char key[64];
		int n = 0;
		if (!sc_differs(a, b, name, kind[k].family, 0))
			continue;
		for (int i = 0; i < 3; i++)
			for (const char *p = part[i]; *p && n < 63; p++)
				key[n++] = *p;
		key[n] = 0;
		emit(ctx, key);
	}
}

/* The dynamic store keys whose value differs from a to b, each reported once. */
static void sc_changes(const struct sc_snapshot *a, const struct sc_snapshot *b,
	void (*emit)(void *ctx, const char *key), void *ctx)
{
	int primary4 = !sc_name_is(a->primary4, b->primary4);
	int primary6 = !sc_name_is(a->primary6, b->primary6);
	int list = 0;

	for (int i = 0; i < a->count; i++) {
		const char *name = a->entry[i].name;
		if (sc_find(a, name) != i)
			continue;
		sc_interface_changes(a, b, name, emit, ctx);
		list |= sc_find(b, name) < 0;
	}
	for (int i = 0; i < b->count; i++) {
		const char *name = b->entry[i].name;
		if (sc_find(b, name) != i || sc_find(a, name) >= 0)
			continue;
		sc_interface_changes(a, b, name, emit, ctx);
		list = 1;
	}
	/* Chrome drops its connections on these two: an interface without an address must not raise them */
	if (primary4 || sc_differs(a, b, 0, SC_AF_INET, 1))
		emit(ctx, "State:/Network/Global/IPv4");
	if (primary6 || sc_differs(a, b, 0, SC_AF_INET6, 1))
		emit(ctx, "State:/Network/Global/IPv6");
	if (list)
		emit(ctx, "State:/Network/Interface");
	if (list || primary4 || primary6)
		emit(ctx, "State:/Network/Global/Interface");
}
/* END_SC_SNAPSHOT */

#ifndef SC_SNAPSHOT_ONLY

typedef const void *CFTypeRef, *CFStringRef, *CFDictionaryRef, *CFArrayRef, *CFAllocatorRef;
typedef unsigned char Boolean;
typedef long CFIndex;
typedef unsigned long CFTypeID;
typedef unsigned int CFStringEncoding;
typedef struct { CFIndex location, length; } CFRange;
#define kCFAllocatorDefault ((CFAllocatorRef)0) /* NULL selects the default allocator */
#define SC_UTF8 0x08000100u                     /* kCFStringEncodingUTF8 */
extern const char kCFTypeDictionaryKeyCallBacks[], kCFTypeDictionaryValueCallBacks[], kCFTypeArrayCallBacks[];
extern const CFTypeRef kCFBooleanTrue, kCFBooleanFalse;
extern CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char *, CFStringEncoding);
extern Boolean CFStringGetCString(CFStringRef, char *, CFIndex, CFStringEncoding);
extern CFStringRef CFStringCreateWithFormat(CFAllocatorRef, CFDictionaryRef, CFStringRef, ...);
extern CFDictionaryRef CFDictionaryCreate(CFAllocatorRef, const void **, const void **, CFIndex, const void *, const void *);
extern CFArrayRef CFArrayCreateCopy(CFAllocatorRef, CFArrayRef);
extern void *CFArrayCreateMutable(CFAllocatorRef, CFIndex, const void *);
extern void CFArrayAppendValue(void *, const void *);
extern CFIndex CFArrayGetCount(CFArrayRef);
extern const void *CFArrayGetValueAtIndex(CFArrayRef, CFIndex);
extern Boolean CFArrayContainsValue(CFArrayRef, CFRange, const void *);
extern CFTypeRef CFNumberCreate(CFAllocatorRef, int, const void *);
extern CFTypeRef CFRetain(CFTypeRef);
extern void CFRelease(CFTypeRef);
extern CFTypeID _CFRuntimeRegisterClass(const void *);
extern CFTypeRef _CFRuntimeCreateInstance(CFAllocatorRef, CFTypeID, CFIndex, unsigned char *);

struct sc_source_context { /* CFRunLoopSourceContext, version 0 */
	CFIndex version;
	void *info;
	CFTypeRef (*retain)(CFTypeRef);
	void (*release)(CFTypeRef);
	CFStringRef (*describe)(const void *);
	Boolean (*equal)(const void *, const void *);
	unsigned long (*hash)(const void *);
	void (*schedule)(void *, CFTypeRef, CFStringRef);
	void (*cancel)(void *, CFTypeRef, CFStringRef);
	void (*perform)(void *);
};
extern CFTypeRef CFRunLoopSourceCreate(CFAllocatorRef, CFIndex, struct sc_source_context *);
extern void CFRunLoopSourceSignal(CFTypeRef);
extern void CFRunLoopAddSource(CFTypeRef, CFTypeRef, CFStringRef);
extern void CFRunLoopRemoveSource(CFTypeRef, CFTypeRef, CFStringRef);
extern void CFRunLoopWakeUp(CFTypeRef);

extern const char _dispatch_source_type_timer[];
extern void dispatch_once_f(long *, void *, void (*)(void *));
extern void *dispatch_get_global_queue(long, unsigned long);
extern void *dispatch_source_create(const void *, unsigned long, unsigned long, void *);
extern unsigned long long dispatch_time(unsigned long long, long long);
extern void dispatch_source_set_timer(void *, unsigned long long, unsigned long long, unsigned long long);
extern void dispatch_source_set_event_handler_f(void *, void (*)(void *));
extern void dispatch_resume(void *);
extern void dispatch_source_cancel(void *);
extern void dispatch_release(void *);

extern int pthread_mutex_init(void *, const void *);
extern int pthread_mutex_lock(void *);
extern int pthread_mutex_unlock(void *);
extern int pthread_key_create(unsigned long *, void (*)(void *));
extern void *pthread_getspecific(unsigned long);
extern int pthread_setspecific(unsigned long, const void *);

struct ifaddrs {
	struct ifaddrs *next;
	char *name;
	unsigned int flags;
	unsigned char *addr; /* struct sockaddr: length, family, data */
	void *netmask, *dstaddr, *data;
};
extern int getifaddrs(struct ifaddrs **);
extern void freeifaddrs(struct ifaddrs *);
extern int socket(int, int, int);
extern int connect(int, const void *, unsigned int);
extern int getsockname(int, void *, unsigned int *);
extern int close(int);
extern int inet_pton(int, const char *, void *);
extern const char *inet_ntop(int, const void *, char *, unsigned int);

typedef struct { long long so, eo; } sc_match;
extern int regcomp(void *, const char *, int);
extern int regexec(const void *, const char *, unsigned long, sc_match *, int);
extern void regfree(void *);

extern void *malloc(unsigned long);
extern void *realloc(void *, unsigned long);
extern void free(void *);
extern char *getenv(const char *);
extern int gethostname(char *, unsigned long);
extern int strcmp(const char *, const char *);
extern int strncmp(const char *, const char *, unsigned long);
extern int strcasecmp(const char *, const char *);
extern int strncasecmp(const char *, const char *, unsigned long);
extern unsigned long strlen(const char *);

#define K(sym, str) const CFStringRef sym = __builtin___CFStringMakeConstantString(str)
K(kSCDynamicStoreDomainState, "State:");
K(kSCDynamicStorePropNetPrimaryInterface, "PrimaryInterface");
K(kSCEntNetIPv4, "IPv4");
K(kSCEntNetIPv6, "IPv6");
K(kSCEntNetInterface, "Interface");
K(kSCPropNetProxiesExceptionsList, "ExceptionsList");
K(kSCPropNetProxiesExcludeSimpleHostnames, "ExcludeSimpleHostnames");
K(kSCPropNetProxiesFTPEnable, "FTPEnable");
K(kSCPropNetProxiesFTPPort, "FTPPort");
K(kSCPropNetProxiesFTPProxy, "FTPProxy");
K(kSCPropNetProxiesHTTPEnable, "HTTPEnable");
K(kSCPropNetProxiesHTTPPort, "HTTPPort");
K(kSCPropNetProxiesHTTPProxy, "HTTPProxy");
K(kSCPropNetProxiesHTTPSEnable, "HTTPSEnable");
K(kSCPropNetProxiesHTTPSPort, "HTTPSPort");
K(kSCPropNetProxiesHTTPSProxy, "HTTPSProxy");
K(kSCPropNetProxiesProxyAutoConfigEnable, "ProxyAutoConfigEnable");
K(kSCPropNetProxiesProxyAutoConfigURLString, "ProxyAutoConfigURLString");
K(kSCPropNetProxiesProxyAutoDiscoveryEnable, "ProxyAutoDiscoveryEnable");
K(kSCPropNetProxiesSOCKSEnable, "SOCKSEnable");
K(kSCPropNetProxiesSOCKSPort, "SOCKSPort");
K(kSCPropNetProxiesSOCKSProxy, "SOCKSProxy");

/* START_SC_OBJECTS */
/* CF runtime objects: retained and released like any other, finalized here */
struct sc_class { /* CFRuntimeClass */
	CFIndex version;
	const char *name;
	void (*init)(CFTypeRef);
	CFTypeRef (*copy)(CFAllocatorRef, CFTypeRef);
	void (*finalize)(CFTypeRef);
	Boolean (*equal)(CFTypeRef, CFTypeRef);
	unsigned long (*hash)(CFTypeRef);
	CFStringRef (*describe_format)(CFTypeRef, CFDictionaryRef);
	CFStringRef (*describe)(CFTypeRef);
	void (*reclaim)(CFTypeRef);
	unsigned int (*refcount)(long, CFTypeRef);
	unsigned long alignment;
};
struct sc_base { unsigned long opaque[2]; }; /* CFRuntimeBase */
struct sc_context { /* SCDynamicStoreContext and SCNetworkReachabilityContext */
	CFIndex version;
	void *info;
	const void *(*retain)(const void *);
	void (*release)(const void *);
	CFStringRef (*describe)(const void *);
};
struct sc_interface {
	struct sc_base base;
	CFStringRef name, mac;
};
struct sc_target { /* SCNetworkReachability */
	struct sc_base base;
	int family;
	unsigned char addr[16];
	unsigned int flags; /* as the callout was last told */
	void (*callout)(CFTypeRef, unsigned int, void *);
	struct sc_context context;
	CFTypeRef source; /* owned while scheduled */
};
struct sc_store {
	struct sc_base base;
	void (*callout)(CFTypeRef, CFArrayRef, void *);
	struct sc_context context;
	CFArrayRef keys, patterns;
	void *changed; /* keys not yet delivered */
};
/* what a run loop source stands for. The source owns its port and the port its object. */
struct sc_port {
	struct sc_base base;
	CFTypeRef object; /* a store or a target */
	int is_store;
	CFTypeRef source; /* retained while on a run loop */
	CFTypeRef *loop;  /* the run loops it is on, one for each mode, retained */
	int loops, room;
	struct sc_port *next;
};

static void sc_context_take(struct sc_context *to, const void *from)
{
	*to = (struct sc_context){ 0 };
	if (!from)
		return;
	*to = *(const struct sc_context *)from;
	if (to->retain && to->info)
		to->info = (void *)to->retain(to->info);
}

static void sc_context_drop(const struct sc_context *c)
{
	if (c->release && c->info)
		c->release(c->info);
}

static void sc_interface_gone(CFTypeRef cf)
{
	const struct sc_interface *i = cf;
	if (i->name)
		CFRelease(i->name);
	if (i->mac)
		CFRelease(i->mac);
}

static void sc_target_gone(CFTypeRef cf)
{
	sc_context_drop(&((const struct sc_target *)cf)->context);
}

static void sc_store_gone(CFTypeRef cf)
{
	const struct sc_store *s = cf;
	sc_context_drop(&s->context);
	if (s->keys)
		CFRelease(s->keys);
	if (s->patterns)
		CFRelease(s->patterns);
	if (s->changed)
		CFRelease(s->changed);
}

static void sc_port_gone(CFTypeRef cf)
{
	const struct sc_port *p = cf;
	free(p->loop);
	if (p->object)
		CFRelease(p->object);
}

enum { SC_INTERFACE, SC_TARGET, SC_STORE, SC_PORT, SC_TYPES };
static const struct sc_class sc_classes[SC_TYPES] = {
	[SC_INTERFACE] = { .name = "SCNetworkInterface", .finalize = sc_interface_gone },
	[SC_TARGET] = { .name = "SCNetworkReachability", .finalize = sc_target_gone },
	[SC_STORE] = { .name = "SCDynamicStore", .finalize = sc_store_gone },
	[SC_PORT] = { .name = "SCRunLoopPort", .finalize = sc_port_gone },
};
static CFTypeID sc_type[SC_TYPES];
static long sc_once;
static unsigned long sc_error_key;
static long long sc_mutex[8]; /* pthread_mutex_t */

static void sc_setup(void *unused)
{
	pthread_mutex_init(sc_mutex, 0);
	pthread_key_create(&sc_error_key, 0);
	for (int i = 0; i < SC_TYPES; i++)
		sc_type[i] = _CFRuntimeRegisterClass(&sc_classes[i]);
}

static void sc_ready(void) { dispatch_once_f(&sc_once, 0, sc_setup); }
static void sc_lock(void) { pthread_mutex_lock(sc_mutex); }
static void sc_unlock(void) { pthread_mutex_unlock(sc_mutex); }

/* a zeroed object of one of the types above, size including its base */
static void *sc_new(int kind, unsigned long size)
{
	struct sc_base *o;
	sc_ready();
	o = (void *)_CFRuntimeCreateInstance(0, sc_type[kind], size - sizeof *o, 0);
	if (o)
		__builtin_memset(o + 1, 0, size - sizeof *o);
	return o;
}
/* END_SC_OBJECTS */

enum { SC_OK = 0, SC_FAILED = 1001, SC_INVALID = 1002, SC_NO_KEY = 1004 }; /* kSCStatus* */

static void sc_status(int status)
{
	sc_ready();
	pthread_setspecific(sc_error_key, (void *)(long)status);
}

int SCError(void)
{
	sc_ready();
	return (int)(long)pthread_getspecific(sc_error_key);
}

const char *SCErrorString(int status)
{
	switch (status) {
	case SC_OK: return "Success";
	case SC_INVALID: return "Invalid argument";
	case SC_NO_KEY: return "No such key";
	default: return "SystemConfiguration error";
	}
}

static CFStringRef sc_string(const char *s)
{
	return CFStringCreateWithCString(kCFAllocatorDefault, s, SC_UTF8);
}

static void sc_append(void *array, const char *s)
{
	CFStringRef v = sc_string(s);
	if (!v)
		return;
	CFArrayAppendValue(array, v);
	CFRelease(v);
}

static CFTypeRef sc_number(int v)
{
	return CFNumberCreate(kCFAllocatorDefault, 3 /* kCFNumberSInt32Type */, &v);
}

struct sc_dict { const void *key[12], *value[12]; int n; };

/* takes over the caller's reference to value */
static void sc_put(struct sc_dict *d, CFStringRef key, CFTypeRef value)
{
	if (value && d->n < 12) {
		d->key[d->n] = key;
		d->value[d->n++] = value;
	}
}

static CFDictionaryRef sc_make(struct sc_dict *d)
{
	CFDictionaryRef r = CFDictionaryCreate(kCFAllocatorDefault, d->key, d->value, d->n,
		kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	while (d->n)
		CFRelease(d->value[--d->n]);
	return r;
}

/* START_SC_LIST */
/* the interface of the route to a documentation address (RFC 5737, RFC 3849): connecting a
 * datagram socket only chooses the source address, nothing is sent */
static void sc_primary(const struct sc_snapshot *s, int family, char *out)
{
	unsigned char dst[28] = { 0 }, own[28] = { 0 };
	unsigned int size = family == SC_AF_INET ? 16 : 28, got = sizeof own;
	int at = family == SC_AF_INET ? 4 : 8, len = family == SC_AF_INET ? 4 : 16;
	const struct sc_entry *found = 0;
	int fd;

	dst[0] = size;
	dst[1] = family;
	dst[3] = 9; /* port, network order */
	if (family == SC_AF_INET) {
		dst[4] = 192, dst[6] = 2, dst[7] = 1;
	} else {
		dst[8] = 0x20, dst[9] = 0x01, dst[10] = 0x0d, dst[11] = 0xb8, dst[23] = 1;
	}
	fd = socket(family, 2 /* SOCK_DGRAM */, 0);
	if (fd >= 0) {
		if (!connect(fd, dst, size) && !getsockname(fd, own, &got))
			for (int i = 0; i < s->count && !found; i++)
				if (s->entry[i].family == family && sc_usable(&s->entry[i]) &&
				    sc_same(s->entry[i].addr, own + at, len))
					found = &s->entry[i];
		close(fd);
	}
	for (int i = 0; i < s->count && !found; i++)
		if (s->entry[i].family == family && sc_usable(&s->entry[i]))
			found = &s->entry[i];
	if (found)
		__builtin_memcpy(out, found->name, 16);
}

/* the list as it is now; 0 when it cannot be read, which is not the same as "no network" */
static struct sc_snapshot *sc_take(void)
{
	struct ifaddrs *list, *a;
	struct sc_snapshot *s;
	struct sc_entry *e;
	unsigned long n = 0;

	if (getifaddrs(&list))
		return 0;
	for (a = list; a; a = a->next)
		n++;
	s = malloc(sizeof *s + n * sizeof *e);
	if (s) {
		__builtin_memset(s, 0, sizeof *s + n * sizeof *e);
		e = (struct sc_entry *)(s + 1);
		s->entry = e;
		for (a = list; a; a = a->next, e++, s->count++) {
			const unsigned char *sa = a->addr;
			for (int i = 0; i < 15 && a->name[i]; i++)
				e->name[i] = a->name[i];
			e->flags = a->flags;
			if (!sa)
				continue;
			e->family = sa[1];
			if (sa[1] == SC_AF_INET) {
				e->len = 4;
				__builtin_memcpy(e->addr, sa + 4, 4);
			} else if (sa[1] == SC_AF_INET6) {
				e->len = 16;
				__builtin_memcpy(e->addr, sa + 8, 16);
			} else if (sa[1] == SC_AF_LINK) {
				/* sockaddr_dl: name and address lengths at 5 and 6, name then address from 8 */
				if (8 + sa[5] + sa[6] <= sa[0]) {
					e->len = sa[6] > 16 ? 16 : sa[6];
					__builtin_memcpy(e->addr, sa + 8 + sa[5], e->len);
				}
			}
		}
		sc_primary(s, SC_AF_INET, s->primary4);
		sc_primary(s, SC_AF_INET6, s->primary6);
	}
	freeifaddrs(list);
	return s;
}
/* END_SC_LIST */

/* START_SC_PROXIES */
struct sc_proxy { int ok, socks, port; char host[256]; };

/* "[scheme://][user[:password]@]host[:port][/]". Everything up to the last '@' is dropped before
 * the rest is read, so no part of a credential can end up in the host or the port. */
static void sc_parse_proxy(const char *v, struct sc_proxy *p)
{
	const char *s, *q;
	int port = 80, n = 0, bracket;

	p->ok = p->socks = 0;
	if (!v)
		return;
	for (s = v; *s && !(s[0] == ':' && s[1] == '/' && s[2] == '/'); s++)
		;
	if (*s) {
		p->socks = !strncasecmp(v, "socks", 5);
		if (p->socks)
			port = 1080;
		else if (!strncasecmp(v, "https:", 6))
			port = 443;
		s += 3;
	} else {
		s = v;
	}
	for (q = s; *q; q++)
		if (*q == '@')
			s = q + 1;
	bracket = *s == '[';
	for (s += bracket; *s; s++) {
		char c = *s;
		if (!((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '.' ||
		      c == '-' || c == '_' || (bracket && (c == ':' || c == '%'))))
			break;
		if (n == 255)
			return;
		p->host[n++] = c;
	}
	if (bracket && *s++ != ']')
		return;
	if (*s == ':') {
		for (port = 0, s++; *s >= '0' && *s <= '9' && port <= 65535; s++)
			port = port * 10 + (*s - '0');
	}
	if ((*s && *s != '/') || !n || port < 1 || port > 65535)
		return;
	p->host[n] = 0;
	p->port = port;
	p->ok = 1;
}

static const char *sc_env(const char *lower, const char *upper)
{
	const char *v = getenv(lower);
	if (!v || !*v)
		v = getenv(upper);
	return v && *v ? v : 0;
}

static CFTypeRef sc_exceptions(const char *v)
{
	void *list = 0;
	char item[256];

	while (v && *v) {
		int n = 0;
		for (; *v && *v != ',' && *v != ' '; v++, n++)
			if (n < 255)
				item[n] = *v;
		if (*v)
			v++;
		if (!n || n > 255)
			continue;
		item[n] = 0;
		if (!list)
			list = CFArrayCreateMutable(kCFAllocatorDefault, 0, kCFTypeArrayCallBacks);
		if (list)
			sc_append(list, item);
	}
	return list;
}

/* a proxy named for one protocol wins over all_proxy; SOCKS serves every protocol without one */
CFDictionaryRef SCDynamicStoreCopyProxies(CFTypeRef store)
{
	const char *http_env = sc_env("http_proxy", "HTTP_PROXY");
	const char *https_env = sc_env("https_proxy", "HTTPS_PROXY");
	struct sc_proxy all, http, https;
	const struct sc_proxy *socks;
	struct sc_dict d;
	int on;

	d.n = 0;
	sc_parse_proxy(sc_env("all_proxy", "ALL_PROXY"), &all);
	sc_parse_proxy(http_env, &http);
	if (!http_env)
		http = all;
	sc_parse_proxy(https_env, &https);
	if (!https_env)
		https = all;

	on = http.ok && !http.socks;
	sc_put(&d, kSCPropNetProxiesHTTPEnable, sc_number(on));
	if (on) {
		sc_put(&d, kSCPropNetProxiesHTTPProxy, sc_string(http.host));
		sc_put(&d, kSCPropNetProxiesHTTPPort, sc_number(http.port));
	}
	on = https.ok && !https.socks;
	sc_put(&d, kSCPropNetProxiesHTTPSEnable, sc_number(on));
	if (on) {
		sc_put(&d, kSCPropNetProxiesHTTPSProxy, sc_string(https.host));
		sc_put(&d, kSCPropNetProxiesHTTPSPort, sc_number(https.port));
	}
	socks = all.ok && all.socks ? &all : http.ok && http.socks ? &http : https.ok && https.socks ? &https : 0;
	if (socks) {
		sc_put(&d, kSCPropNetProxiesSOCKSEnable, sc_number(1));
		sc_put(&d, kSCPropNetProxiesSOCKSProxy, sc_string(socks->host));
		sc_put(&d, kSCPropNetProxiesSOCKSPort, sc_number(socks->port));
	}
	sc_put(&d, kSCPropNetProxiesProxyAutoConfigEnable, sc_number(0));
	sc_put(&d, kSCPropNetProxiesProxyAutoDiscoveryEnable, sc_number(0));
	sc_put(&d, kSCPropNetProxiesExceptionsList, sc_exceptions(sc_env("no_proxy", "NO_PROXY")));
	sc_status(SC_OK);
	return sc_make(&d);
}
/* END_SC_PROXIES */

static CFStringRef host_name(void)
{
	char h[256] = "localhost";
	gethostname(h, sizeof h - 1);
	h[sizeof h - 1] = 0;
	return sc_string(h);
}
CFStringRef SCDynamicStoreCopyComputerName(CFTypeRef store, CFStringEncoding *enc)
{
	if (enc) *enc = SC_UTF8;
	return host_name();
}
CFStringRef SCDynamicStoreCopyLocalHostName(CFTypeRef store) { return host_name(); }

CFStringRef SCDynamicStoreKeyCreateNetworkGlobalEntity(CFAllocatorRef a, CFStringRef domain, CFStringRef entity)
{
	return CFStringCreateWithFormat(a, 0, __builtin___CFStringMakeConstantString("%@/Network/Global/%@"), domain, entity);
}
CFStringRef SCDynamicStoreKeyCreateProxies(CFAllocatorRef a)
{
	return SCDynamicStoreKeyCreateNetworkGlobalEntity(a, kSCDynamicStoreDomainState,
		__builtin___CFStringMakeConstantString("Proxies"));
}

/* START_SC_MONITOR */
/* One timer for the process, alive only while some source is on a run loop. It is a dispatch
 * timer because a CFRunLoopTimer belongs to one run loop and the subscribers are on several. The
 * callouts run on the subscribers' own run loops, from their sources. */
#define SC_PERIOD 5000000000ull /* ns */
static struct sc_port *sc_ports;    /* the ports on a run loop */
static void *sc_timer;
static struct sc_snapshot *sc_seen; /* the list the subscribers know */

static int sc_wanted(const struct sc_store *s, CFStringRef key, const char *text)
{
	if (s->keys && CFArrayContainsValue(s->keys, (CFRange){ 0, CFArrayGetCount(s->keys) }, key))
		return 1;
	for (CFIndex i = 0; s->patterns && i < CFArrayGetCount(s->patterns); i++) {
		long re[8]; /* regex_t */
		char pattern[256];
		sc_match m;
		int hit;
		if (!CFStringGetCString(CFArrayGetValueAtIndex(s->patterns, i), pattern, sizeof pattern, SC_UTF8) ||
		    regcomp(re, pattern, 1 /* REG_EXTENDED */))
			continue;
		hit = !regexec(re, text, 1, &m, 0) && !m.so && m.eo == (long long)strlen(text);
		regfree(re);
		if (hit)
			return 1;
	}
	return 0;
}

/* with the lock: keeps a changed key for a store that asked for it */
static void sc_note(void *store, const char *text)
{
	struct sc_store *s = store;
	CFStringRef key = sc_string(text);

	if (!key)
		return;
	if (sc_wanted(s, key, text)) {
		if (!s->changed)
			s->changed = CFArrayCreateMutable(kCFAllocatorDefault, 0, kCFTypeArrayCallBacks);
		if (s->changed && !CFArrayContainsValue(s->changed, (CFRange){ 0, CFArrayGetCount(s->changed) }, key))
			CFArrayAppendValue(s->changed, key);
	}
	CFRelease(key);
}

static void sc_tick(void *unused)
{
	struct sc_snapshot *now = sc_take(), *old;
	struct { CFTypeRef source, loop; } *wake;
	struct sc_port *p;
	int n = 0, room = 0;

	if (!now)
		return; /* nothing is known to have changed */
	sc_lock();
	if (!sc_timer) {
		sc_unlock();
		free(now);
		return;
	}
	old = sc_seen;
	sc_seen = now;
	for (p = sc_ports; p; p = p->next)
		room += p->loops;
	wake = malloc(room * sizeof *wake);
	for (p = sc_ports; p && wake; p = p->next) {
		int changed;
		if (p->is_store) {
			struct sc_store *s = (void *)p->object;
			if (old)
				sc_changes(old, now, sc_note, s);
			changed = s->changed != 0;
		} else {
			struct sc_target *t = (void *)p->object;
			unsigned int flags = sc_flags(now, t->family, t->addr);
			changed = flags != t->flags;
			t->flags = flags;
		}
		for (int i = 0; changed && i < p->loops; i++, n++) {
			wake[n].source = CFRetain(p->source);
			wake[n].loop = CFRetain(p->loop[i]);
		}
	}
	sc_unlock();
	for (int i = 0; i < n; i++) {
		CFRunLoopSourceSignal(wake[i].source);
		CFRunLoopWakeUp(wake[i].loop);
		CFRelease(wake[i].source);
		CFRelease(wake[i].loop);
	}
	free(wake);
	free(old);
}

static void sc_timer_start(void) /* with the lock */
{
	if (sc_timer)
		return;
	sc_timer = dispatch_source_create(_dispatch_source_type_timer, 0, 0, dispatch_get_global_queue(0, 0));
	if (!sc_timer)
		return;
	sc_seen = sc_take();
	dispatch_source_set_event_handler_f(sc_timer, sc_tick);
	dispatch_source_set_timer(sc_timer, dispatch_time(0 /* now */, SC_PERIOD), SC_PERIOD, SC_PERIOD / 5);
	dispatch_resume(sc_timer);
}

static void sc_timer_stop(void) /* with the lock */
{
	if (!sc_timer)
		return;
	dispatch_source_cancel(sc_timer);
	dispatch_release(sc_timer);
	sc_timer = 0;
	free(sc_seen);
	sc_seen = 0;
}

/* CF calls this and sc_cancelled once for each mode of each run loop, outside its own locks */
static void sc_scheduled(void *info, CFTypeRef loop, CFStringRef mode)
{
	struct sc_port *p = info;

	sc_lock();
	if (p->loops == p->room) {
		CFTypeRef *grown = realloc(p->loop, (p->room + 4) * sizeof *grown);
		if (!grown) {
			sc_unlock();
			return;
		}
		p->loop = grown;
		p->room += 4;
	}
	p->loop[p->loops++] = CFRetain(loop);
	if (p->loops == 1) {
		CFRetain(p->source);
		p->next = sc_ports;
		sc_ports = p;
		sc_timer_start();
	}
	sc_unlock();
}

static void sc_cancelled(void *info, CFTypeRef loop, CFStringRef mode)
{
	struct sc_port *p = info, **link;
	CFTypeRef gone = 0, held = 0, own = 0;
	int i;

	sc_lock();
	for (i = 0; i < p->loops && p->loop[i] != loop; i++)
		;
	if (i < p->loops) {
		gone = p->loop[i];
		p->loop[i] = p->loop[--p->loops];
		if (!p->loops) {
			for (link = &sc_ports; *link && *link != p; link = &(*link)->next)
				;
			if (*link)
				*link = p->next;
			held = p->source;
			if (!p->is_store) {
				struct sc_target *t = (void *)p->object;
				if (t->source == p->source) {
					own = t->source;
					t->source = 0;
				}
			}
			if (!sc_ports)
				sc_timer_stop();
		}
	}
	sc_unlock();
	if (gone)
		CFRelease(gone);
	if (own)
		CFRelease(own);
	if (held)
		CFRelease(held); /* may free the source, the port and its object */
}

/* the client's info is retained around a callout, which another thread may be replacing */
static void sc_store_perform(void *info)
{
	struct sc_store *s = (void *)((struct sc_port *)info)->object;
	void (*callout)(CFTypeRef, CFArrayRef, void *);
	struct sc_context c;
	void *changed;

	sc_lock();
	callout = s->callout;
	changed = s->changed;
	s->changed = 0;
	sc_context_take(&c, &s->context);
	sc_unlock();
	if (callout && changed)
		callout(s, changed, c.info);
	if (changed)
		CFRelease(changed);
	sc_context_drop(&c);
}

static void sc_target_perform(void *info)
{
	struct sc_target *t = (void *)((struct sc_port *)info)->object;
	void (*callout)(CFTypeRef, unsigned int, void *);
	struct sc_context c;
	unsigned int flags;

	sc_lock();
	callout = t->callout;
	flags = t->flags;
	sc_context_take(&c, &t->context);
	sc_unlock();
	if (callout)
		callout(t, flags, c.info);
	sc_context_drop(&c);
}

static CFTypeRef sc_source_new(CFTypeRef object, int is_store, CFIndex order)
{
	struct sc_port *p = sc_new(SC_PORT, sizeof *p);
	struct sc_source_context c = { .info = p, .retain = CFRetain, .release = CFRelease,
		.schedule = sc_scheduled, .cancel = sc_cancelled,
		.perform = is_store ? sc_store_perform : sc_target_perform };
	CFTypeRef source;

	if (!p)
		return 0;
	p->object = CFRetain(object);
	p->is_store = is_store;
	source = CFRunLoopSourceCreate(kCFAllocatorDefault, order, &c);
	p->source = source;
	CFRelease(p); /* the source keeps it */
	return source;
}
/* END_SC_MONITOR */

/* START_SC_REACHABILITY */
static CFTypeRef sc_target_new(int family, const unsigned char *addr)
{
	static const unsigned char any[16];
	struct sc_target *t = sc_new(SC_TARGET, sizeof *t);
	int len = family == SC_AF_INET ? 4 : 16;

	if (t && family && !sc_same(addr, any, len)) {
		t->family = family;
		__builtin_memcpy(t->addr, addr, len);
	}
	return t;
}

static CFTypeRef sc_target_address(const unsigned char *sa) /* struct sockaddr */
{
	if (sa && sa[1] == SC_AF_INET)
		return sc_target_new(SC_AF_INET, sa + 4);
	if (sa && sa[1] == SC_AF_INET6)
		return sc_target_new(SC_AF_INET6, sa + 8);
	return sc_target_new(0, 0);
}

CFTypeRef SCNetworkReachabilityCreateWithAddress(CFAllocatorRef a, const void *addr) { return sc_target_address(addr); }
CFTypeRef SCNetworkReachabilityCreateWithAddressPair(CFAllocatorRef a, const void *local, const void *remote)
{
	return sc_target_address(remote ? remote : local);
}

/* a name is not resolved: only an address literal and localhost say more than "some network" */
CFTypeRef SCNetworkReachabilityCreateWithName(CFAllocatorRef a, const char *name)
{
	static const unsigned char local[4] = { 127, 0, 0, 1 };
	unsigned char b[16];

	if (name && inet_pton(SC_AF_INET, name, b) == 1)
		return sc_target_new(SC_AF_INET, b);
	if (name && inet_pton(SC_AF_INET6, name, b) == 1)
		return sc_target_new(SC_AF_INET6, b);
	if (name && !strcasecmp(name, "localhost"))
		return sc_target_new(SC_AF_INET, local);
	return sc_target_new(0, 0);
}

static int sc_flags_now(const struct sc_target *t, unsigned int *flags)
{
	struct sc_snapshot *s = sc_take();
	if (!s)
		return 0;
	*flags = sc_flags(s, t->family, t->addr);
	free(s);
	return 1;
}

/* false when the state cannot be read: a caller then does not know, which is not "offline" */
Boolean SCNetworkReachabilityGetFlags(CFTypeRef target, unsigned int *flags)
{
	if (!target || !flags) {
		sc_status(SC_INVALID);
		return 0;
	}
	if (!sc_flags_now(target, flags)) {
		sc_status(SC_FAILED);
		return 0;
	}
	sc_status(SC_OK);
	return 1;
}

Boolean SCNetworkReachabilitySetCallback(CFTypeRef target, void (*callout)(CFTypeRef, unsigned int, void *),
	const void *context)
{
	struct sc_target *t = (void *)target;
	struct sc_context fresh, old;

	if (!t) {
		sc_status(SC_INVALID);
		return 0;
	}
	sc_context_take(&fresh, callout ? context : 0);
	sc_lock();
	old = t->context;
	t->context = fresh;
	t->callout = callout;
	sc_unlock();
	sc_context_drop(&old);
	return 1;
}

/* a scheduled target keeps itself alive until it is off every run loop */
Boolean SCNetworkReachabilityScheduleWithRunLoop(CFTypeRef target, CFTypeRef loop, CFStringRef mode)
{
	struct sc_target *t = (void *)target;
	CFTypeRef source, spare = 0;
	unsigned int flags = 0;

	if (!t || !loop || !mode) {
		sc_status(SC_INVALID);
		return 0;
	}
	sc_lock();
	source = t->source ? CFRetain(t->source) : 0;
	sc_unlock();
	if (!source) {
		sc_flags_now(t, &flags);
		source = sc_source_new(t, 0, 0);
		if (!source) {
			sc_status(SC_FAILED);
			return 0;
		}
		sc_lock();
		if (!t->source) {
			t->flags = flags;
			t->source = CFRetain(source);
		} else {
			spare = source;
			source = CFRetain(t->source);
		}
		sc_unlock();
		if (spare)
			CFRelease(spare);
	}
	CFRunLoopAddSource(loop, source, mode);
	CFRelease(source);
	return 1;
}

Boolean SCNetworkReachabilityUnscheduleFromRunLoop(CFTypeRef target, CFTypeRef loop, CFStringRef mode)
{
	struct sc_target *t = (void *)target;
	CFTypeRef source;

	if (!t || !loop || !mode) {
		sc_status(SC_INVALID);
		return 0;
	}
	sc_lock();
	source = t->source ? CFRetain(t->source) : 0;
	sc_unlock();
	if (!source)
		return 0;
	CFRunLoopRemoveSource(loop, source, mode);
	CFRelease(source);
	return 1;
}
/* END_SC_REACHABILITY */

/* START_SC_INTERFACES */
static CFStringRef sc_mac(const struct sc_snapshot *s, const char *name)
{
	for (int i = 0; i < s->count; i++) {
		const struct sc_entry *e = &s->entry[i];
		char text[48];
		int n = 0;
		if (e->family != SC_AF_LINK || !e->len || !sc_name_is(e->name, name))
			continue;
		for (int k = 0; k < e->len; k++) {
			if (k)
				text[n++] = ':';
			text[n++] = "0123456789abcdef"[e->addr[k] >> 4];
			text[n++] = "0123456789abcdef"[e->addr[k] & 15];
		}
		text[n] = 0;
		return sc_string(text);
	}
	return 0;
}

CFArrayRef SCNetworkInterfaceCopyAll(void)
{
	void *all = CFArrayCreateMutable(kCFAllocatorDefault, 0, kCFTypeArrayCallBacks);
	struct sc_snapshot *s = sc_take();

	for (int i = 0; all && s && i < s->count; i++) {
		struct sc_interface *f;
		if (sc_find(s, s->entry[i].name) != i)
			continue;
		f = sc_new(SC_INTERFACE, sizeof *f);
		if (!f)
			break;
		f->name = sc_string(s->entry[i].name);
		f->mac = sc_mac(s, s->entry[i].name);
		CFArrayAppendValue(all, f);
		CFRelease(f);
	}
	sc_status(s ? SC_OK : SC_FAILED);
	free(s);
	return all;
}

CFStringRef SCNetworkInterfaceGetBSDName(CFTypeRef i) { return i ? ((const struct sc_interface *)i)->name : 0; }
CFStringRef SCNetworkInterfaceGetHardwareAddressString(CFTypeRef i) { return i ? ((const struct sc_interface *)i)->mac : 0; }
/* END_SC_INTERFACES */

/* START_SC_STORE */
/* The caller's context is read only with a callout: nothing would ever use it without one. */
CFTypeRef SCDynamicStoreCreate(CFAllocatorRef a, CFStringRef name, void (*callout)(CFTypeRef, CFArrayRef, void *),
	const void *context)
{
	struct sc_store *s = sc_new(SC_STORE, sizeof *s);

	if (!s) {
		sc_status(SC_FAILED);
		return 0;
	}
	s->callout = callout;
	sc_context_take(&s->context, callout ? context : 0);
	sc_status(SC_OK);
	return s;
}

Boolean SCDynamicStoreSetNotificationKeys(CFTypeRef store, CFArrayRef keys, CFArrayRef patterns)
{
	struct sc_store *s = (void *)store;
	CFArrayRef old_keys, old_patterns;

	if (!s) {
		sc_status(SC_INVALID);
		return 0;
	}
	keys = keys ? CFArrayCreateCopy(kCFAllocatorDefault, keys) : 0;
	patterns = patterns ? CFArrayCreateCopy(kCFAllocatorDefault, patterns) : 0;
	sc_lock();
	old_keys = s->keys;
	old_patterns = s->patterns;
	s->keys = keys;
	s->patterns = patterns;
	sc_unlock();
	if (old_keys)
		CFRelease(old_keys);
	if (old_patterns)
		CFRelease(old_patterns);
	sc_status(SC_OK);
	return 1;
}

/* the source keeps the store: a caller may release the store at once */
CFTypeRef SCDynamicStoreCreateRunLoopSource(CFAllocatorRef a, CFTypeRef store, CFIndex order)
{
	CFTypeRef source = store ? sc_source_new(store, 1, order) : 0;
	sc_status(source ? SC_OK : store ? SC_FAILED : SC_INVALID);
	return source;
}

static void sc_addresses(const struct sc_snapshot *s, const char *name, int family, struct sc_dict *d)
{
	void *all = 0;

	for (int i = 0; i < s->count; i++) {
		const struct sc_entry *e = &s->entry[i];
		char text[64];
		if (e->family != family || !sc_name_is(e->name, name) || !inet_ntop(family, e->addr, text, sizeof text))
			continue;
		if (!all)
			all = CFArrayCreateMutable(kCFAllocatorDefault, 0, kCFTypeArrayCallBacks);
		if (all)
			sc_append(all, text);
	}
	sc_put(d, __builtin___CFStringMakeConstantString("Addresses"), all);
}

/* the value of a State:/Network key, 0 for a key that is not there */
static CFDictionaryRef sc_value(const struct sc_snapshot *s, const char *key)
{
	struct sc_dict d;

	d.n = 0;
	if (!strcmp(key, "State:/Network/Global/IPv4") && s->primary4[0]) {
		sc_put(&d, kSCDynamicStorePropNetPrimaryInterface, sc_string(s->primary4));
	} else if (!strcmp(key, "State:/Network/Global/IPv6") && s->primary6[0]) {
		sc_put(&d, kSCDynamicStorePropNetPrimaryInterface, sc_string(s->primary6));
	} else if (!strcmp(key, "State:/Network/Interface")) {
		void *all = CFArrayCreateMutable(kCFAllocatorDefault, 0, kCFTypeArrayCallBacks);
		for (int i = 0; all && i < s->count; i++)
			if (sc_find(s, s->entry[i].name) == i)
				sc_append(all, s->entry[i].name);
		sc_put(&d, __builtin___CFStringMakeConstantString("Interfaces"), all);
	} else if (!strncmp(key, "State:/Network/Interface/", 25)) {
		char name[16];
		int n = 0;
		for (key += 25; *key && *key != '/' && n < 15; key++)
			name[n++] = *key;
		name[n] = 0;
		if (!strcmp(key, "/IPv4")) {
			sc_addresses(s, name, SC_AF_INET, &d);
		} else if (!strcmp(key, "/IPv6")) {
			sc_addresses(s, name, SC_AF_INET6, &d);
		} else if (!strcmp(key, "/Link")) {
			int i = sc_find(s, name);
			if (i >= 0)
				sc_put(&d, __builtin___CFStringMakeConstantString("Active"),
					CFRetain(sc_active(&s->entry[i]) ? kCFBooleanTrue : kCFBooleanFalse));
		}
	}
	return d.n ? sc_make(&d) : 0;
}

CFDictionaryRef SCDynamicStoreCopyValue(CFTypeRef store, CFStringRef key)
{
	struct sc_snapshot *s;
	CFDictionaryRef value;
	char text[128];

	if (!key || !CFStringGetCString(key, text, sizeof text, SC_UTF8)) {
		sc_status(SC_INVALID);
		return 0;
	}
	s = sc_take();
	if (!s) {
		sc_status(SC_FAILED);
		return 0;
	}
	value = sc_value(s, text);
	free(s);
	sc_status(value ? SC_OK : SC_NO_KEY);
	return value;
}
/* END_SC_STORE */

#endif /* SC_SNAPSHOT_ONLY */
