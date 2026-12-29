/* CoreServices behaviour: LaunchServices functions and UTType tag/conformance queries.
 *
 * The guest has no LaunchServices daemon and no launchservices.db. The answer comes from the
 * .app bundles under /Applications, /System/Applications and $HOME/Applications, plus the
 * user's choice in com.apple.LaunchServices/com.apple.launchservices.secure (LSHandlers).
 * No SDK headers: Darwin types and the CoreFoundation entry points are declared here.
 * The UTI table is shared with the UniformTypeIdentifiers behaviour, not duplicated.
 */
#include "../UniformTypeIdentifiers/uti-table.h"

#define NULL ((void *)0)

typedef void *Ref;
typedef const void *CRef;
typedef int OSStatus;
typedef unsigned char Boolean;
typedef unsigned int LSRolesMask;
typedef unsigned long CFIndex;
typedef unsigned long CFTypeID;
typedef unsigned long CFStringEncoding;
typedef const struct __CFString *CFStringRef;
typedef const struct __CFURL *CFURLRef;
typedef const struct __CFArray *CFArrayRef;
typedef const struct __CFError *CFErrorRef;
typedef const struct __CFDictionary *CFDictionaryRef;

#define kCFStringEncodingUTF8 0x08000100UL
#define kCFURLPOSIXPathStyle 0UL
#define kCFPropertyListImmutable 0UL
#define kCFStringCompareCaseInsensitive 1UL

#define kLSRolesViewer 0x00000002U
#define kLSRolesEditor 0x00000004U
#define kLSRolesShell  0x00000008U
#define kLSRolesAll    0xFFFFFFFFU
#define kLSApplicationNotFoundErr (-10814)

#define PREFS_DOMAIN "com.apple.LaunchServices/com.apple.launchservices.secure"
#define PREFS_KEY "LSHandlers"
#define PREFS_HANDLER_KEY "LSHandlerRoleAll"
#define PREFS_CONTENT_KEY "LSHandlerContentType"
#define PREFS_SCHEME_KEY "LSHandlerURLScheme"
#define MAX_PATH 4096

extern Ref CFStringCreateWithCString(Ref alloc, const char *cStr, CFStringEncoding encoding);
extern CFIndex CFStringGetLength(CRef s);
extern CFIndex CFStringGetMaximumSizeForEncoding(CFIndex length, CFStringEncoding encoding);
extern Boolean CFStringGetCString(CRef s, char *buffer, CFIndex bufferSize, CFStringEncoding encoding);
extern long CFStringCompare(CRef s1, CRef s2, unsigned long flags);
extern Ref CFURLCreateFromFileSystemRepresentation(Ref alloc, const unsigned char *buffer, CFIndex bufLen, Boolean isDirectory);
extern Boolean CFURLGetFileSystemRepresentation(CRef url, Boolean resolve, unsigned char *buffer, CFIndex maxBufLen);
extern Ref CFURLCopyScheme(CRef url);
extern Ref CFURLCreateDataAndPropertiesFromResource(Ref alloc, Ref url, Ref *data, Ref *properties, Ref *desired, int *errorCode);
extern Ref CFPropertyListCreateWithData(Ref alloc, Ref data, unsigned long options, unsigned long *format, Ref *error);
extern const unsigned char *CFDataGetBytePtr(Ref data);
extern CFIndex CFDataGetLength(Ref data);
extern Ref CFArrayCreateMutable(Ref alloc, CFIndex capacity, const void *callbacks);
extern Ref CFArrayCreateMutableCopy(Ref alloc, CFIndex capacity, Ref array);
extern Ref CFDictionaryCreateMutableCopy(Ref alloc, CFIndex capacity, Ref dict);
extern void CFArrayAppendValue(Ref array, CRef value);
extern void CFArrayRemoveValueAtIndex(Ref array, CFIndex idx);
extern CFIndex CFArrayGetCount(Ref array);
extern CRef CFArrayGetValueAtIndex(Ref array, CFIndex idx);
extern Ref CFDictionaryCreateMutable(Ref alloc, CFIndex capacity, const void *keys, const void *values);
extern void CFDictionarySetValue(Ref dict, CRef key, CRef value);
extern CRef CFDictionaryGetValue(Ref dict, CRef key);
extern void CFRelease(Ref ref);
extern Ref CFRetain(Ref ref);
extern Ref CFPreferencesCopyAppValue(Ref key, Ref appID);
extern void CFPreferencesSetAppValue(Ref key, Ref value, Ref appID);
extern Boolean CFPreferencesAppSynchronize(Ref appID);
extern Ref CFErrorCreate(Ref alloc, Ref domain, long code, Ref userInfo);
extern Ref kCFErrorDomainOSStatus;
extern const char kCFTypeArrayCallBacks[];
extern const char kCFTypeDictionaryKeyCallBacks[];
extern const char kCFTypeDictionaryValueCallBacks[];

extern void *opendir$INODE64(const char *name);
extern void *readdir$INODE64(void *dir);
extern int closedir(void *dir);
extern char *getenv(const char *name);
extern unsigned long strlen(const char *s);

