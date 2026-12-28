/*
 * START_KEYCHAIN_ITEM_PROBE
 * MODULE: tests/src/keychain-item-probe.c
 * PURPOSE: generic/internet-password SecItem* store keeps bytes across
 *   add/find/update/delete and across a separate process, rejects
 *   duplicates/missing/corrupt store, persists every attribute, honours
 *   boolean return flags, and the store file is mode 0600.
 * HOST: launch-dynamic <probe>  (no compositor; guest-probe.sh runs it)
 * PASS: prints PROBE-OK keychain-item-probe
 * FAIL: prints PROBE-FAIL or PROBE-BAD and exits nonzero
 * END_KEYCHAIN_ITEM_PROBE
 *
 * Only libSystem is linked; Security and CoreFoundation are resolved at run time.
 * The probe uses its own HOME under /tmp so it never touches a real keychain.
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef void *CFTypeRef;
typedef void *CFStringRef;
typedef void *CFDataRef;
typedef void *CFDictionaryRef;
typedef void *CFMutableDictionaryRef;
typedef void *CFAllocatorRef;
typedef void *CFPropertyListRef;
typedef void *CFErrorRef;
typedef unsigned long CFIndex;
typedef unsigned long CFOptionFlags;
typedef unsigned long CFPropertyListFormat;
typedef unsigned char Boolean;
typedef unsigned char UInt8;
typedef int OSStatus;

#define CFSTR_ENCODING 0x08000100

static CFStringRef (*pCFStringCreateWithCString)(CFAllocatorRef, const char *, unsigned);
static void (*pCFRelease)(CFTypeRef);
static CFDataRef (*pCFDataCreate)(CFAllocatorRef, const UInt8 *, CFIndex);
static const UInt8 *(*pCFDataGetBytePtr)(CFDataRef);
static CFIndex (*pCFDataGetLength)(CFDataRef);
static CFMutableDictionaryRef (*pCFDictionaryCreateMutable)(CFAllocatorRef, CFIndex, const void *, const void *);
static void (*pCFDictionarySetValue)(CFMutableDictionaryRef, const void *, const void *);
static CFTypeRef (*pCFDictionaryGetValue)(CFDictionaryRef, const void *);
static Boolean (*pCFEqual)(CFTypeRef, CFTypeRef);
static CFDataRef (*pCFPropertyListCreateData)(CFAllocatorRef, CFPropertyListRef, CFPropertyListFormat, CFOptionFlags, CFErrorRef *);
static OSStatus (*pSecItemAdd)(CFDictionaryRef, CFTypeRef *);
static OSStatus (*pSecItemCopyMatching)(CFDictionaryRef, CFTypeRef *);
static OSStatus (*pSecItemUpdate)(CFDictionaryRef, CFDictionaryRef);
static OSStatus (*pSecItemDelete)(CFDictionaryRef);

static CFStringRef kSecClass;
static CFStringRef kSecClassGenericPassword;
static CFStringRef kSecClassInternetPassword;
static CFStringRef kSecAttrService;
static CFStringRef kSecAttrAccount;
static CFStringRef kSecAttrServer;
static CFStringRef kSecAttrLabel;
static CFStringRef kSecMatchLimit;
static CFStringRef kSecMatchLimitOne;
static CFStringRef kSecReturnData;
static CFStringRef kSecReturnAttributes;
static CFStringRef kSecValueData;
static CFStringRef kSecAttrSynchronizable;
static CFStringRef kSecReturnRef;
static CFStringRef kSecUseDataProtectionKeychain;
static CFStringRef kSecReturnPersistentRef;
static CFStringRef kSecAttrSynchronizableAny;
static CFStringRef kSecValueRef;
static CFTypeRef kCFBooleanTrue;
static CFTypeRef kCFBooleanFalse;
static const void *kCFTypeDictionaryKeyCallBacks;
static const void *kCFTypeDictionaryValueCallBacks;

static int g_fail;
static char g_home[256];
static char g_store[320];
static char g_tmp[320];

#define CHECK(name, cond) do { \
	if (cond) { printf("ok  " name "\n"); } \
	else { printf("BAD " name "\n"); g_fail++; } \
} while (0)

static void *sym(void *h, const char *n)
{
	void *p = dlsym(h, n);
	if (!p) {
		printf("PROBE-BAD keychain-item-probe: missing symbol %s\n", n);
		exit(2);
	}
	return p;
}

static CFStringRef cfs(const char *s)
{
	return pCFStringCreateWithCString(NULL, s, CFSTR_ENCODING);
}

/* A constant the guest does not have fails one case; its name stands for it, so that the other cases still run. */
static CFStringRef constant(void *sec, const char *name)
{
	CFStringRef *p = (CFStringRef *)dlsym(sec, name);
	if (p && *p)
		return *p;
	printf("BAD constant-%s\n", name);
	g_fail++;
	return cfs(name);
}

