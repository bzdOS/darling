/*
 * Security stub behaviour: persistent keychain items.
 *
 * SecItemAdd / SecItemCopyMatching / SecItemUpdate / SecItemDelete keep
 * generic/internet password items in one binary plist file under the guest
 * home (~/Library/Keychains/darling-security.plist). The file is created with
 * mode 0600 inside a 0700 directory. A read-modify-write is serialized with
 * flock(2) on a separate .lock file so browser and helper processes do not
 * race. A write is atomic: a temp file next to the store, fchmod 0600 before
 * the first byte, fsync, rename.
 *
 * THE STORE IS NOT ENCRYPTED. The secret bytes (kSecValueData) are written to
 * disk in clear inside the plist. This is a stub with on-disk persistence, not
 * a real keychain: it keeps values across runs but does not protect them at
 * rest.
 *
 * A corrupt/wrong-type store file yields errSecIO (-36) and is never silently
 * replaced, because that would discard stored secrets.
 *
 * No system headers are used: the few CF/libSystem symbols and types needed
 * are declared here, the kSec* keys come from constants.c.
 */
typedef const void *CFTypeRef;
typedef void *CFStringRef;
typedef void *CFDataRef;
typedef void *CFArrayRef;
typedef void *CFDictionaryRef;
typedef void *CFMutableArrayRef;
typedef void *CFMutableDictionaryRef;
typedef void *CFPropertyListRef;
typedef void *CFErrorRef;
typedef void *CFAllocatorRef;
typedef const void *CFBooleanRef;
typedef unsigned long CFIndex;
typedef unsigned long CFTypeID;
typedef unsigned char Boolean;
typedef unsigned char UInt8;
typedef long CFOptionFlags;
typedef CFIndex CFPropertyListFormat;
typedef int OSStatus;
typedef unsigned int mode_t;
typedef long ssize_t;
typedef long off_t;
typedef unsigned long size_t;

enum {
	kCFStringEncodingUTF8 = 0x08000100,
	kCFPropertyListBinaryFormat_v1_0 = 200,
	kCFPropertyListImmutable = 0,
	kCFNumberSInt32Type = 3
};

enum {
	errSecSuccess = 0,
	errSecUnimplemented = -4,
	errSecIO = -36,
	errSecParam = -50,
	errSecDuplicateItem = -25299,
	errSecItemNotFound = -25300
};

#define NULL ((void *)0)
#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_CREAT  0x0200
#define O_TRUNC  0x0400
#define O_CLOEXEC 0x1000000
#define LOCK_EX 2
#define LOCK_UN 8
#define EINTR 4
#define EEXIST 17
#define SEEK_SET 0
#define SEEK_END 2

struct passwd {
	char *pw_name;
	char *pw_passwd;
	int pw_uid;
	int pw_gid;
	char *pw_change;
	char *pw_class;
	char *pw_gecos;
	char *pw_dir;
	char *pw_shell;
	long pw_expire;
	int pw_fields;
};

extern CFStringRef CFStringCreateWithCString(CFAllocatorRef alloc, const char *cStr, unsigned encoding);
extern Boolean CFStringGetCString(CFStringRef theString, char *buffer, CFIndex bufferSize, unsigned encoding);
extern Boolean CFEqual(CFTypeRef a, CFTypeRef b);
extern void CFRelease(CFTypeRef cf);
extern CFTypeRef CFRetain(CFTypeRef cf);

extern CFTypeID CFGetTypeID(CFTypeRef cf);
extern CFTypeID CFStringGetTypeID(void);
extern CFTypeID CFDataGetTypeID(void);
extern CFTypeID CFNumberGetTypeID(void);
extern CFTypeID CFBooleanGetTypeID(void);
extern CFTypeID CFDateGetTypeID(void);
extern CFTypeID CFArrayGetTypeID(void);
extern CFTypeID CFDictionaryGetTypeID(void);
extern Boolean CFBooleanGetValue(CFBooleanRef boolean);
extern Boolean CFNumberGetValue(CFTypeRef number, CFIndex type, void *value);

extern CFIndex CFArrayGetCount(CFArrayRef theArray);
extern const void *CFArrayGetValueAtIndex(CFArrayRef theArray, CFIndex idx);
extern CFArrayRef CFArrayCreate(CFAllocatorRef allocator, const void **values, CFIndex numValues, const void *callBacks);
extern CFMutableArrayRef CFArrayCreateMutable(CFAllocatorRef allocator, CFIndex capacity, const void *callBacks);
extern void CFArrayAppendValue(CFMutableArrayRef theArray, const void *value);

extern CFDictionaryRef CFDictionaryCreate(CFAllocatorRef allocator, const void **keys, const void **values, CFIndex numValues, const void *keyCallBacks, const void *valueCallBacks);
extern CFMutableDictionaryRef CFDictionaryCreateMutable(CFAllocatorRef allocator, CFIndex capacity, const void *keyCallBacks, const void *valueCallBacks);
extern void CFDictionarySetValue(CFMutableDictionaryRef theDict, const void *key, const void *value);
extern const void *CFDictionaryGetValue(CFDictionaryRef theDict, const void *key);
extern CFIndex CFDictionaryGetCount(CFDictionaryRef theDict);
extern void CFDictionaryGetKeysAndValues(CFDictionaryRef theDict, const void **keys, const void **values);