extern CFTypeID CFGetTypeID(CRef cf);
extern CFTypeID CFDictionaryGetTypeID(void);
extern CFTypeID CFArrayGetTypeID(void);
extern CFTypeID CFStringGetTypeID(void);

extern int strcmp(const char *a, const char *b);
extern int strncmp(const char *a, const char *b, unsigned long n);
extern int strcasecmp(const char *a, const char *b);
extern int strncasecmp(const char *a, const char *b, unsigned long n);
extern void *malloc(unsigned long size);
extern void free(void *p);
extern void CFArraySetValueAtIndex(Ref array, CFIndex idx, CRef value);

#pragma pack(4)
struct ls_dirent {
	unsigned long long d_ino;
	unsigned long long d_seekoff;
	unsigned short d_reclen;
	unsigned short d_namlen;
	unsigned char d_type;
	char d_name[1024];
};
#pragma pack()

struct doc_rec {
	char *declared;
	int is_extension;
	int rank;
	unsigned role;
};

struct app_rec {
	char *path;
	char *bundle_id;
	struct doc_rec *docs;
	int ndocs;
	char **schemes;
	int nschemes;
};

struct apps {
	struct app_rec *items;
	int count;
	int cap;
};

static char *cstr(CRef s)
{
	char *out;
	CFIndex n, used;
	if (!s || CFGetTypeID(s) != CFStringGetTypeID())
		return NULL;
	n = CFStringGetLength(s);
	out = (char *)malloc(n * 4 + 4);
	if (!out)
		return NULL;
	used = CFStringGetMaximumSizeForEncoding(n, kCFStringEncodingUTF8);
	if (used > n * 4 + 3)
		used = n * 4 + 3;
	if (!CFStringGetCString(s, out, used + 1, kCFStringEncodingUTF8)) {
		free(out);
		return NULL;
	}
	return out;
}

static Ref cfstr(const char *s)
{
	return CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8);
}

/* The value of a key when it has the kind asked for, otherwise NULL:
   the files read here are written by others. */
static CRef typed_value(CRef dict, const char *name, CFTypeID kind)
{
	Ref key = dict && CFGetTypeID(dict) == CFDictionaryGetTypeID() ? cfstr(name) : NULL;
	CRef value = key ? CFDictionaryGetValue((Ref)dict, key) : NULL;

	if (key)
		CFRelease(key);
	return value && CFGetTypeID(value) == kind ? value : NULL;
}

static char *dupstr(const char *s)
{
	unsigned long n = strlen(s) + 1;
	char *p = (char *)malloc(n);
	if (p) {
		unsigned long i;
		for (i = 0; i < n; i++)
			p[i] = s[i];
	}
	return p;
}

static int join_path(char *out, unsigned long cap, const char *dir, const char *name)
{
	unsigned long i = 0;
	const char *s = dir;
	while (s && *s && i + 1 < cap)
		out[i++] = *s++;
	if (i > 0 && i + 1 < cap && out[i - 1] != '/')
		out[i++] = '/';
	s = name;
	while (s && *s && i + 1 < cap)
		out[i++] = *s++;
	out[i] = 0;
	return (s && *s) ? 0 : 1;
}

static int ends_with(const char *s, const char *tail)
{
	unsigned long a = strlen(s), b = strlen(tail);
	return a >= b && strcmp(s + a - b, tail) == 0;
}

static void trim_comma(char *tok)
{
	unsigned long n = strlen(tok);
	while (n > 0 && (tok[n - 1] == ' ' || tok[n - 1] == '\t'))
		tok[--n] = 0;
}

static int rank_of(const char *name)
{
	if (!name)
		return 1;
	if (!strcasecmp(name, "Owner"))
		return 0;
	if (!strcasecmp(name, "Default"))
		return 1;
	if (!strcasecmp(name, "Alternate"))
		return 2;
	if (!strcasecmp(name, "None"))
		return 3;
	return 1;
}

static unsigned role_of(const char *name)
{
	if (!name || !strcasecmp(name, "Viewer"))
		return kLSRolesViewer;
	if (!strcasecmp(name, "Editor"))
		return kLSRolesViewer | kLSRolesEditor;
	if (!strcasecmp(name, "Shell"))
		return kLSRolesShell;
	if (!strcasecmp(name, "None"))
		return 0;
	return kLSRolesViewer;
}

/* The mask is a choice of roles: an application that has any of them is an answer. */
static int role_allowed(unsigned have, LSRolesMask want)
{
	return (have & want) != 0;
}

static const struct uti_row *uti_find(const char *id)
{
	int i;
	if (!id)
		return NULL;
	for (i = 0; i < (int)(sizeof(uti_rows) / sizeof(uti_rows[0])); i++)
		if (!strcmp(uti_rows[i].identifier, id))
			return &uti_rows[i];
	return NULL;
}

static int token_in(const char *list, const char *want, int insensitive)
{
	const char *p = list;
	if (!p)
		return 0;
	while (*p) {
		const char *end = p;
		char buf[256];
		unsigned long n;
		while (*end && *end != ',')
			end++;
		for (n = 0; n < sizeof(buf) - 1 && p[n] && p[n] != ','; n++)
			buf[n] = p[n];
		buf[n] = 0;
		trim_comma(buf);
		if (insensitive ? !strcasecmp(buf, want) : !strcmp(buf, want))
			return 1;
		p = *end ? end + 1 : end;
	}
	return 0;
}