static CFDataRef cfd(const char *s)
{
	return pCFDataCreate(NULL, (const UInt8 *)s, (CFIndex)strlen(s));
}

static int data_eq(CFTypeRef v, const char *want)
{
	CFDataRef d = (CFDataRef)v;
	size_t n = strlen(want);
	if (!d)
		return 0;
	if ((size_t)pCFDataGetLength(d) != n)
		return 0;
	return memcmp(pCFDataGetBytePtr(d), want, n) == 0;
}

static CFMutableDictionaryRef base_query(void)
{
	CFMutableDictionaryRef d = pCFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	pCFDictionarySetValue(d, kSecClass, kSecClassGenericPassword);
	pCFDictionarySetValue(d, kSecAttrService, cfs("kc-probe-service"));
	pCFDictionarySetValue(d, kSecAttrAccount, cfs("kc-probe-account"));
	return d;
}

static CFMutableDictionaryRef inet_base(const char *acct, const char *server)
{
	CFMutableDictionaryRef d = pCFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	pCFDictionarySetValue(d, kSecClass, kSecClassInternetPassword);
	pCFDictionarySetValue(d, kSecAttrAccount, cfs(acct));
	if (server)
		pCFDictionarySetValue(d, kSecAttrServer, cfs(server));
	return d;
}

static void wipe_store(void)
{
	unlink(g_store);
	unlink(g_tmp);
}

static void *load_cf(void)
{
	void *h = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW);
	if (!h)
		h = dlopen("/usr/lib/libCoreFoundation.dylib", RTLD_NOW);
	return h;
}

static void *load_sec(void)
{
	void *h = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_NOW);
	if (!h)
		h = dlopen("/usr/lib/libSecurity.dylib", RTLD_NOW);
	return h;
}

static int run_child_reader(const char *self)
{
	char *argv[3];
	pid_t pid = 0;
	int status = 0;
	int rc;
	argv[0] = (char *)self;
	argv[1] = "--child-read";
	argv[2] = NULL;
	rc = posix_spawn(&pid, self, NULL, NULL, argv, environ);
	if (rc != 0) {
		printf("BAD spawn rc=%d\n", rc);
		return -1;
	}
	if (waitpid(pid, &status, 0) < 0) {
		printf("BAD waitpid\n");
		return -1;
	}
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	printf("BAD child signal status=%d\n", status);
	return -1;
}