extern CFDataRef CFDataCreate(CFAllocatorRef allocator, const UInt8 *bytes, CFIndex length);
extern const UInt8 *CFDataGetBytePtr(CFDataRef theData);
extern CFIndex CFDataGetLength(CFDataRef theData);

extern CFDataRef CFPropertyListCreateData(CFAllocatorRef allocator, CFPropertyListRef propertyList, CFPropertyListFormat format, CFOptionFlags options, CFErrorRef *error);
extern CFPropertyListRef CFPropertyListCreateWithData(CFAllocatorRef allocator, CFDataRef data, CFOptionFlags options, CFPropertyListFormat *format, CFErrorRef *error);

extern CFErrorRef CFErrorCreate(CFAllocatorRef allocator, CFStringRef domain, CFIndex code, CFDictionaryRef userInfo);

extern const char kCFTypeArrayCallBacks[];
extern const char kCFTypeDictionaryKeyCallBacks[];
extern const char kCFTypeDictionaryValueCallBacks[];

extern char *getenv(const char *name);
extern struct passwd *getpwuid(unsigned int uid);
extern unsigned int getuid(void);
extern int mkdir(const char *path, mode_t mode);
extern int open(const char *path, int flags, ...);
extern int close(int fd);
extern ssize_t read(int fd, void *buf, size_t n);
extern ssize_t write(int fd, const void *buf, size_t n);
extern off_t lseek(int fd, off_t off, int whence);
extern int fsync(int fd);
extern int fchmod(int fd, mode_t mode);
extern int rename(const char *oldp, const char *newp);
extern int unlink(const char *path);
extern int flock(int fd, int op);
extern int *__error(void);
extern size_t strlen(const char *s);
extern int strcmp(const char *a, const char *b);
extern char *strcpy(char *dst, const char *src);
extern char *strcat(char *dst, const char *src);
extern void *malloc(size_t n);
extern void free(void *p);
extern void *memcpy(void *dst, const void *src, size_t n);

/* keys from behaviors/Security/constants.c */
extern CFStringRef kSecClass;
extern CFStringRef kSecClassGenericPassword;
extern CFStringRef kSecClassInternetPassword;
extern CFStringRef kSecAttrAccount;
extern CFStringRef kSecAttrService;
extern CFStringRef kSecAttrSynchronizable;
extern CFStringRef kSecAttrSynchronizableAny;
extern CFStringRef kSecMatchLimit;
extern CFStringRef kSecMatchLimitAll;
extern CFStringRef kSecReturnData;
extern CFStringRef kSecReturnAttributes;
extern CFStringRef kSecReturnRef;
extern CFStringRef kSecReturnPersistentRef;
extern CFStringRef kSecValueData;

static int errnum(void)
{
	int *p = __error();
	return p ? *p : 0;
}

static const char *home_dir(void)
{
	const char *h = getenv("HOME");
	struct passwd *pw;
	if (h && h[0] != '\0')
		return h;
	pw = getpwuid(getuid());
	if (pw && pw->pw_dir && pw->pw_dir[0] != '\0')
		return pw->pw_dir;
	return NULL;
}

static int ensure_dir(const char *path, mode_t mode)
{
	if (mkdir(path, mode) == 0)
		return 0;
	if (errnum() == EEXIST)
		return 0;
	return -1;
}

static char *store_path(const char *leaf)
{
	const char *home = home_dir();
	size_t n;
	char *p;
	if (!home)
		return NULL;
	n = strlen(home) + 64 + strlen(leaf);
	p = (char *)malloc(n);
	if (!p)
		return NULL;
	strcpy(p, home);
	strcat(p, "/Library/Keychains/");
	strcat(p, leaf);
	return p;
}

static int ensure_store_dir(void)
{
	const char *home = home_dir();
	char *lib;
	char *kc;
	size_t n;
	int rc;
	if (!home)
		return -1;
	n = strlen(home) + 32;
	lib = (char *)malloc(n);
	kc = (char *)malloc(n + 16);
	if (!lib || !kc) {
		free(lib);
		free(kc);
		return -1;
	}
	strcpy(lib, home);
	strcat(lib, "/Library");
	strcpy(kc, home);
	strcat(kc, "/Library/Keychains");
	rc = ensure_dir(lib, 0700);
	if (rc == 0)
		rc = ensure_dir(kc, 0700);
	free(lib);
	free(kc);
	return rc;
}