static int uti_conforms_id(const char *id, const char *ancestor, int depth)
{
	const struct uti_row *row;
	const char *p;
	if (!id || !ancestor || depth > 16)
		return 0;
	if (!strcmp(id, ancestor))
		return 1;
	row = uti_find(id);
	if (!row || !row->conforms || !*row->conforms)
		return 0;
	p = row->conforms;
	while (*p) {
		char buf[256];
		unsigned long n = 0;
		while (p[n] && p[n] != ',' && n < sizeof(buf) - 1) {
			buf[n] = p[n];
			n++;
		}
		buf[n] = 0;
		trim_comma(buf);
		if (uti_conforms_id(buf, ancestor, depth + 1))
			return 1;
		p += n;
		if (*p == ',')
			p++;
	}
	return 0;
}

static const char *uti_for_extension(const char *ext)
{
	int i;
	if (!ext || !*ext)
		return "public.data";
	for (i = 0; i < (int)(sizeof(uti_rows) / sizeof(uti_rows[0])); i++)
		if (token_in(uti_rows[i].extensions, ext, 1))
			return uti_rows[i].identifier;
	return "public.data";
}

static const char *extension_of(const char *path)
{
	const char *name = path, *dot = NULL, *s;

	for (s = path; *s; s++)
		if (*s == '/' && s[1])
			name = s + 1;
	for (s = name; *s; s++)
		if (*s == '.' && s != name)
			dot = s + 1;
	return dot && *dot ? dot : NULL;
}

/* Another process may have changed the choice since this one read it: drop the cache, read the disk. */
static Ref prefs_handlers(Ref key, Ref domain)
{
	if (!key || !domain)
		return NULL;
	CFPreferencesAppSynchronize(domain);
	return CFPreferencesCopyAppValue(key, domain);
}

/* The user's default for a content type or scheme, from the LSHandlers preference array. */
static char *prefs_selected(const char *key_name, const char *value)
{
	Ref domain = cfstr(PREFS_DOMAIN);
	Ref key = cfstr(PREFS_KEY);
	Ref arr = prefs_handlers(key, domain);
	char *chosen = NULL;
	if (arr && CFGetTypeID(arr) == CFArrayGetTypeID()) {
		CFIndex i, n = CFArrayGetCount(arr);
		for (i = 0; i < n && !chosen; i++) {
			Ref entry = (Ref)CFArrayGetValueAtIndex(arr, i);
			CRef match, handler;
			char *mv;
			if (!entry || CFGetTypeID(entry) != CFDictionaryGetTypeID())
				continue;
			match = typed_value(entry, key_name, CFStringGetTypeID());
			mv = cstr(match);
			if (mv && !strcasecmp(mv, value)) {
				CRef h = NULL;
				/* handler may be a string or an array of strings */
				handler = typed_value(entry, PREFS_HANDLER_KEY, CFStringGetTypeID());
				if (!handler)
					handler = typed_value(entry, PREFS_HANDLER_KEY, CFArrayGetTypeID());
				if (handler)
					h = handler;
				if (h) {
					if (CFGetTypeID(h) == CFStringGetTypeID())
						chosen = cstr(h);
					else if (CFGetTypeID(h) == CFArrayGetTypeID()) {
						CFIndex j, m = CFArrayGetCount((Ref)h);
						for (j = 0; j < m && !chosen; j++)
							chosen = cstr(CFArrayGetValueAtIndex((Ref)h, j));
					}
				}
			}
			if (mv)
				free(mv);
		}
		CFRelease(arr);
	}
	if (domain)
		CFRelease(domain);
	if (key)
		CFRelease(key);
	return chosen;
}

static void add_doc(struct app_rec *app, const char *declared, int is_extension, int rank, unsigned role)
{
	struct doc_rec *d;
	if (rank == 3 || !declared || !*declared)
		return;
	d = (struct doc_rec *)malloc(sizeof(*d) * (unsigned long)(app->ndocs + 1));
	if (!d)
		return;
	if (app->docs) {
		int i;
		for (i = 0; i < app->ndocs; i++)
			d[i] = app->docs[i];
		free(app->docs);
	}
	d[app->ndocs].declared = dupstr(declared);
	d[app->ndocs].is_extension = is_extension;
	d[app->ndocs].rank = rank;
	d[app->ndocs].role = role;
	app->docs = d;
	app->ndocs++;
}

static void add_scheme(struct app_rec *app, const char *scheme)
{
	char **s;
	int i;
	if (!scheme || !*scheme)
		return;
	for (i = 0; i < app->nschemes; i++)
		if (!strcasecmp(app->schemes[i], scheme))
			return;
	s = (char **)malloc(sizeof(char *) * (unsigned long)(app->nschemes + 1));
	if (!s)
		return;
	for (i = 0; i < app->nschemes; i++)
		s[i] = app->schemes[i];
	if (app->schemes)
		free(app->schemes);
	s[app->nschemes++] = dupstr(scheme);
	app->schemes = s;
}