static void do_child_read(const char *home)
{
	void *cf;
	void *sec;
	OSStatus st;
	CFMutableDictionaryRef q;
	CFTypeRef out = NULL;
	int data_ok = 0;
	int label_ok = 0;
	(void)home;
	cf = load_cf();
	sec = load_sec();
	if (!cf || !sec) {
		printf("PROBE-BAD keychain-item-probe: child dlopen\n");
		exit(2);
	}
	pCFStringCreateWithCString = (CFStringRef (*)(CFAllocatorRef, const char *, unsigned))sym(cf, "CFStringCreateWithCString");
	pCFRelease = (void (*)(CFTypeRef))sym(cf, "CFRelease");
	pCFDataCreate = (CFDataRef (*)(CFAllocatorRef, const UInt8 *, CFIndex))sym(cf, "CFDataCreate");
	pCFDataGetBytePtr = (const UInt8 *(*)(CFDataRef))sym(cf, "CFDataGetBytePtr");
	pCFDataGetLength = (CFIndex (*)(CFDataRef))sym(cf, "CFDataGetLength");
	pCFDictionaryCreateMutable = (CFMutableDictionaryRef (*)(CFAllocatorRef, CFIndex, const void *, const void *))sym(cf, "CFDictionaryCreateMutable");
	pCFDictionarySetValue = (void (*)(CFMutableDictionaryRef, const void *, const void *))sym(cf, "CFDictionarySetValue");
	pCFDictionaryGetValue = (CFTypeRef (*)(CFDictionaryRef, const void *))sym(cf, "CFDictionaryGetValue");
	pCFEqual = (Boolean (*)(CFTypeRef, CFTypeRef))sym(cf, "CFEqual");
	kCFTypeDictionaryKeyCallBacks = sym(cf, "kCFTypeDictionaryKeyCallBacks");
	kCFTypeDictionaryValueCallBacks = sym(cf, "kCFTypeDictionaryValueCallBacks");
	kCFBooleanTrue = *(CFTypeRef *)sym(cf, "kCFBooleanTrue");
	kSecClass = constant(sec, "kSecClass");
	kSecClassGenericPassword = constant(sec, "kSecClassGenericPassword");
	kSecAttrService = constant(sec, "kSecAttrService");
	kSecAttrAccount = constant(sec, "kSecAttrAccount");
	kSecAttrLabel = constant(sec, "kSecAttrLabel");
	kSecReturnData = constant(sec, "kSecReturnData");
	kSecReturnAttributes = constant(sec, "kSecReturnAttributes");
	kSecValueData = constant(sec, "kSecValueData");
	kSecMatchLimit = constant(sec, "kSecMatchLimit");
	kSecMatchLimitOne = constant(sec, "kSecMatchLimitOne");
	pSecItemCopyMatching = (OSStatus (*)(CFDictionaryRef, CFTypeRef *))sym(sec, "SecItemCopyMatching");

	/* data query: the persisted secret bytes */
	q = base_query();
	pCFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
	pCFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
	st = pSecItemCopyMatching(q, &out);
	if (st == 0 && out && data_eq(out, "secret-2"))
		data_ok = 1;

	/* attributes-only query: the label persisted and is readable by this
	 * other process, and v_Data is not returned without kSecReturnData. */
	if (data_ok) {
		CFTypeRef out2 = NULL;
		CFMutableDictionaryRef q2 = base_query();
		pCFDictionarySetValue(q2, kSecReturnAttributes, kCFBooleanTrue);
		pCFDictionarySetValue(q2, kSecMatchLimit, kSecMatchLimitOne);
		st = pSecItemCopyMatching(q2, &out2);
		if (st == 0 && out2) {
			CFTypeRef lbl = pCFDictionaryGetValue((CFDictionaryRef)out2, kSecAttrLabel);
			CFTypeRef vd = pCFDictionaryGetValue((CFDictionaryRef)out2, kSecValueData);
			CFStringRef want = cfs("probe-label");
			if (lbl && vd == NULL && pCFEqual(lbl, want))
				label_ok = 1;
		}
	}

	if (data_ok && label_ok) {
		printf("CHILD-OK\n");
		exit(0);
	}
	printf("CHILD-BAD data=%d label=%d st=%d out=%p\n", data_ok, label_ok, (int)st, out);
	exit(1);
}