static int open_locked(int *out_fd)
{
	char *lockp;
	int fd;
	*out_fd = -1;
	if (ensure_store_dir() != 0)
		return -1;
	lockp = store_path("darling-security.lock");
	if (!lockp)
		return -1;
	fd = open(lockp, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	free(lockp);
	if (fd < 0)
		return -1;
	for (;;) {
		if (flock(fd, LOCK_EX) == 0) {
			*out_fd = fd;
			return 0;
		}
		if (errnum() != EINTR) {
			close(fd);
			return -1;
		}
	}
}

static void unlock_close(int fd)
{
	if (fd < 0)
		return;
	flock(fd, LOCK_UN);
	close(fd);
}

/* Copy a dictionary key's string code (e.g. "srvr", "r_Data") into buf. */
static const char *key_code(CFTypeRef key, char *buf, CFIndex bufsize)
{
	if (bufsize <= 0)
		return NULL;
	buf[0] = '\0';
	if (!key)
		return NULL;
	if (!CFStringGetCString((CFStringRef)key, buf, bufsize, kCFStringEncodingUTF8))
		return NULL;
	return buf;
}

/* Option/meta keys are recognized by their real prefix: r_ return flags,
 * m_ match/limit options, u_ use/UI options, v_ value carriers. */
static int code_is_pref(const char *code, char c0)
{
	return code && code[0] == c0 && code[1] == '_';
}

/* A return flag is on only when its value is a CFBoolean true. A present but
 * false kCFBooleanFalse is not "requested", and a non-boolean value (the old
 * string sentinel) is not a boolean true either. */
static Boolean flag_on(CFDictionaryRef query, CFStringRef key)
{
	CFTypeRef v;
	if (!query || !key)
		return 0;
	v = CFDictionaryGetValue(query, key);
	if (!v)
		return 0;
	if (CFGetTypeID(v) != CFBooleanGetTypeID())
		return 0;
	return CFBooleanGetValue((CFBooleanRef)v) ? 1 : 0;
}

/* Values we persist: plist/CF property-list types only. SecAccessControl,
 * SecKeyRef and other CF objects are not serializable to the store. */
static Boolean value_type_allowed(CFTypeRef v)
{
	CFTypeID t;
	if (!v)
		return 0;
	t = CFGetTypeID(v);
	return t == CFStringGetTypeID() ||
	       t == CFDataGetTypeID() ||
	       t == CFNumberGetTypeID() ||
	       t == CFBooleanGetTypeID() ||
	       t == CFDateGetTypeID();
}

static CFMutableArrayRef load_items(OSStatus *out_status)
{
	char *path;
	int fd;
	off_t end;
	long sz;
	char *buf;
	ssize_t got;
	size_t off;
	CFDataRef data;
	CFPropertyListRef plist;
	CFMutableArrayRef out;
	CFIndex i, n;
	CFTypeRef v;

	*out_status = errSecSuccess;
	path = store_path("darling-security.plist");
	if (!path) {
		*out_status = errSecIO;
		return NULL;
	}
	fd = open(path, O_RDONLY | O_CLOEXEC, 0);
	free(path);
	if (fd < 0) {
		if (errnum() == 2 /* ENOENT */) {
			out = CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
			if (!out)
				*out_status = errSecIO;
			return out;
		}
		*out_status = errSecIO;
		return NULL;
	}
	end = lseek(fd, 0, SEEK_END);
	if (end < 0) {
		close(fd);
		*out_status = errSecIO;
		return NULL;
	}
	if (lseek(fd, 0, SEEK_SET) < 0) {
		close(fd);
		*out_status = errSecIO;
		return NULL;
	}
	sz = (long)end;
	buf = (char *)malloc((size_t)sz);
	if (!buf && sz != 0) {
		close(fd);
		*out_status = errSecIO;
		return NULL;
	}
	off = 0;
	while ((long)off < sz) {
		got = read(fd, buf + off, (size_t)sz - off);
		if (got < 0) {
			if (errnum() == EINTR)
				continue;
			free(buf);
			close(fd);
			*out_status = errSecIO;
			return NULL;
		}
		if (got == 0)
			break;
		off += (size_t)got;
	}
	close(fd);
	if ((long)off != sz) {
		free(buf);
		*out_status = errSecIO;
		return NULL;
	}
	data = CFDataCreate(NULL, (const UInt8 *)buf, sz);
	free(buf);
	if (!data) {
		*out_status = errSecIO;
		return NULL;
	}
	plist = CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
	CFRelease(data);
	if (!plist) {
		*out_status = errSecIO;
		return NULL;
	}

	/* A foreign/broken file must never be messaged as the wrong type: the
	 * root has to be the array we write, and every element a dictionary. */
	if (CFGetTypeID(plist) != CFArrayGetTypeID()) {
		CFRelease(plist);
		*out_status = errSecIO;
		return NULL;
	}

	out = CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
	if (!out) {
		CFRelease(plist);
		*out_status = errSecIO;
		return NULL;
	}
	n = CFArrayGetCount((CFArrayRef)plist);
	for (i = 0; i < n; i++) {
		v = (CFTypeRef)CFArrayGetValueAtIndex((CFArrayRef)plist, i);
		if (!v || CFGetTypeID(v) != CFDictionaryGetTypeID() ||
		    CFDictionaryGetValue((CFDictionaryRef)v, kSecClass) == NULL) {
			CFRelease(out);
			CFRelease(plist);
			*out_status = errSecIO;
			return NULL;
		}
		CFArrayAppendValue(out, v);
	}
	CFRelease(plist);
	return out;
}

static OSStatus save_items(CFArrayRef items)
{
	char *path;
	char *tmpp;
	CFDataRef data;
	const UInt8 *bytes;
	CFIndex len;
	int fd;
	ssize_t wr;
	size_t off;

	path = store_path("darling-security.plist");
	tmpp = store_path("darling-security.plist.tmp");
	if (!path || !tmpp) {
		free(path);
		free(tmpp);
		return errSecIO;
	}
	data = CFPropertyListCreateData(NULL, (CFPropertyListRef)items, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
	if (!data) {
		free(path);
		free(tmpp);
		return errSecIO;
	}
	bytes = CFDataGetBytePtr(data);
	len = CFDataGetLength(data);
	fd = open(tmpp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) {
		CFRelease(data);
		free(path);
		free(tmpp);
		return errSecIO;
	}
	/* mode 0600 before the first byte hits the file */
	if (fchmod(fd, 0600) != 0) {
		close(fd);
		unlink(tmpp);
		CFRelease(data);
		free(path);
		free(tmpp);
		return errSecIO;
	}
	off = 0;
	while ((CFIndex)off < len) {
		wr = write(fd, bytes + off, (size_t)len - off);
		if (wr < 0) {
			if (errnum() == EINTR)
				continue;
			close(fd);
			unlink(tmpp);
			CFRelease(data);
			free(path);
			free(tmpp);
			return errSecIO;
		}
		off += (size_t)wr;
	}
	if (fsync(fd) != 0) {
		close(fd);
		unlink(tmpp);
		CFRelease(data);
		free(path);
		free(tmpp);
		return errSecIO;
	}
	if (close(fd) != 0) {
		unlink(tmpp);
		CFRelease(data);
		free(path);
		free(tmpp);
		return errSecIO;
	}
	if (rename(tmpp, path) != 0) {
		unlink(tmpp);
		CFRelease(data);
		free(path);
		free(tmpp);
		return errSecIO;
	}
	CFRelease(data);
	free(path);
	free(tmpp);
	return errSecSuccess;
}

static Boolean str_equal(CFTypeRef a, CFTypeRef b)
{
	if (a == b)
		return 1;
	if (!a || !b)
		return 0;
	return CFEqual(a, b);
}

static Boolean is_password_class(CFTypeRef cls)
{
	if (!cls)
		return 0;
	return CFEqual(cls, kSecClassGenericPassword) || CFEqual(cls, kSecClassInternetPassword);
}

/*
 * A key that narrows the choice and is not honoured here is refused, not
 * skipped: a skipped one would widen SecItemDelete to the whole class.
 */
static OSStatus check_keys(CFDictionaryRef d)
{
	CFIndex n = CFDictionaryGetCount(d);
	CFIndex i;
	const void **keys;
	OSStatus st = errSecSuccess;
	char code[64];

	if (n <= 0)
		return errSecSuccess;
	keys = (const void **)malloc((size_t)n * sizeof(void *));
	if (!keys)
		return errSecIO;
	CFDictionaryGetKeysAndValues(d, keys, NULL);
	for (i = 0; i < n && st == errSecSuccess; i++) {
		key_code(keys[i], code, sizeof code);
		if ((code_is_pref(code, 'm') && strcmp(code, "m_Limit") != 0) ||
		    (code_is_pref(code, 'v') && strcmp(code, "v_Data") != 0) ||
		    strcmp(code, "u_ItemList") == 0)
			st = errSecUnimplemented;
	}
	free(keys);
	return st;
}

/* The checks every call makes before it takes the lock or opens the store.
 * other_class is the answer for a class that is not kept here. */
static OSStatus validate_query(CFDictionaryRef query, OSStatus other_class, CFTypeRef *out_class)
{
	CFTypeRef cls;
	if (!query)
		return errSecParam;
	cls = CFDictionaryGetValue(query, kSecClass);
	if (!cls)
		return errSecParam;
	if (!is_password_class(cls))
		return other_class;
	*out_class = cls;
	return check_keys(query);
}

/* A reference to an item cannot be made here. */
static Boolean wants_reference(CFDictionaryRef query)
{
	return flag_on(query, kSecReturnRef) || flag_on(query, kSecReturnPersistentRef);
}

enum { SYNC_OFF = 0, SYNC_ON = 1, SYNC_ANY = 2 };

/* A dictionary without kSecAttrSynchronizable says "not synchronizable", as in
 * query_create_with_limit() of the real SecDbQuery.c. */
static int sync_state(CFDictionaryRef d)
{
	CFTypeRef v = CFDictionaryGetValue(d, kSecAttrSynchronizable);
	int number = 0;

	if (!v)
		return SYNC_OFF;
	if (str_equal(v, kSecAttrSynchronizableAny))
		return SYNC_ANY;
	if (CFGetTypeID(v) == CFBooleanGetTypeID())
		return CFBooleanGetValue((CFBooleanRef)v) ? SYNC_ON : SYNC_OFF;
	if (CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue(v, kCFNumberSInt32Type, &number))
		return number ? SYNC_ON : SYNC_OFF;
	return SYNC_OFF;
}

/* A key that tells the call what to do and is not a field of the item. */
static Boolean is_option(const char *code)
{
	return code_is_pref(code, 'r') || code_is_pref(code, 'm') ||
	       code_is_pref(code, 'u') || strcmp(code, "nleg") == 0;
}

/*
 * Query matching: every attribute present in the query must be present in the
 * item with an equal value. Options, the value and kSecClass are not compared
 * here; kSecAttrSynchronizable is compared by its meaning.
 */
static Boolean item_matches(CFDictionaryRef item, CFDictionaryRef query, CFTypeRef query_class)
{
	const void **keys;
	const void **vals;
	CFIndex n, i;
	CFTypeRef iv;
	char code[64];
	Boolean ok = 1;
	int sync = sync_state(query);

	if (!str_equal(CFDictionaryGetValue(item, kSecClass), query_class))
		return 0;
	if (sync != SYNC_ANY && sync != sync_state(item))
		return 0;

	n = CFDictionaryGetCount(query);
	keys = (const void **)malloc((size_t)n * sizeof(void *));
	vals = (const void **)malloc((size_t)n * sizeof(void *));
	if (!keys || !vals) {
		free(keys);
		free(vals);
		return 0;
	}
	CFDictionaryGetKeysAndValues(query, keys, vals);
	for (i = 0; i < n && ok; i++) {
		if (str_equal(keys[i], kSecClass) || str_equal(keys[i], kSecAttrSynchronizable))
			continue;
		key_code(keys[i], code, sizeof code);
		if (is_option(code) || code_is_pref(code, 'v'))
			continue;
		iv = CFDictionaryGetValue(item, keys[i]);
		if (!iv || !str_equal(vals[i], iv))
			ok = 0;
	}
	free(keys);
	free(vals);
	return ok;
}

/* Value of an item field by its Apple key code ("acct", "srvr", ...). The
 * internet primary key uses codes we have no extern for, so look them up by
 * iterating the stored dictionary. */
static CFTypeRef dict_value_by_code(CFDictionaryRef d, const char *wanted)
{
	CFIndex n, i;
	const void **keys;
	const void **vals;
	CFTypeRef found = NULL;
	char code[64];

	if (!d || !wanted)
		return NULL;
	n = CFDictionaryGetCount(d);
	if (n <= 0)
		return NULL;
	keys = (const void **)malloc((size_t)n * sizeof(void *));
	vals = (const void **)malloc((size_t)n * sizeof(void *));
	if (!keys || !vals) {
		free(keys);
		free(vals);
		return NULL;
	}
	CFDictionaryGetKeysAndValues(d, keys, vals);
	for (i = 0; i < n; i++) {
		if (key_code(keys[i], code, sizeof code) && strcmp(code, wanted) == 0) {
			found = vals[i];
			break;
		}
	}
	free(keys);
	free(vals);
	return found;
}

/* Primary key fields per password class. A missing field equals only another
 * missing field: present-vs-absent is a difference, so an Add without an
 * account does not collide with an existing account-bearing item. */
static const char **pk_codes_for(CFTypeRef cls)
{
	static const char *genp[] = { "svce", "acct", NULL };
	static const char *inet[] = { "acct", "sdmn", "srvr", "ptcl", "atyp", "port", "path", NULL };
	if (cls && CFEqual(cls, kSecClassInternetPassword))
		return inet;
	return genp;
}

static Boolean primary_key_equal(CFDictionaryRef a, CFDictionaryRef b, CFTypeRef cls)
{
	const char **codes = pk_codes_for(cls);
	const char **c;
	if (sync_state(a) != sync_state(b))
		return 0;
	for (c = codes; *c; c++) {
		CFTypeRef va = dict_value_by_code(a, *c);
		CFTypeRef vb = dict_value_by_code(b, *c);
		if (!va && !vb)
			continue;
		if (!va || !vb)
			return 0;
		if (!str_equal(va, vb))
			return 0;
	}
	return 1;
}

/* True if any two stored items of the same class share a primary key. An
 * Update that moves an item onto another item's primary key hits this. */
static Boolean has_pk_collision(CFArrayRef items)
{
	CFIndex n = CFArrayGetCount(items);
	CFIndex i, j;
	for (i = 0; i < n; i++) {
		CFDictionaryRef a = (CFDictionaryRef)CFArrayGetValueAtIndex(items, i);
		CFTypeRef ca = CFDictionaryGetValue(a, kSecClass);
		for (j = i + 1; j < n; j++) {
			CFDictionaryRef b = (CFDictionaryRef)CFArrayGetValueAtIndex(items, j);
			CFTypeRef cb = CFDictionaryGetValue(b, kSecClass);
			if (!str_equal(ca, cb))
				continue;
			if (primary_key_equal(a, b, ca))
				return 1;
		}
	}
	return 0;
}

/* Copy an item into a return dictionary. With kSecReturnAttributes the result
 * is a dict of stored attributes; kSecValueData is included only when data is
 * also requested. With kSecReturnData alone the secret bytes are returned. */
static CFDictionaryRef copy_item_for_return(CFDictionaryRef item, CFDictionaryRef query)
{
	Boolean wantData = flag_on(query, kSecReturnData);
	Boolean wantAttrs = flag_on(query, kSecReturnAttributes);
	CFMutableDictionaryRef out;
	const void **keys;
	const void **vals;
	CFIndex n, i;

	if (wantAttrs) {
		n = CFDictionaryGetCount(item);
		out = CFDictionaryCreateMutable(NULL, n + 2, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
		if (!out)
			return NULL;
		keys = (const void **)malloc((size_t)n * sizeof(void *));
		vals = (const void **)malloc((size_t)n * sizeof(void *));
		if (!keys || !vals) {
			free(keys);
			free(vals);
			CFRelease(out);
			return NULL;
		}
		CFDictionaryGetKeysAndValues(item, keys, vals);
		for (i = 0; i < n; i++) {
			if (!wantData && str_equal(keys[i], kSecValueData))
				continue; /* attributes only: do not leak the secret */
			CFDictionarySetValue(out, keys[i], vals[i]);
		}
		free(keys);
		free(vals);
		return out;
	}

	if (wantData) {
		CFTypeRef data = CFDictionaryGetValue(item, kSecValueData);
		if (!data)
			return NULL;
		CFRetain(data);
		return (CFDictionaryRef)data;
	}

	return NULL;
}

/* Build the persisted record from an Add/Update dictionary: every real item
 * field (class, v_Data, all attributes) is kept; return/match/use options are
 * not stored. A non-plist value aborts before any write. */
static OSStatus build_stored(CFDictionaryRef attributes, CFMutableDictionaryRef *out_stored)
{
	CFMutableDictionaryRef stored;
	CFIndex n, i;
	const void **keys;
	const void **vals;
	char code[64];

	stored = CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
	if (!stored)
		return errSecIO;

	n = CFDictionaryGetCount(attributes);
	keys = (const void **)malloc((size_t)n * sizeof(void *));
	vals = (const void **)malloc((size_t)n * sizeof(void *));
	if (!keys || !vals) {
		free(keys);
		free(vals);
		CFRelease(stored);
		return errSecIO;
	}
	CFDictionaryGetKeysAndValues(attributes, keys, vals);
	for (i = 0; i < n; i++) {
		key_code(keys[i], code, sizeof code);
		if (is_option(code) || str_equal(vals[i], kSecAttrSynchronizableAny))
			continue; /* request option, not a stored field */
		if (!value_type_allowed(vals[i])) {
			free(keys);
			free(vals);
			CFRelease(stored);
			*out_stored = NULL;
			return errSecParam; /* nothing written */
		}
		CFDictionarySetValue(stored, keys[i], vals[i]);
	}
	free(keys);
	free(vals);
	*out_stored = stored;
	return errSecSuccess;
}

static OSStatus add_one(CFDictionaryRef attributes, CFTypeRef *result)
{
	OSStatus st;
	CFTypeRef cls = NULL;
	int lfd = -1;
	CFMutableArrayRef items = NULL;
	CFMutableDictionaryRef stored = NULL;
	CFIndex i, n;
	CFDictionaryRef existing;
	CFTypeRef ret = NULL;

	st = validate_query(attributes, errSecUnimplemented, &cls);
	if (st != errSecSuccess)
		return st;
	if (wants_reference(attributes))
		return errSecUnimplemented; /* before the write: the caller would add it again */
	if (CFDictionaryGetValue(attributes, kSecValueData) == NULL)
		return errSecParam;

	/* validate and normalize before taking the lock or touching the file */
	st = build_stored(attributes, &stored);
	if (st != errSecSuccess)
		return st;

	if (open_locked(&lfd) != 0) {
		CFRelease(stored);
		return errSecIO;
	}
	items = load_items(&st);
	if (!items) {
		CFRelease(stored);
		unlock_close(lfd);
		return st;
	}

	n = CFArrayGetCount(items);
	for (i = 0; i < n; i++) {
		existing = (CFDictionaryRef)CFArrayGetValueAtIndex(items, i);
		if (!str_equal(CFDictionaryGetValue(existing, kSecClass), cls))
			continue;
		if (primary_key_equal(stored, existing, cls)) {
			CFRelease(items);
			CFRelease(stored);
			unlock_close(lfd);
			return errSecDuplicateItem;
		}
	}

	CFArrayAppendValue(items, stored);
	st = save_items(items);
	CFRelease(stored);
	if (st != errSecSuccess) {
		CFRelease(items);
		unlock_close(lfd);
		return st;
	}

	if (result) {
		ret = (CFTypeRef)copy_item_for_return((CFDictionaryRef)stored, attributes);
		*result = ret;
	}
	CFRelease(items);
	unlock_close(lfd);
	return errSecSuccess;
}

OSStatus SecItemAdd(CFDictionaryRef attributes, CFTypeRef *result)
{
	if (result)
		*result = NULL;
	if (!attributes)
		return errSecParam;
	return add_one(attributes, result);
}

OSStatus SecItemCopyMatching(CFDictionaryRef query, CFTypeRef *result)
{
	OSStatus st;
	CFTypeRef cls = NULL;
	int lfd = -1;
	CFMutableArrayRef items = NULL;
	CFIndex i, n;
	CFDictionaryRef item;
	CFTypeRef limit;
	Boolean all;
	CFMutableArrayRef matches = NULL;
	CFTypeRef one;
	Boolean wantData, wantAttrs;

	if (result)
		*result = NULL;
	st = validate_query(query, errSecItemNotFound, &cls);
	if (st != errSecSuccess)
		return st;

	if (open_locked(&lfd) != 0)
		return errSecIO;
	items = load_items(&st);
	if (!items) {
		unlock_close(lfd);
		return st;
	}

	limit = CFDictionaryGetValue(query, kSecMatchLimit);
	all = (limit && CFEqual(limit, kSecMatchLimitAll)) ? 1 : 0;

	if (all && result) {
		matches = CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
		if (!matches) {
			CFRelease(items);
			unlock_close(lfd);
			return errSecIO;
		}
	}

	n = CFArrayGetCount(items);
	for (i = 0; i < n; i++) {
		item = (CFDictionaryRef)CFArrayGetValueAtIndex(items, i);
		if (!item_matches(item, query, cls))
			continue;

		/* existence check only: result pointer is NULL */
		if (!result) {
			if (matches)
				CFRelease(matches);
			CFRelease(items);
			unlock_close(lfd);
			return errSecSuccess;
		}

		wantData = flag_on(query, kSecReturnData);
		wantAttrs = flag_on(query, kSecReturnAttributes);

		if (wants_reference(query)) {
			if (matches)
				CFRelease(matches);
			CFRelease(items);
			unlock_close(lfd);
			return errSecUnimplemented;
		}

		/* Matched, but no return format was requested. That is success with
		 * a NULL result, not errSecItemNotFound: the item exists and the
		 * caller must not create a duplicate. */
		if (!wantData && !wantAttrs) {
			if (matches)
				CFRelease(matches);
			CFRelease(items);
			unlock_close(lfd);
			*result = NULL;
			return errSecSuccess;
		}

		one = (CFTypeRef)copy_item_for_return(item, query);

		if (all) {
			if (one && matches) {
				CFArrayAppendValue(matches, one);
				CFRelease(one);
			} else if (one) {
				CFRelease(one);
			}
			continue;
		}

		CFRelease(items);
		unlock_close(lfd);
		*result = one;
		return errSecSuccess;
	}

	if (all && result) {
		if (matches && CFArrayGetCount(matches) > 0) {
			*result = matches; /* transfer +1 */
			CFRelease(items);
			unlock_close(lfd);
			return errSecSuccess;
		}
		if (matches)
			CFRelease(matches);
		CFRelease(items);
		unlock_close(lfd);
		return errSecItemNotFound;
	}

	if (matches)
		CFRelease(matches);
	CFRelease(items);
	unlock_close(lfd);
	return errSecItemNotFound;
}

OSStatus SecItemUpdate(CFDictionaryRef query, CFDictionaryRef attributesToUpdate)
{
	OSStatus st;
	CFTypeRef cls = NULL;
	int lfd = -1;
	CFMutableArrayRef items = NULL;
	CFMutableArrayRef out = NULL;
	CFIndex i, n;
	CFDictionaryRef item;
	Boolean found = 0;

	st = validate_query(query, errSecItemNotFound, &cls);
	if (st == errSecSuccess)
		st = attributesToUpdate ? check_keys(attributesToUpdate) : errSecParam;
	if (st != errSecSuccess)
		return st;

	if (open_locked(&lfd) != 0)
		return errSecIO;
	items = load_items(&st);
	if (!items) {
		unlock_close(lfd);
		return st;
	}
	n = CFArrayGetCount(items);
	out = CFArrayCreateMutable(NULL, n, kCFTypeArrayCallBacks);
	if (!out) {
		CFRelease(items);
		unlock_close(lfd);
		return errSecIO;
	}
	for (i = 0; i < n; i++) {
		item = (CFDictionaryRef)CFArrayGetValueAtIndex(items, i);
		if (item_matches(item, query, cls)) {
			CFMutableDictionaryRef nd;
			CFIndex j, m;
			const void **keys;
			const void **vals;
			Boolean bad = 0;

			nd = CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
			if (!nd) {
				CFRelease(out);
				CFRelease(items);
				unlock_close(lfd);
				return errSecIO;
			}

			/* copy every stored field of the matched item */
			m = CFDictionaryGetCount(item);
			keys = (const void **)malloc((size_t)m * sizeof(void *));
			vals = (const void **)malloc((size_t)m * sizeof(void *));
			if (!keys || !vals) {
				free(keys);
				free(vals);
				CFRelease(nd);
				CFRelease(out);
				CFRelease(items);
				unlock_close(lfd);
				return errSecIO;
			}
			CFDictionaryGetKeysAndValues(item, keys, vals);
			for (j = 0; j < m; j++)
				CFDictionarySetValue(nd, keys[j], vals[j]);
			free(keys);
			free(vals);

			/* merge every persistable key from the update dictionary */
			m = CFDictionaryGetCount(attributesToUpdate);
			keys = (const void **)malloc((size_t)m * sizeof(void *));
			vals = (const void **)malloc((size_t)m * sizeof(void *));
			if (!keys || !vals) {
				free(keys);
				free(vals);
				CFRelease(nd);
				CFRelease(out);
				CFRelease(items);
				unlock_close(lfd);
				return errSecIO;
			}
			CFDictionaryGetKeysAndValues(attributesToUpdate, keys, vals);
			for (j = 0; j < m; j++) {
				char ucode[64];
				key_code(keys[j], ucode, sizeof ucode);
				if (is_option(ucode) || str_equal(vals[j], kSecAttrSynchronizableAny))
					continue;
				if (!value_type_allowed(vals[j])) {
					bad = 1;
					break;
				}
				CFDictionarySetValue(nd, keys[j], vals[j]);
			}
			free(keys);
			free(vals);

			if (bad) {
				CFRelease(nd);
				CFRelease(out);
				CFRelease(items);
				unlock_close(lfd);
				return errSecParam; /* nothing written */
			}

			CFArrayAppendValue(out, nd);
			CFRelease(nd);
			found = 1;
		} else {
			CFArrayAppendValue(out, item);
		}
	}

	if (!found) {
		CFRelease(out);
		CFRelease(items);
		unlock_close(lfd);
		return errSecItemNotFound;
	}

	/* an update that moves an item onto another item's primary key is a dup */
	if (has_pk_collision(out)) {
		CFRelease(out);
		CFRelease(items);
		unlock_close(lfd);
		return errSecDuplicateItem;
	}

	st = save_items(out);
	CFRelease(out);
	CFRelease(items);
	unlock_close(lfd);
	return st;
}

OSStatus SecItemDelete(CFDictionaryRef query)
{
	OSStatus st;
	CFTypeRef cls = NULL;
	int lfd = -1;
	CFMutableArrayRef items = NULL;
	CFMutableArrayRef out = NULL;
	CFIndex i, n;
	CFDictionaryRef item;
	Boolean found = 0;

	st = validate_query(query, errSecItemNotFound, &cls);
	if (st != errSecSuccess)
		return st;

	if (open_locked(&lfd) != 0)
		return errSecIO;
	items = load_items(&st);
	if (!items) {
		unlock_close(lfd);
		return st;
	}
	n = CFArrayGetCount(items);
	out = CFArrayCreateMutable(NULL, n, kCFTypeArrayCallBacks);
	if (!out) {
		CFRelease(items);
		unlock_close(lfd);
		return errSecIO;
	}
	for (i = 0; i < n; i++) {
		item = (CFDictionaryRef)CFArrayGetValueAtIndex(items, i);
		if (item_matches(item, query, cls)) {
			found = 1;
			continue;
		}
		CFArrayAppendValue(out, item);
	}
	if (!found) {
		CFRelease(out);
		CFRelease(items);
		unlock_close(lfd);
		return errSecItemNotFound;
	}
	st = save_items(out);
	CFRelease(out);
	CFRelease(items);
	unlock_close(lfd);
	return st;
}

/* Key stubs: return NULL and fill *error with NSOSStatusErrorDomain / errSecUnimplemented. */

static CFErrorRef make_unimplemented_error(void)
{
	CFStringRef domain = CFStringCreateWithCString(NULL, "NSOSStatusErrorDomain", kCFStringEncodingUTF8);
	CFErrorRef err;
	if (!domain)
		return NULL;
	err = CFErrorCreate(NULL, domain, errSecUnimplemented, NULL);
	CFRelease(domain);
	return err;
}

CFTypeRef SecKeyCreateRandomKey(CFDictionaryRef parameters, CFErrorRef *error)
{
	(void)parameters;
	if (error)
		*error = make_unimplemented_error();
	return NULL;
}

CFDataRef SecKeyCreateSignature(CFTypeRef key, CFStringRef algorithm, CFDataRef dataToSign, CFErrorRef *error)
{
	(void)key;
	(void)algorithm;
	(void)dataToSign;
	if (error)
		*error = make_unimplemented_error();
	return NULL;
}

CFTypeRef SecKeyCopyPublicKey(CFTypeRef key)
{
	(void)key;
	return NULL;
}

CFDataRef SecKeyCopyExternalRepresentation(CFTypeRef key, CFErrorRef *error)
{
	(void)key;
	if (error)
		*error = make_unimplemented_error();
	return NULL;
}