static void read_array_strings(Ref dict, const char *key, struct app_rec *app, int is_extension, int rank, unsigned role)
{
	CRef arr = typed_value(dict, key, CFArrayGetTypeID());
	CFIndex i, n;
	if (!arr)
		return;
	n = CFArrayGetCount((Ref)arr);
	for (i = 0; i < n; i++) {
		Ref item = (Ref)CFArrayGetValueAtIndex((Ref)arr, i);
		char *v;
		if (!item || CFGetTypeID(item) != CFStringGetTypeID())
			continue;
		v = cstr(item);
		if (v) {
			if (is_extension == 2)
				add_scheme(app, v);
			else
				add_doc(app, v, is_extension, rank, role);
			free(v);
		}
	}
}

static void load_app(const char *path, struct apps *list)
{
	char plist[MAX_PATH];
	Ref url = NULL, data = NULL, pl = NULL;
	Ref dict;
	char *bid;
	struct app_rec *app;
	int i;
	if (!join_path(plist, sizeof(plist), path, "Contents/Info.plist"))
		return;
	for (i = 0; i < list->count; i++)
		if (!strcmp(list->items[i].path, path))
			return;
	if (list->count == list->cap) {
		int nc = list->cap ? list->cap * 2 : 16;
		struct app_rec *a = (struct app_rec *)malloc(sizeof(*a) * (unsigned long)nc);
		if (!a)
			return;
		for (i = 0; i < list->count; i++)
			a[i] = list->items[i];
		if (list->items)
			free(list->items);
		list->items = a;
		list->cap = nc;
	}
	app = &list->items[list->count];
	app->path = dupstr(path);
	app->bundle_id = NULL;
	app->docs = NULL;
	app->ndocs = 0;
	app->schemes = NULL;
	app->nschemes = 0;
	if (!app->path)
		return;
	list->count++;

	url = CFURLCreateFromFileSystemRepresentation(NULL, (const unsigned char *)plist, strlen(plist), 0);
	if (!url || !CFURLCreateDataAndPropertiesFromResource(NULL, url, &data, NULL, NULL, NULL) || !data)
		goto done;
	pl = CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
	if (!pl || CFGetTypeID(pl) != CFDictionaryGetTypeID())
		goto done;
	dict = (Ref)pl;
	bid = cstr(typed_value(dict, "CFBundleIdentifier", CFStringGetTypeID()));
	if (bid) {
		app->bundle_id = bid;
	} else {
		const char *tail = path;
		const char *s = path;
		while (*s)
			if (*s++ == '/')
				tail = s;
		app->bundle_id = dupstr(tail);
	}
	{
		CRef types = typed_value(dict, "CFBundleDocumentTypes", CFArrayGetTypeID());
		CFIndex j, n = types ? CFArrayGetCount((Ref)types) : 0;
		for (j = 0; j < n; j++) {
			Ref item = (Ref)CFArrayGetValueAtIndex((Ref)types, j);
			char *role, *rank;
			unsigned r;
			int k;
			if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID())
				continue;
			role = cstr(typed_value(item, "CFBundleTypeRole", CFStringGetTypeID()));
			rank = cstr(typed_value(item, "LSHandlerRank", CFStringGetTypeID()));
			r = role_of(role);
			k = rank_of(rank);
			read_array_strings(item, "LSItemContentTypes", app, 0, k, r);
			read_array_strings(item, "CFBundleTypeExtensions", app, 1, k, r);
			if (role)
				free(role);
			if (rank)
				free(rank);
		}
	}
	{
		CRef types = typed_value(dict, "CFBundleURLTypes", CFArrayGetTypeID());
		CFIndex j, n = types ? CFArrayGetCount((Ref)types) : 0;
		for (j = 0; j < n; j++) {
			Ref item = (Ref)CFArrayGetValueAtIndex((Ref)types, j);
			if (!item || CFGetTypeID(item) != CFDictionaryGetTypeID())
				continue;
			read_array_strings(item, "CFBundleURLSchemes", app, 2, 1, kLSRolesAll);
		}
	}
done:
	if (url)
		CFRelease(url);
	if (data)
		CFRelease(data);
	if (pl)
		CFRelease(pl);
}

/* The bundles of a directory and of the directories in it, depth levels down; a bundle is never entered. */
static void scan_dir(const char *dir, int depth, struct apps *list)
{
	void *d = opendir$INODE64(dir);
	struct ls_dirent *e;
	char full[MAX_PATH];

	if (!d)
		return;
	while ((e = (struct ls_dirent *)readdir$INODE64(d)) != NULL) {
		if (e->d_name[0] == '.' || !join_path(full, sizeof(full), dir, e->d_name))
			continue;
		if (ends_with(e->d_name, ".app"))
			load_app(full, list);
		else if (depth > 0)
			scan_dir(full, depth - 1, list);
	}
	closedir(d);
}

static void scan_apps(struct apps *list)
{
	const char *home = getenv("HOME");
	char own[MAX_PATH];

	list->items = NULL;
	list->count = 0;
	list->cap = 0;
	scan_dir("/Applications", 1, list);
	scan_dir("/System/Applications", 1, list);
	if (home && *home && join_path(own, sizeof(own), home, "Applications"))
		scan_dir(own, 1, list);
}