static void resolve_parent(void *cf, void *sec)
{
	pCFStringCreateWithCString = (CFStringRef (*)(CFAllocatorRef, const char *, unsigned))sym(cf, "CFStringCreateWithCString");
	pCFRelease = (void (*)(CFTypeRef))sym(cf, "CFRelease");
	pCFDataCreate = (CFDataRef (*)(CFAllocatorRef, const UInt8 *, CFIndex))sym(cf, "CFDataCreate");
	pCFDataGetBytePtr = (const UInt8 *(*)(CFDataRef))sym(cf, "CFDataGetBytePtr");
	pCFDataGetLength = (CFIndex (*)(CFDataRef))sym(cf, "CFDataGetLength");
	pCFDictionaryCreateMutable = (CFMutableDictionaryRef (*)(CFAllocatorRef, CFIndex, const void *, const void *))sym(cf, "CFDictionaryCreateMutable");
	pCFDictionarySetValue = (void (*)(CFMutableDictionaryRef, const void *, const void *))sym(cf, "CFDictionarySetValue");
	pCFDictionaryGetValue = (CFTypeRef (*)(CFDictionaryRef, const void *))sym(cf, "CFDictionaryGetValue");
	pCFEqual = (Boolean (*)(CFTypeRef, CFTypeRef))sym(cf, "CFEqual");
	pCFPropertyListCreateData = (CFDataRef (*)(CFAllocatorRef, CFPropertyListRef, CFPropertyListFormat, CFOptionFlags, CFErrorRef *))sym(cf, "CFPropertyListCreateData");
	kCFTypeDictionaryKeyCallBacks = sym(cf, "kCFTypeDictionaryKeyCallBacks");
	kCFTypeDictionaryValueCallBacks = sym(cf, "kCFTypeDictionaryValueCallBacks");
	kCFBooleanTrue = *(CFTypeRef *)sym(cf, "kCFBooleanTrue");
	kCFBooleanFalse = *(CFTypeRef *)sym(cf, "kCFBooleanFalse");

	kSecClass = constant(sec, "kSecClass");
	kSecClassGenericPassword = constant(sec, "kSecClassGenericPassword");
	kSecClassInternetPassword = constant(sec, "kSecClassInternetPassword");
	kSecAttrService = constant(sec, "kSecAttrService");
	kSecAttrAccount = constant(sec, "kSecAttrAccount");
	kSecAttrServer = constant(sec, "kSecAttrServer");
	kSecAttrLabel = constant(sec, "kSecAttrLabel");
	kSecReturnData = constant(sec, "kSecReturnData");
	kSecReturnAttributes = constant(sec, "kSecReturnAttributes");
	kSecValueData = constant(sec, "kSecValueData");
	kSecMatchLimit = constant(sec, "kSecMatchLimit");
	kSecMatchLimitOne = constant(sec, "kSecMatchLimitOne");
	kSecValueRef = constant(sec, "kSecValueRef");
	kSecUseDataProtectionKeychain = constant(sec, "kSecUseDataProtectionKeychain");
	kSecAttrSynchronizableAny = constant(sec, "kSecAttrSynchronizableAny");
	kSecAttrSynchronizable = constant(sec, "kSecAttrSynchronizable");
	kSecReturnPersistentRef = constant(sec, "kSecReturnPersistentRef");
	kSecReturnRef = constant(sec, "kSecReturnRef");

	pSecItemAdd = (OSStatus (*)(CFDictionaryRef, CFTypeRef *))sym(sec, "SecItemAdd");
	pSecItemCopyMatching = (OSStatus (*)(CFDictionaryRef, CFTypeRef *))sym(sec, "SecItemCopyMatching");
	pSecItemUpdate = (OSStatus (*)(CFDictionaryRef, CFDictionaryRef))sym(sec, "SecItemUpdate");
	pSecItemDelete = (OSStatus (*)(CFDictionaryRef))sym(sec, "SecItemDelete");
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	void *cf;
	void *sec;
	OSStatus st;
	CFTypeRef out;
	CFMutableDictionaryRef q;
	CFMutableDictionaryRef upd;
	int child_rc;
	struct stat sb;
	char lockp[320], kcdir[320], libdir[320];
	int fd;
	ssize_t got;

	if (argc >= 2 && strcmp(argv[1], "--child-read") == 0) {
		do_child_read(getenv("HOME"));
		return 0;
	}

	cf = load_cf();
	sec = load_sec();
	if (!cf || !sec) {
		printf("PROBE-FAIL keychain-item-probe: cannot load CoreFoundation/Security\n");
		return 1;
	}
	resolve_parent(cf, sec);

	snprintf(g_home, sizeof g_home, "/tmp/kc-probe-XXXXXX");
	if (!mkdtemp(g_home)) {
		printf("PROBE-FAIL keychain-item-probe: mkdtemp HOME failed\n");
		return 1;
	}
	snprintf(g_store, sizeof g_store, "%s/Library/Keychains/darling-security.plist", g_home);
	snprintf(g_tmp, sizeof g_tmp, "%s/Library/Keychains/darling-security.plist.tmp", g_home);
	setenv("HOME", g_home, 1);
	wipe_store();

	/* add, then find the same bytes; the label is stored too and survives */
	q = base_query();
	pCFDictionarySetValue(q, kSecValueData, cfd("secret-1"));
	pCFDictionarySetValue(q, kSecAttrLabel, cfs("probe-label"));
	st = pSecItemAdd(q, NULL);
	CHECK("add-secret-1", st == 0);

	out = NULL;
	q = base_query();
	pCFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
	pCFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
	st = pSecItemCopyMatching(q, &out);
	CHECK("find-after-add", st == 0 && data_eq(out, "secret-1"));

	/* same class+service+account again -> errSecDuplicateItem */
	q = base_query();
	pCFDictionarySetValue(q, kSecValueData, cfd("secret-1"));
	st = pSecItemAdd(q, NULL);
	CHECK("duplicate-add-25299", st == -25299);

	/* update stores new bytes */
	upd = pCFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	pCFDictionarySetValue(upd, kSecValueData, cfd("secret-2"));
	q = base_query();
	st = pSecItemUpdate(q, upd);
	CHECK("update-secret-2", st == 0);

	out = NULL;
	q = base_query();
	pCFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
	pCFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
	st = pSecItemCopyMatching(q, &out);
	CHECK("find-after-update", st == 0 && data_eq(out, "secret-2"));

	/* existence check with result == NULL: found -> 0 */
	q = base_query();
	st = pSecItemCopyMatching(q, NULL);
	CHECK("existence-null-result", st == 0);

	/* return data together with attributes -> a dictionary carrying kSecValueData */
	out = NULL;
	q = base_query();
	pCFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
	pCFDictionarySetValue(q, kSecReturnAttributes, kCFBooleanTrue);
	pCFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
	st = pSecItemCopyMatching(q, &out);
	CHECK("data-and-attrs-dict", st == 0 && out != NULL);
	{
		CFTypeRef v = (st == 0 && out)
			? pCFDictionaryGetValue((CFDictionaryRef)out, kSecValueData)
			: NULL;
		CHECK("dict-has-value-data", data_eq(v, "secret-2"));
	}

	/* matched item, result pointer set, but no return flags: 0 and NULL,
	 * not -25300 (the record exists; caller must not create a duplicate) */
	out = (CFTypeRef)0x1;
	q = base_query();
	st = pSecItemCopyMatching(q, &out);
	CHECK("no-flags-match-0-null", st == 0 && out == NULL);

	/* explicit kSecReturnData=false: present but false is not "requested" */
	out = (CFTypeRef)0x1;
	q = base_query();
	pCFDictionarySetValue(q, kSecReturnData, kCFBooleanFalse);
	st = pSecItemCopyMatching(q, &out);
	CHECK("return-data-false-no-data", st == 0 && out == NULL);

	/* attributes requested without data: dictionary comes back but the
	 * secret (v_Data) is not included */
	out = NULL;
	q = base_query();
	pCFDictionarySetValue(q, kSecReturnAttributes, kCFBooleanTrue);
	pCFDictionarySetValue(q, kSecReturnData, kCFBooleanFalse);
	pCFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
	st = pSecItemCopyMatching(q, &out);
	CHECK("attrs-no-data-status", st == 0 && out != NULL);
	{
		CFTypeRef vd = out
			? pCFDictionaryGetValue((CFDictionaryRef)out, kSecValueData)
			: (CFTypeRef)0x1;
		CFTypeRef sv = out
			? pCFDictionaryGetValue((CFDictionaryRef)out, kSecAttrService)
			: NULL;
		CHECK("attrs-without-data-no-v-data", vd == NULL);
		CHECK("attrs-without-data-has-service", sv != NULL);
	}

	/* a separate process (posix_spawn of self) reads the persisted item,
	 * including the label, and does not get data on an attributes-only read */
	child_rc = run_child_reader(argv[0]);
	CHECK("child-process-reads-store", child_rc == 0);

	/* the store file is mode 0600 */
	if (stat(g_store, &sb) == 0)
		CHECK("store-mode-0600", (sb.st_mode & 0777) == 0600);
	else
		CHECK("store-mode-0600", 0);

	/* delete existing -> 0; afterwards find is -25300; deleting a missing item is -25300 too */
	q = base_query();
	st = pSecItemDelete(q);
	CHECK("delete-existing", st == 0);

	out = NULL;
	q = base_query();
	st = pSecItemCopyMatching(q, &out);
	CHECK("find-after-delete-not-found", st == -25300 && out == NULL);

	q = base_query();
	st = pSecItemDelete(q);
	CHECK("delete-missing-not-found", st == -25300);

	/* internet passwords: same account, different servers are distinct
	 * primary keys; both add, and deleting one server leaves the other */
	{
		CFMutableDictionaryRef iq;
		CFTypeRef iout;
		OSStatus ist;

		iq = inet_base("inet-acct", "s1.example.com");
		pCFDictionarySetValue(iq, kSecValueData, cfd("pw-s1"));
		ist = pSecItemAdd(iq, NULL);
		CHECK("inet-add-server-1", ist == 0);

		iq = inet_base("inet-acct", "s2.example.com");
		pCFDictionarySetValue(iq, kSecValueData, cfd("pw-s2"));
		ist = pSecItemAdd(iq, NULL);
		CHECK("inet-add-server-2-distinct", ist == 0);

		iq = inet_base("inet-acct", "s1.example.com");
		ist = pSecItemDelete(iq);
		CHECK("inet-delete-server-1", ist == 0);

		iout = NULL;
		iq = inet_base("inet-acct", "s2.example.com");
		pCFDictionarySetValue(iq, kSecReturnData, kCFBooleanTrue);
		pCFDictionarySetValue(iq, kSecMatchLimit, kSecMatchLimitOne);
		ist = pSecItemCopyMatching(iq, &iout);
		CHECK("inet-server-2-survives-delete-s1", ist == 0 && data_eq(iout, "pw-s2"));

		iout = NULL;
		iq = inet_base("inet-acct", "s1.example.com");
		pCFDictionarySetValue(iq, kSecReturnData, kCFBooleanTrue);
		pCFDictionarySetValue(iq, kSecMatchLimit, kSecMatchLimitOne);
		ist = pSecItemCopyMatching(iq, &iout);
		CHECK("inet-server-1-gone", ist == -25300 && iout == NULL);
	}

	/* corrupt store: errSecIO (-36) and the file is left as-is, never reset to an empty keychain */
	{
		static const unsigned char corrupt[] = {
			0xff, 0xfe, 0x00, 0x01, 'n', 'o', 't', '-', 'a', '-',
			'p', 'l', 'i', 's', 't', 0x80, 0x90
		};
		char after[64];
		size_t clen = sizeof corrupt;
		ssize_t w;

		fd = open(g_store, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		CHECK("corrupt-write", fd >= 0);
		if (fd >= 0) {
			w = write(fd, corrupt, clen);
			close(fd);
			CHECK("corrupt-write-all", w == (ssize_t)clen);
		}

		out = NULL;
		q = base_query();
		st = pSecItemCopyMatching(q, &out);
		CHECK("corrupt-store-io-36", st == -36);

		got = -1;
		fd = open(g_store, O_RDONLY);
		if (fd >= 0) {
			got = read(fd, after, sizeof after);
			close(fd);
		}
		CHECK("corrupt-file-unchanged",
		      got == (ssize_t)clen && memcmp(after, corrupt, clen) == 0);
	}

	/* a valid plist whose root is a dictionary, not the expected array:
	 * wrong root type -> -36 and the file is left byte-for-byte unchanged */
	{
		CFMutableDictionaryRef root;
		CFDataRef plist;
		const UInt8 *pb;
		CFIndex pln;
		char rb[1024];
		ssize_t rd;
		int wfd;

		root = pCFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
		pCFDictionarySetValue(root, kSecClass, kSecClassGenericPassword);
		pCFDictionarySetValue(root, kSecAttrService, cfs("not-an-array-root"));
		plist = pCFPropertyListCreateData(NULL, (CFPropertyListRef)root,
		                                  200 /* binary plist */, 0, NULL);
		CHECK("dict-root-plist-built", plist != NULL);
		if (plist) {
			pb = pCFDataGetBytePtr(plist);
			pln = pCFDataGetLength(plist);

			wfd = open(g_store, O_WRONLY | O_CREAT | O_TRUNC, 0600);
			if (wfd >= 0) {
				write(wfd, pb, (size_t)pln);
				close(wfd);
			}

			out = NULL;
			q = base_query();
			st = pSecItemCopyMatching(q, &out);
			CHECK("dict-root-plist-io-36", st == -36);

			rd = -1;
			wfd = open(g_store, O_RDONLY);
			if (wfd >= 0) {
				rd = read(wfd, rb, sizeof rb);
				close(wfd);
			}
		}
		CHECK("dict-root-file-unchanged",
		      rd == (ssize_t)pln && pln > 0 &&
		      pln <= (CFIndex)sizeof rb &&
		      memcmp(rb, pb, (size_t)pln) == 0);
		/* the cases below start from a missing store, not from the spoiled one */
		unlink(g_store);
	}

	/* SecItemDelete with kSecValueRef (unsupported key) → -4, both records remain */
	{
		CFMutableDictionaryRef dq1 = inet_base("del-acct", "d1.example.com");
		CFMutableDictionaryRef dq2 = inet_base("del-acct", "d2.example.com");
		CFTypeRef dout;
		OSStatus dst;

		pCFDictionarySetValue(dq1, kSecValueData, cfd("del-pw-1"));
		dst = pSecItemAdd(dq1, NULL);
		CHECK("r2-del-add-1", dst == 0);

		pCFDictionarySetValue(dq2, kSecValueData, cfd("del-pw-2"));
		dst = pSecItemAdd(dq2, NULL);
		CHECK("r2-del-add-2", dst == 0);

		/* Delete with kSecValueRef (not a supported key) → -4 */
		pCFDictionarySetValue(dq1, kSecValueRef, cfd("del-pw-1"));
		dst = pSecItemDelete(dq1);
		CHECK("r2-del-value-ref-4", dst == -4);

		/* Both records still present */
		dout = NULL;
		pCFDictionarySetValue(dq2, kSecReturnData, kCFBooleanTrue);
		pCFDictionarySetValue(dq2, kSecMatchLimit, kSecMatchLimitOne);
		dst = pSecItemCopyMatching(dq2, &dout);
		CHECK("r2-del-server-2-still-there", dst == 0 && data_eq(dout, "del-pw-2"));
	}

	/* Add with kSecUseDataProtectionKeychain, search without it → found */
	{
		CFMutableDictionaryRef dpq = base_query();
		CFTypeRef dpout;
		OSStatus dpst;

		pCFDictionarySetValue(dpq, kSecValueData, cfd("dp-secret"));
		pCFDictionarySetValue(dpq, kSecUseDataProtectionKeychain, kCFBooleanTrue);
		dpst = pSecItemAdd(dpq, NULL);
		CHECK("r2-dp-add", dpst == 0);

		/* the key asks for a kind of store, it is not a field of the item */
		dpq = base_query();
		dpout = NULL;
		pCFDictionarySetValue(dpq, kSecReturnData, kCFBooleanTrue);
		pCFDictionarySetValue(dpq, kSecMatchLimit, kSecMatchLimitOne);
		dpst = pSecItemCopyMatching(dpq, &dpout);
		CHECK("r2-dp-find-no-keychain", dpst == 0 && data_eq(dpout, "dp-secret"));
	}

	/* kSecReturnPersistentRef = true → -4 */
	{
		CFMutableDictionaryRef rpq = base_query();
		CFTypeRef rpout;
		OSStatus rpst;

		pCFDictionarySetValue(rpq, kSecValueData, cfd("rp-secret"));
		pCFDictionarySetValue(rpq, kSecReturnPersistentRef, kCFBooleanTrue);
		rpst = pSecItemAdd(rpq, NULL);
		CHECK("r2-rp-add-4", rpst == -4);

		/* the item of the case above is there, a reference to it is not */
		rpout = NULL;
		rpst = pSecItemCopyMatching(rpq, &rpout);
		CHECK("r2-rp-find-4", rpst == -4 && rpout == NULL);
	}

	/* Add with kSecReturnRef = true → -4, subsequent search → -25300 */
	{
		CFMutableDictionaryRef rrq = base_query();
		CFTypeRef rrout;
		OSStatus rrst;

		unlink(g_store);
		pCFDictionarySetValue(rrq, kSecValueData, cfd("rr-secret"));
		pCFDictionarySetValue(rrq, kSecReturnRef, kCFBooleanTrue);
		rrst = pSecItemAdd(rrq, NULL);
		CHECK("r2-rr-add-4", rrst == -4);

		/* Record was NOT added, so find returns -25300 */
		rrout = NULL;
		pCFDictionarySetValue(rrq, kSecReturnData, kCFBooleanTrue);
		pCFDictionarySetValue(rrq, kSecMatchLimit, kSecMatchLimitOne);
		rrst = pSecItemCopyMatching(rrq, &rrout);
		CHECK("r2-rr-find-not-found", rrst == -25300 && rrout == NULL);
	}

	/* kSecAttrSynchronizable: a query without it means "not synchronizable",
	 * kSecAttrSynchronizableAny means both kinds */
	{
		CFMutableDictionaryRef add = base_query();
		CFMutableDictionaryRef find = base_query();
		CFTypeRef syncout;
		OSStatus syncst;

		unlink(g_store);
		pCFDictionarySetValue(find, kSecReturnData, kCFBooleanTrue);
		pCFDictionarySetValue(add, kSecValueData, cfd("sync-secret"));
		pCFDictionarySetValue(add, kSecAttrSynchronizable, kCFBooleanTrue);
		syncst = pSecItemAdd(add, NULL);
		CHECK("r2-sync-add", syncst == 0);

		syncout = NULL;
		syncst = pSecItemCopyMatching(find, &syncout);
		CHECK("r2-sync-find-without-key", syncst == -25300 && syncout == NULL);

		syncout = NULL;
		pCFDictionarySetValue(find, kSecAttrSynchronizable, kSecAttrSynchronizableAny);
		syncst = pSecItemCopyMatching(find, &syncout);
		CHECK("r2-sync-find-any", syncst == 0 && data_eq(syncout, "sync-secret"));

		/* the same names, the other kind: a second item, not a duplicate */
		pCFDictionarySetValue(add, kSecValueData, cfd("plain-secret"));
		pCFDictionarySetValue(add, kSecAttrSynchronizable, kSecAttrSynchronizableAny);
		syncst = pSecItemAdd(add, NULL);
		CHECK("r2-sync-add-plain", syncst == 0);

		syncout = NULL;
		pCFDictionarySetValue(find, kSecAttrSynchronizable, kCFBooleanFalse);
		syncst = pSecItemCopyMatching(find, &syncout);
		CHECK("r2-sync-find-false", syncst == 0 && data_eq(syncout, "plain-secret"));
	}

	/* remove the probe's own HOME tree */
	unlink(g_store);
	unlink(g_tmp);
	snprintf(lockp, sizeof lockp, "%s/Library/Keychains/darling-security.lock", g_home);
	unlink(lockp);
	snprintf(kcdir, sizeof kcdir, "%s/Library/Keychains", g_home);
	snprintf(libdir, sizeof libdir, "%s/Library", g_home);
	rmdir(kcdir);
	rmdir(libdir);
	rmdir(g_home);

	if (g_fail) {
		printf("PROBE-FAIL keychain-item-probe: %d case(s) failed\n", g_fail);
		return 1;
	}
	printf("PROBE-OK keychain-item-probe\n");
	return 0;
}