static void free_apps(struct apps *list)
{
	int i;
	for (i = 0; i < list->count; i++) {
		struct app_rec *a = &list->items[i];
		free(a->path);
		free(a->bundle_id);
		int j;
		for (j = 0; j < a->ndocs; j++)
			free(a->docs[j].declared);
		free(a->docs);
		for (j = 0; j < a->nschemes; j++)
			free(a->schemes[j]);
		free(a->schemes);
	}
	free(list->items);
	list->items = NULL;
	list->count = 0;
	list->cap = 0;
}

struct candidate {
	struct app_rec *app;
	int exact;
	int rank;
	int selected;
};

static int better(const struct candidate *a, const struct candidate *b)
{
	if (a->selected != b->selected)
		return a->selected < b->selected;
	if (a->exact != b->exact)
		return a->exact < b->exact;
	if (a->rank != b->rank)
		return a->rank < b->rank;
	return strcmp(a->app->path, b->app->path) < 0;
}

static void sort_candidates(struct candidate *c, int n)
{
	int i;
	for (i = 1; i < n; i++) {
		struct candidate key = c[i];
		int j = i - 1;
		while (j >= 0 && better(&key, &c[j])) {
			c[j + 1] = c[j];
			j--;
		}
		c[j + 1] = key;
	}
}

/* How closely an application names a file: 0 its type or extension, 1 a parent type, 2 any file ("*"), 3 not at all. */
static int closeness(const struct doc_rec *d, const char *type, const char *ext)
{
	const struct uti_row *row;

	if (!d->is_extension)
		return !strcmp(d->declared, type) ? 0 : uti_conforms_id(type, d->declared, 0) ? 1 : 3;
	if (!strcmp(d->declared, "*"))
		return ext && strcmp(type, "public.folder") ? 2 : 3;
	if (ext && !strcasecmp(d->declared, ext))
		return 0;
	row = uti_find(type);
	return row && token_in(row->extensions, d->declared, 1) ? 0 : 3;
}

static int match_type(const struct app_rec *app, const char *type, const char *ext,
                      LSRolesMask roleMask, int *exact, int *rank)
{
	int i, best_exact = 3, best_rank = 3;

	for (i = 0; i < app->ndocs; i++) {
		const struct doc_rec *d = &app->docs[i];
		int ex = role_allowed(d->role, roleMask) ? closeness(d, type, ext) : 3;

		if (ex < best_exact || (ex < 3 && ex == best_exact && d->rank < best_rank)) {
			best_exact = ex;
			best_rank = d->rank;
		}
	}
	*exact = best_exact;
	*rank = best_rank;
	return best_exact < 3;
}

static Ref url_for_path(const char *path, Boolean isDirectory)
{
	return CFURLCreateFromFileSystemRepresentation(NULL, (const unsigned char *)path, strlen(path), isDirectory);
}

static Ref copy_apps_as_urls(const struct candidate *cand, int n)
{
	Ref arr = CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
	int i;
	if (!arr)
		return NULL;
	for (i = 0; i < n; i++) {
		Ref u = url_for_path(cand[i].app->path, 1);
		if (u) {
			CFArrayAppendValue(arr, u);
			CFRelease(u);
		}
	}
	if (!CFArrayGetCount(arr)) {
		CFRelease(arr);
		return NULL;
	}
	return arr;
}

static Ref copy_apps_as_ids(const struct candidate *cand, int n)
{
	Ref arr = CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
	int i;
	if (!arr)
		return NULL;
	for (i = 0; i < n; i++) {
		Ref s = cfstr(cand[i].app->bundle_id);
		if (s) {
			CFArrayAppendValue(arr, s);
			CFRelease(s);
		}
	}
	if (!CFArrayGetCount(arr)) {
		CFRelease(arr);
		return NULL;
	}
	return arr;
}

static int collect_type(const char *type, const char *ext, LSRolesMask roleMask,
                        const char *prefKey, struct apps *list,
                        struct candidate **out)
{
	char *selected = prefs_selected(prefKey, type);
	struct candidate *c = (struct candidate *)malloc(sizeof(*c) * (unsigned long)(list->count ? list->count : 1));
	int n = 0, i;
	if (!c) {
		if (selected)
			free(selected);
		return 0;
	}
	for (i = 0; i < list->count; i++) {
		int exact = 0, rank = 0;
		if (!match_type(&list->items[i], type, ext, roleMask, &exact, &rank))
			continue;
		c[n].app = &list->items[i];
		c[n].exact = exact;
		c[n].rank = rank;
		c[n].selected = selected && list->items[i].bundle_id && !strcmp(list->items[i].bundle_id, selected) ? 0 : 1;
		n++;
	}
	if (selected)
		free(selected);
	sort_candidates(c, n);
	*out = c;
	return n;
}

static OSStatus set_pref(const char *key_name, const char *value, const char *bundleID)
{
	Ref domain = cfstr(PREFS_DOMAIN);
	Ref key = cfstr(PREFS_KEY);
	Ref old = prefs_handlers(key, domain);
	Ref arr = old && CFGetTypeID(old) == CFArrayGetTypeID()
		? CFArrayCreateMutableCopy(NULL, 0, old) : CFArrayCreateMutable(NULL, 0, kCFTypeArrayCallBacks);
	Ref matchKey = cfstr(key_name);
	Ref handlerKey = cfstr(PREFS_HANDLER_KEY);
	Ref target = cfstr(value);
	CFIndex i, n;
	OSStatus rc = 0;
	if (!domain || !key || !arr || !matchKey || !handlerKey || !target) {
		rc = -10814;
		goto done;
	}
	n = CFArrayGetCount(arr);
	for (i = 0; i < n; i++) {
		Ref entry = (Ref)CFArrayGetValueAtIndex(arr, i);
		CRef v = entry && CFGetTypeID(entry) == CFDictionaryGetTypeID()
			? typed_value(entry, key_name, CFStringGetTypeID()) : NULL;
		if (v && !CFStringCompare((Ref)v, target, kCFStringCompareCaseInsensitive))
			break;
	}
	if (!bundleID) {
		if (i < n)
			CFArrayRemoveValueAtIndex(arr, i);
	} else {
		Ref handler = cfstr(bundleID);
		if (i < n) {
			Ref entry = (Ref)CFArrayGetValueAtIndex(arr, i);
			Ref entry_copy = (entry && CFGetTypeID(entry) == CFDictionaryGetTypeID())
				? CFDictionaryCreateMutableCopy(NULL, 0, entry) : CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
			if (entry_copy) {
				CFDictionarySetValue((Ref)entry_copy, matchKey, target);
				CFDictionarySetValue((Ref)entry_copy, handlerKey, handler);
				CFArraySetValueAtIndex(arr, i, entry_copy);
				CFRelease(entry_copy);
			}
		} else {
			Ref entry = CFDictionaryCreateMutable(NULL, 0, kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks);
			CFDictionarySetValue(entry, matchKey, target);
			CFDictionarySetValue(entry, handlerKey, handler);
			CFArrayAppendValue(arr, entry);
			CFRelease(entry);
		}
		if (handler)
			CFRelease(handler);
	}
	CFPreferencesSetAppValue(key, arr, domain);
	if (!CFPreferencesAppSynchronize(domain))
		rc = -10814;
done:
	if (matchKey)
		CFRelease(matchKey);
	if (handlerKey)
		CFRelease(handlerKey);
	if (target)
		CFRelease(target);
	if (arr)
		CFRelease(arr);
	if (old)
		CFRelease(old);
	if (domain)
		CFRelease(domain);
	if (key)
		CFRelease(key);
	return rc;
}

static void set_error(CFErrorRef *outError, OSStatus code)
{
	if (outError)
		*outError = (CFErrorRef)CFErrorCreate(NULL, kCFErrorDomainOSStatus, code, NULL);
}

static void type_from_url(CRef url, char *type, char *ext, char *scheme)
{
	unsigned char path[MAX_PATH];
	const char *dot, *uti;
	unsigned long i;
	void *d;
	*type = 0;
	*ext = 0;
	*scheme = 0;
	if (!url)
		return;
	/* read the scheme first: a non-file URL is routed by scheme, not by a file path */
	{
		Ref sc = CFURLCopyScheme(url);
		char *s = cstr(sc);
		if (sc)
			CFRelease(sc);
		if (s) {
			unsigned long j;
			for (j = 0; s[j] && j < 63; j++)
				scheme[j] = s[j];
			scheme[j] = 0;
			free(s);
		}
	}
	if (scheme[0] && strcasecmp(scheme, "file"))
		return;
	if (!CFURLGetFileSystemRepresentation(url, 1, path, MAX_PATH - 1))
		return;
	path[MAX_PATH - 1] = 0;
	dot = extension_of((const char *)path);
	for (i = 0; dot && dot[i] && i < 63; i++)
		ext[i] = dot[i] >= 'A' && dot[i] <= 'Z' ? (char)(dot[i] - 'A' + 'a') : dot[i];
	ext[i] = 0;
	uti = uti_for_extension(ext);
	/* a directory whose name says nothing known, with a dot in it or without, is a folder */
	if (!strcmp(uti, "public.data") && (d = opendir$INODE64((const char *)path)) != NULL) {
		uti = "public.folder";
		closedir(d);
	}
	for (i = 0; uti[i] && i < 127; i++)
		type[i] = uti[i];
	type[i] = 0;
}

static int collect_scheme(const char *scheme, struct apps *list, struct candidate **out);

CFArrayRef LSCopyApplicationURLsForURL(CFURLRef inURL, LSRolesMask inRoleMask)
{
	struct apps list;
	struct candidate *c = NULL;
	int n;
	Ref result;
	char type[128], ext[64], scheme[64];
	if (!inURL)
		return NULL;
	type_from_url(inURL, type, ext, scheme);
	scan_apps(&list);
	if (scheme[0] && strcasecmp(scheme, "file"))
		n = collect_scheme(scheme, &list, &c);
	else
		n = collect_type(type, ext, inRoleMask, PREFS_CONTENT_KEY, &list, &c);
	result = copy_apps_as_urls(c, n);
	free(c);
	free_apps(&list);
	return (CFArrayRef)result;
}

CFURLRef LSCopyDefaultApplicationURLForURL(CFURLRef inURL, LSRolesMask inRoleMask, CFErrorRef *outError)
{
	struct apps list;
	struct candidate *c = NULL;
	int n;
	Ref arr, result = NULL;
	char type[128], ext[64], scheme[64];
	if (!inURL) {
		set_error(outError, kLSApplicationNotFoundErr);
		return NULL;
	}
	type_from_url(inURL, type, ext, scheme);
	scan_apps(&list);
	if (scheme[0] && strcasecmp(scheme, "file"))
		n = collect_scheme(scheme, &list, &c);
	else
		n = collect_type(type, ext, inRoleMask, PREFS_CONTENT_KEY, &list, &c);
	arr = copy_apps_as_urls(c, n);
	if (arr) {
		result = CFRetain((Ref)CFArrayGetValueAtIndex(arr, 0));
		CFRelease(arr);
	} else {
		set_error(outError, kLSApplicationNotFoundErr);
	}
	free(c);
	free_apps(&list);
	return (CFURLRef)result;
}

CFURLRef LSCopyDefaultApplicationURLForContentType(CFStringRef inContentType, LSRolesMask inRoleMask, CFErrorRef *outError)
{
	char *type = cstr(inContentType);
	struct apps list;
	struct candidate *c = NULL;
	int n;
	Ref arr, result = NULL;
	if (!type) {
		set_error(outError, kLSApplicationNotFoundErr);
		return NULL;
	}
	scan_apps(&list);
	n = collect_type(type, NULL, inRoleMask, PREFS_CONTENT_KEY, &list, &c);
	arr = copy_apps_as_urls(c, n);
	if (arr) {
		result = CFRetain((Ref)CFArrayGetValueAtIndex(arr, 0));
		CFRelease(arr);
	} else {
		set_error(outError, kLSApplicationNotFoundErr);
	}
	free(c);
	free_apps(&list);
	free(type);
	return (CFURLRef)result;
}

CFArrayRef LSCopyApplicationURLsForBundleIdentifier(CFStringRef inBundleIdentifier, CFErrorRef *outError)
{
	char *want = cstr(inBundleIdentifier);
	struct apps list;
	struct candidate *c = NULL;
	int n = 0, i;
	Ref result;
	if (!want) {
		set_error(outError, kLSApplicationNotFoundErr);
		return NULL;
	}
	scan_apps(&list);
	c = (struct candidate *)malloc(sizeof(*c) * (unsigned long)(list.count ? list.count : 1));
	if (c) {
		for (i = 0; i < list.count; i++)
			if (list.items[i].bundle_id && !strcmp(list.items[i].bundle_id, want)) {
				c[n].app = &list.items[i];
				c[n].exact = 0;
				c[n].rank = 0;
				c[n].selected = 0;
				n++;
			}
	}
	result = copy_apps_as_urls(c, n);
	free(c);
	free_apps(&list);
	if (!result)
		set_error(outError, kLSApplicationNotFoundErr);
	free(want);
	return (CFArrayRef)result;
}

CFStringRef LSCopyDefaultRoleHandlerForContentType(CFStringRef inContentType, LSRolesMask inRole)
{
	char *type = cstr(inContentType);
	struct apps list;
	struct candidate *c = NULL;
	int n;
	Ref arr, result = NULL;
	if (!type)
		return NULL;
	scan_apps(&list);
	n = collect_type(type, NULL, inRole, PREFS_CONTENT_KEY, &list, &c);
	arr = copy_apps_as_ids(c, n);
	if (arr) {
		result = CFRetain((Ref)CFArrayGetValueAtIndex(arr, 0));
		CFRelease(arr);
	}
	free(c);
	free_apps(&list);
	free(type);
	return (CFStringRef)result;
}

CFArrayRef LSCopyAllRoleHandlersForContentType(CFStringRef inContentType, LSRolesMask inRole)
{
	char *type = cstr(inContentType);
	struct apps list;
	struct candidate *c = NULL;
	int n;
	Ref result;
	if (!type)
		return NULL;
	scan_apps(&list);
	n = collect_type(type, NULL, inRole, PREFS_CONTENT_KEY, &list, &c);
	result = copy_apps_as_ids(c, n);
	free(c);
	free_apps(&list);
	free(type);
	return (CFArrayRef)result;
}

OSStatus LSSetDefaultRoleHandlerForContentType(CFStringRef inContentType, LSRolesMask inRole, CFStringRef inHandlerBundleID)
{
	char *type = cstr(inContentType);
	char *id = inHandlerBundleID ? cstr(inHandlerBundleID) : NULL;
	OSStatus rc = type ? set_pref(PREFS_CONTENT_KEY, type, id) : kLSApplicationNotFoundErr;
	(void)inRole;
	if (type)
		free(type);
	if (id)
		free(id);
	return rc;
}

static int collect_scheme(const char *scheme, struct apps *list, struct candidate **out)
{
	char *selected = prefs_selected(PREFS_SCHEME_KEY, scheme);
	struct candidate *c = (struct candidate *)malloc(sizeof(*c) * (unsigned long)(list->count ? list->count : 1));
	int n = 0, i;
	if (!c) {
		if (selected)
			free(selected);
		return 0;
	}
	for (i = 0; i < list->count; i++) {
		int j;
		for (j = 0; j < list->items[i].nschemes; j++)
			if (!strcasecmp(list->items[i].schemes[j], scheme))
				break;
		if (j == list->items[i].nschemes)
			continue;
		c[n].app = &list->items[i];
		c[n].exact = 0;
		c[n].rank = 1;
		c[n].selected = selected && list->items[i].bundle_id && !strcmp(list->items[i].bundle_id, selected) ? 0 : 1;
		n++;
	}
	if (selected)
		free(selected);
	sort_candidates(c, n);
	*out = c;
	return n;
}

CFArrayRef LSCopyAllHandlersForURLScheme(CFStringRef inURLScheme)
{
	char *scheme = cstr(inURLScheme);
	struct apps list;
	struct candidate *c = NULL;
	int n;
	Ref result;
	if (!scheme)
		return NULL;
	scan_apps(&list);
	n = collect_scheme(scheme, &list, &c);
	result = copy_apps_as_ids(c, n);
	free(c);
	free_apps(&list);
	free(scheme);
	return result;
}

CFStringRef LSCopyDefaultHandlerForURLScheme(CFStringRef inURLScheme)
{
	char *scheme = cstr(inURLScheme);
	struct apps list;
	struct candidate *c = NULL;
	int n;
	Ref arr, result = NULL;
	if (!scheme)
		return NULL;
	scan_apps(&list);
	n = collect_scheme(scheme, &list, &c);
	arr = copy_apps_as_ids(c, n);
	if (arr) {
		result = CFRetain((Ref)CFArrayGetValueAtIndex(arr, 0));
		CFRelease(arr);
	}
	free(c);
	free_apps(&list);
	free(scheme);
	return (CFStringRef)result;
}

OSStatus LSSetDefaultHandlerForURLScheme(CFStringRef inURLScheme, CFStringRef inHandlerBundleID)
{
	char *scheme = cstr(inURLScheme);
	char *id = inHandlerBundleID ? cstr(inHandlerBundleID) : NULL;
	OSStatus rc = scheme ? set_pref(PREFS_SCHEME_KEY, scheme, id) : kLSApplicationNotFoundErr;
	if (scheme)
		free(scheme);
	if (id)
		free(id);
	return rc;
}

Boolean UTTypeConformsTo(CFStringRef inUTI, CFStringRef inConformsToUTI)
{
	char *a = cstr(inUTI), *b = cstr(inConformsToUTI);
	Boolean ok = a && b ? uti_conforms_id(a, b, 0) : 0;
	if (a)
		free(a);
	if (b)
		free(b);
	return ok;
}

Boolean UTTypeEqual(CFStringRef inUTI1, CFStringRef inUTI2)
{
	char *a = cstr(inUTI1), *b = cstr(inUTI2);
	Boolean ok = a && b && !strcmp(a, b);
	if (a)
		free(a);
	if (b)
		free(b);
	return ok;
}

CFStringRef UTTypeCreatePreferredIdentifierForTag(CFStringRef inTagClass, CFStringRef inTag, CFStringRef inConformingToUTI)
{
	char *cls = cstr(inTagClass), *tag = cstr(inTag), *conf = cstr(inConformingToUTI);
	int mime = cls && !strcmp(cls, "public.mime-type");
	CFStringRef result = NULL;
	int i;
	if (cls && tag && (!strcmp(cls, "public.filename-extension") || mime)) {
		for (i = 0; i < (int)(sizeof(uti_rows) / sizeof(uti_rows[0])); i++) {
			if (conf && !uti_conforms_id(uti_rows[i].identifier, conf, 0))
				continue;
			if (token_in(mime ? uti_rows[i].mimes : uti_rows[i].extensions, tag, 1)) {
				result = (CFStringRef)cfstr(uti_rows[i].identifier);
				break;
			}
		}
	}
	if (cls)
		free(cls);
	if (tag)
		free(tag);
	if (conf)
		free(conf);
	return result;
}

CFStringRef UTTypeCopyPreferredTagWithClass(CFStringRef inUTI, CFStringRef inTagClass)
{
	char *id = cstr(inUTI), *cls = cstr(inTagClass);
	const struct uti_row *row = uti_find(id);
	const char *list = NULL;
	CFStringRef result = NULL;
	if (row && cls) {
		if (!strcmp(cls, "public.filename-extension"))
			list = row->extensions;
		else if (!strcmp(cls, "public.mime-type"))
			list = row->mimes;
	}
	if (list && *list) {
		char buf[256];
		unsigned long n = 0;
		while (list[n] && list[n] != ',' && n < sizeof(buf) - 1) {
			buf[n] = list[n];
			n++;
		}
		buf[n] = 0;
		trim_comma(buf);
		if (*buf)
			result = (CFStringRef)cfstr(buf);
	}
	if (id)
		free(id);
	if (cls)
		free(cls);
	return result;
}
