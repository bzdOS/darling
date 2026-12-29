/* launch-services-probe.c - the "Open With" functions answer from .app bundles and saved choices.
 *
 * START_AI_HEADER
 * MODULE: tests/src/launch-services-probe.c
 * PURPOSE: LSCopyApplicationURLsForURL, LSCopyDefaultApplicationURLForURL, LSCopyDefaultApplicationURLForContentType,
 *   LSCopyApplicationURLsForBundleIdentifier, the role-handler and URL-scheme calls, and the UTType tag/conformance
 *   calls live in CoreServices and order real .app bundles by exactness, handler rank, the user's choice and path.
 * INTERFACE: sh build-freebsd/guest-probe.sh launch-services-probe 90
 *   LS <case> ok|FAIL ...
 *   PROBE-OK launch-services-probe: N cases
 *   PROBE-FAIL launch-services-probe: F of N cases failed
 * END_AI_HEADER */
#include <dlfcn.h>
#if __has_include(<mach-o/dyld.h>)
#include <mach-o/dyld.h>
#else
static inline int _NSGetExecutablePath(char *buf, uint32_t *bufsize) { (void)buf; (void)bufsize; return -1; }
#endif
#include <dirent.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdint.h>
extern int _NSGetExecutablePath(char *buf, uint32_t *bufsize);

typedef void *Ref;
typedef const void *CRef;
typedef unsigned char Boolean;
typedef long CFIndex;
typedef unsigned long CFStringEncoding;
typedef unsigned int LSRolesMask;
typedef int OSStatus;
typedef const struct __CFString *CFStringRef;
typedef const struct __CFURL *CFURLRef;
typedef const struct __CFArray *CFArrayRef;
typedef const struct __CFError *CFErrorRef;

#define kCFStringEncodingUTF8 0x08000100UL
#define kLSRolesViewer 0x00000002U
#define kLSRolesEditor 0x00000004U
#define kLSRolesAll 0xFFFFFFFFU
#define kLSApplicationNotFoundErr (-10814)
#define HOME_MAX 1024

static int cases, failed;
static char home[HOME_MAX];

static void *f_cf, *f_cs;
static Ref (*f_new_str)(Ref, const char *, CFStringEncoding);
static Boolean (*f_get_str)(CRef, char *, CFIndex, CFStringEncoding);
static CFIndex (*f_arr_count)(CRef);
static CRef (*f_arr_at)(CRef, CFIndex);
static void (*f_release)(CRef);
static CFIndex (*f_retain_count)(CRef);
static long (*f_err_code)(CRef);
static CRef (*f_err_domain)(CRef);
static Boolean (*f_url_path)(CRef, Boolean, unsigned char *, CFIndex);

static CFArrayRef (*f_urls_for_url)(CFURLRef, LSRolesMask);
static CFURLRef (*f_default_for_url)(CFURLRef, LSRolesMask, CFErrorRef *);
static CFURLRef (*f_default_for_type)(CFStringRef, LSRolesMask, CFErrorRef *);
static CFArrayRef (*f_urls_for_bid)(CFStringRef, CFErrorRef *);
static CFStringRef (*f_default_role)(CFStringRef, LSRolesMask);
static CFArrayRef (*f_all_roles)(CFStringRef, LSRolesMask);
static OSStatus (*f_set_role)(CFStringRef, LSRolesMask, CFStringRef);
static CFStringRef (*f_default_scheme)(CFStringRef);
static CFArrayRef (*f_all_schemes)(CFStringRef);
static OSStatus (*f_set_scheme)(CFStringRef, CFStringRef);
static Boolean (*f_conforms)(CFStringRef, CFStringRef);
static CFStringRef (*f_preferred_id)(CFStringRef, CFStringRef, CFStringRef);
static CFStringRef (*f_preferred_tag)(CFStringRef, CFStringRef);

#define LOAD(lib, ptr, name) do { ptr = dlsym(lib, name); } while (0)

static void report(const char *name, int ok, const char *fmt, ...)
{
	va_list ap;
	cases++;
	failed += !ok;
	printf("LS %s %s: ", name, ok ? "ok" : "FAIL");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	fflush(stdout);
}

static void setup_symbols(void)
{
	f_cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
	f_cs = dlopen("/System/Library/Frameworks/CoreServices.framework/Versions/A/CoreServices", RTLD_NOW | RTLD_GLOBAL);
	if (!f_cf || !f_cs)
		return;
	LOAD(f_cf, f_new_str, "CFStringCreateWithCString");
	LOAD(f_cf, f_get_str, "CFStringGetCString");
	LOAD(f_cf, f_arr_count, "CFArrayGetCount");
	LOAD(f_cf, f_arr_at, "CFArrayGetValueAtIndex");
	LOAD(f_cf, f_release, "CFRelease");
	LOAD(f_cf, f_retain_count, "CFGetRetainCount");
	LOAD(f_cf, f_err_code, "CFErrorGetCode");
	LOAD(f_cf, f_err_domain, "CFErrorGetDomain");
	LOAD(f_cf, f_url_path, "CFURLGetFileSystemRepresentation");
	LOAD(f_cs, f_urls_for_url, "LSCopyApplicationURLsForURL");
	LOAD(f_cs, f_default_for_url, "LSCopyDefaultApplicationURLForURL");
	LOAD(f_cs, f_default_for_type, "LSCopyDefaultApplicationURLForContentType");
	LOAD(f_cs, f_urls_for_bid, "LSCopyApplicationURLsForBundleIdentifier");
	LOAD(f_cs, f_default_role, "LSCopyDefaultRoleHandlerForContentType");
	LOAD(f_cs, f_all_roles, "LSCopyAllRoleHandlersForContentType");
	LOAD(f_cs, f_set_role, "LSSetDefaultRoleHandlerForContentType");
	LOAD(f_cs, f_default_scheme, "LSCopyDefaultHandlerForURLScheme");
	LOAD(f_cs, f_all_schemes, "LSCopyAllHandlersForURLScheme");
	LOAD(f_cs, f_set_scheme, "LSSetDefaultHandlerForURLScheme");
	LOAD(f_cs, f_conforms, "UTTypeConformsTo");
	LOAD(f_cs, f_preferred_id, "UTTypeCreatePreferredIdentifierForTag");
	LOAD(f_cs, f_preferred_tag, "UTTypeCopyPreferredTagWithClass");
}

static char *str_of(CRef s)
{
	/* several answers go into one line of the report, so each call has its own buffer */
	static char bufs[4][512];
	static int turn;
	char *buf = bufs[turn++ % 4];
	buf[0] = 0;
	if (s && f_get_str)
		f_get_str(s, buf, sizeof(bufs[0]) - 1, kCFStringEncodingUTF8);
	return buf;
}

static char *path_of(CRef url)
{
	static unsigned char bufs[4][1024];
	static int turn;
	unsigned char *buf = bufs[turn++ % 4];
	buf[0] = 0;
	if (url && f_url_path)
		f_url_path(url, 1, buf, sizeof(bufs[0]) - 1);
	return (char *)buf;
}

static CRef first_of(CRef arr)
{
	if (!arr || !f_arr_count || !f_arr_at || f_arr_count(arr) < 1)
		return NULL;
	return f_arr_at(arr, 0);
}

static CFStringRef mkstr(const char *s)
{
	return f_new_str ? (CFStringRef)f_new_str(NULL, s, kCFStringEncodingUTF8) : NULL;
}

static void put_path(char *dst, unsigned long cap, const char *a, const char *b)
{
	snprintf(dst, cap, "%s/%s", a, b);
}

static void mkdirs(const char *path)
{
	char tmp[HOME_MAX];
	char *p;
	strncpy(tmp, path, sizeof(tmp) - 1);
	tmp[sizeof(tmp) - 1] = 0;
	for (p = tmp + 1; *p; p++)
		if (*p == '/') {
			*p = 0;
			mkdir(tmp, 0755);
			*p = '/';
		}
	mkdir(tmp, 0755);
}

static void write_app(const char *name, const char *bid, const char *doc_types, const char *url_types)
{
	char app[HOME_MAX], dir[HOME_MAX], plist[HOME_MAX];
	FILE *f;
	put_path(app, sizeof(app), home, "Applications");
	put_path(dir, sizeof(dir), app, name);
	put_path(dir, sizeof(dir), dir, "Contents");
	mkdirs(dir);
	put_path(plist, sizeof(plist), dir, "Info.plist");
	f = fopen(plist, "w");
	if (!f)
		return;
	fprintf(f, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
	fprintf(f, "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n");
	fprintf(f, "<plist version=\"1.0\"><dict>\n");
	fprintf(f, "<key>CFBundleIdentifier</key><string>%s</string>\n", bid);
	if (doc_types) {
		fprintf(f, "<key>CFBundleDocumentTypes</key><array><dict>\n%s\n</dict></array>\n", doc_types);
	}
	if (url_types) {
		fprintf(f, "<key>CFBundleURLTypes</key><array><dict>\n%s\n</dict></array>\n", url_types);
	}
	fprintf(f, "</dict></plist>\n");
	fclose(f);
}

static void write_raw_plist(const char *name, const char *body)
{
	char app[HOME_MAX], dir[HOME_MAX], plist[HOME_MAX];
	FILE *f;
	put_path(app, sizeof(app), home, "Applications");
	put_path(dir, sizeof(dir), app, name);
	put_path(dir, sizeof(dir), dir, "Contents");
	mkdirs(dir);
	put_path(plist, sizeof(plist), dir, "Info.plist");
	f = fopen(plist, "w");
	if (!f)
		return;
	fputs(body, f);
	fclose(f);
}

static void remove_tree(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *e;
	if (d) {
		while ((e = readdir(d)) != NULL) {
			char child[HOME_MAX];
			struct stat st;
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;
			put_path(child, sizeof(child), path, e->d_name);
			if (!lstat(child, &st) && S_ISDIR(st.st_mode))
				remove_tree(child);
			else
				unlink(child);
		}
		closedir(d);
	}
	rmdir(path);
}

static const char *doc_xml(const char *uti, const char *rank, const char *role)
{
	static char xml[512];
	snprintf(xml, sizeof(xml),
	         "<key>LSItemContentTypes</key><array><string>%s</string></array>"
	         "<key>LSHandlerRank</key><string>%s</string>"
	         "<key>CFBundleTypeRole</key><string>%s</string>",
	         uti, rank, role);
	return xml;
}

static int contains(const char *hay, const char *needle)
{
	return hay && strstr(hay, needle) != NULL;
}

static int str_eq(CRef s, const char *want)
{
	return s && !strcmp(str_of(s), want);
}

static void clean_apps(void)
{
	char apps[HOME_MAX];
	put_path(apps, sizeof(apps), home, "Applications");
	remove_tree(apps);
	mkdirs(apps);
}

static Ref (*g_make_url)(Ref, const unsigned char *, CFIndex, Boolean);

static CFURLRef file_url(const char *path, Boolean dir)
{
	if (!g_make_url)
		LOAD(f_cf, g_make_url, "CFURLCreateFromFileSystemRepresentation");
	return g_make_url ? (CFURLRef)g_make_url(NULL, (const unsigned char *)path, strlen(path), dir) : NULL;
}

static int check_no_app(void)
{
	CFStringRef type = mkstr("public.png");
	CFURLRef url = NULL;
	CFArrayRef arr;
	CFErrorRef err = NULL;
	char path[HOME_MAX];
	CFIndex code = 0;
	Boolean ready = f_urls_for_url && f_default_for_url && f_default_for_type && f_err_code && f_err_domain;
	if (!ready) {
		report("no-app", 0, "symbol missing");
		if (type) f_release(type);
		return 0;
	}
	clean_apps();
	put_path(path, sizeof(path), home, "Applications/empty.png");
	url = file_url(path, 0);
	arr = f_urls_for_url(url, kLSRolesAll);
	err = NULL;
	{
		CFURLRef def = f_default_for_url(url, kLSRolesAll, &err);
		code = err ? f_err_code(err) : 0;
		{
			int ok = !arr && !def && err && code == kLSApplicationNotFoundErr &&
			         !strcmp(str_of(f_err_domain(err)), "NSOSStatusErrorDomain");
			report("no-app", ok, "urls=%p default=%p error=%ld domain=%s",
			       (void *)arr, (void *)def, (long)code, err ? str_of(f_err_domain(err)) : "none");
			if (def)
				f_release(def);
		}
		if (err)
			f_release(err);
	}
	/* outError may be NULL */
	{
		CFURLRef def = f_default_for_type(type, kLSRolesAll, NULL);
		report("no-app-null-error", !def, "default=%p", (void *)def);
		if (def)
			f_release(def);
	}
	if (arr)
		f_release(arr);
	if (url)
		f_release(url);
	if (type)
		f_release(type);
	return 1;
}

static int check_ranking(void)
{
	CFStringRef png = mkstr("public.png");
	CFStringRef txt = mkstr("public.plain-text");
	char path[HOME_MAX];
	CFURLRef url;
	CFArrayRef arr;
	CFURLRef def;
	int ok;
	if (!f_urls_for_url || !f_default_for_url || !f_default_for_type || !f_retain_count) {
		report("ranking", 0, "symbol missing");
		if (png) f_release(png);
		if (txt) f_release(txt);
		return 0;
	}
	clean_apps();
	write_app("exact/Exact.app", "com.test.exact", doc_xml("public.png", "Default", "Viewer"), NULL);
	write_app("exact/Parent.app", "com.test.parent", doc_xml("public.image", "Alternate", "Viewer"), NULL);
	put_path(path, sizeof(path), home, "Applications/exact/Parent.app/Contents/foo.png");
	url = file_url(path, 0);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	arr = f_urls_for_url(url, kLSRolesViewer);
	ok = def && arr && f_arr_count(arr) == 2 &&
	     contains(path_of(def), "Exact.app") && contains(path_of(first_of(arr)), "Exact.app") &&
	     f_retain_count(def) == 1 && f_retain_count(arr) == 1;
	report("exact-before-parent", ok, "default=%s count=%ld rc=%ld",
	       path_of(def), arr ? (long)f_arr_count(arr) : -1L, def ? (long)f_retain_count(def) : -1L);
	if (def) f_release(def);
	if (arr) f_release(arr);
	if (url) f_release(url);

	clean_apps();
	write_app("owner/Alt.app", "com.test.alt", doc_xml("public.image", "Alternate", "Viewer"), NULL);
	write_app("owner/Owner.app", "com.test.owner", doc_xml("public.image", "Owner", "Viewer"), NULL);
	put_path(path, sizeof(path), home, "Applications/owner/Alt.app/Contents/bar.png");
	url = file_url(path, 0);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	arr = f_urls_for_url(url, kLSRolesViewer);
	ok = def && arr && f_arr_count(arr) == 2 &&
	     contains(path_of(def), "Owner.app") && contains(path_of(first_of(arr)), "Owner.app");
	report("owner-before-alternate", ok, "default=%s count=%ld",
	       path_of(def), arr ? (long)f_arr_count(arr) : -1L);
	if (def) f_release(def);
	if (arr) f_release(arr);
	if (url) f_release(url);

	clean_apps();
	write_app("none/None.app", "com.test.none", doc_xml("public.png", "None", "Viewer"), NULL);
	write_app("none/Viewer.app", "com.test.viewer", doc_xml("public.png", "Alternate", "Viewer"), NULL);
	put_path(path, sizeof(path), home, "Applications/none/None.app/Contents/pic.png");
	url = file_url(path, 0);
	arr = f_urls_for_url(url, kLSRolesViewer);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	ok = arr && f_arr_count(arr) == 1 && contains(path_of(first_of(arr)), "Viewer.app") &&
	     def && contains(path_of(def), "Viewer.app");
	report("none-not-offered", ok, "count=%ld default=%s",
	       arr ? (long)f_arr_count(arr) : -1L, path_of(def));
	if (def) f_release(def);
	if (arr) f_release(arr);
	if (url) f_release(url);

	clean_apps();
	write_app("role/Editor.app", "com.test.editor", doc_xml("public.png", "Default", "Editor"), NULL);
	write_app("role/OnlyViewer.app", "com.test.onlyviewer", doc_xml("public.plain-text", "Default", "Viewer"), NULL);
	def = f_default_for_type(png, kLSRolesViewer, NULL);
	{
		CFURLRef def2 = f_default_for_type(png, kLSRolesEditor, NULL);
		CFURLRef def3 = f_default_for_type(txt, kLSRolesEditor, NULL);
		CFURLRef both = f_default_for_type(txt, kLSRolesViewer | kLSRolesEditor, NULL);
		ok = def && contains(path_of(def), "Editor.app") && def2 && contains(path_of(def2), "Editor.app") && !def3;
		report("editor-role", ok, "viewer=%s editor=%s txt-editor=%p",
		       path_of(def), path_of(def2), (void *)def3);
		if (def2) f_release(def2);
		if (def3) f_release(def3);
		report("viewer-or-editor", both && contains(path_of(both), "OnlyViewer.app"), "default=%s", path_of(both));
		if (both) f_release(both);
	}
	if (def) f_release(def);
	if (png) f_release(png);
	if (txt) f_release(txt);
	return 1;
}

static int check_types(void)
{
	char path[HOME_MAX], file[HOME_MAX];
	CFURLRef url;
	CFURLRef def;
	if (!f_urls_for_url || !f_default_for_url || !f_default_for_type) {
		report("type-folder", 0, "symbol missing");
		report("type-unknown", 0, "symbol missing");
		return 0;
	}
	clean_apps();
	write_app("type/Folder.app", "com.test.folder", doc_xml("public.folder", "Default", "Viewer"), NULL);
	write_app("type/Data.app", "com.test.data", doc_xml("public.data", "Default", "Viewer"), NULL);
	put_path(path, sizeof(path), home, "Applications/type");
	mkdirs(path);
	url = file_url(path, 1);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	report("type-folder", def && contains(path_of(def), "Folder.app"), "default=%s", path_of(def));
	if (def) f_release(def);
	if (url) f_release(url);

	put_path(path, sizeof(path), home, "Applications/type/strange.zzzzq");
	url = file_url(path, 0);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	report("type-unknown", def && contains(path_of(def), "Data.app"), "default=%s", path_of(def));
	if (def) f_release(def);
	if (url) f_release(url);

	/* no extension: a plain file is public.data, not public.folder; a dir without extension is public.folder */
	clean_apps();
	write_app("type/Folder.app", "com.test.folder", doc_xml("public.folder", "Default", "Viewer"), NULL);
	write_app("type/Data.app", "com.test.data", doc_xml("public.data", "Default", "Viewer"), NULL);
	put_path(file, sizeof(file), home, "Applications/type/README");
	{
		FILE *f = fopen(file, "w");
		if (f) { fputs("hi\n", f); fclose(f); }
	}
	url = file_url(file, 0);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	report("no-extension-file", def && contains(path_of(def), "Data.app"), "default=%s", path_of(def));
	if (def) f_release(def);
	if (url) f_release(url);

	put_path(path, sizeof(path), home, "Applications/type/a.b");
	mkdirs(path);
	put_path(file, sizeof(file), path, "file");
	{
		FILE *f = fopen(file, "w");
		if (f) { fputs("hi\n", f); fclose(f); }
	}
	url = file_url(file, 0);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	report("no-extension-dotted-dir", def && contains(path_of(def), "Data.app"), "default=%s", path_of(def));
	if (def) f_release(def);
	if (url) f_release(url);

	/* the directory itself: a dot in its name does not make it a file */
	url = file_url(path, 1);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	report("folder-with-a-dot", def && contains(path_of(def), "Folder.app"), "default=%s", path_of(def));
	if (def) f_release(def);
	if (url) f_release(url);

	/* "*" is any file and the last choice; an extension names its type for a question about the type */
	clean_apps();
	write_app("any/Any.app", "com.test.any", "<key>CFBundleTypeExtensions</key><array><string>*</string></array>", NULL);
	put_path(file, sizeof(file), home, "Applications/any/x.png");
	url = file_url(file, 0);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	{
		CFStringRef png = mkstr("public.png");
		CFURLRef named, typed;

		write_app("any/Png.app", "com.test.png", "<key>CFBundleTypeExtensions</key><array><string>png</string></array>", NULL);
		named = f_default_for_url(url, kLSRolesViewer, NULL);
		typed = f_default_for_type(png, kLSRolesViewer, NULL);
		report("any-file-comes-last", def && contains(path_of(def), "Any.app") && named && contains(path_of(named), "Png.app"),
		       "alone=%d with-png=%s", def != NULL, path_of(named));
		report("extension-names-a-type", typed && contains(path_of(typed), "Png.app"), "default=%s", path_of(typed));
		if (named) f_release(named);
		if (typed) f_release(typed);
		if (png) f_release(png);
	}
	if (def) f_release(def);
	if (url) f_release(url);
	return 1;
}

static int check_child(int fd)
{
	CFStringRef png = mkstr("public.png");
	CFURLRef def = f_default_for_type ? f_default_for_type(png, kLSRolesAll, NULL) : NULL;
	char line[1024];
	snprintf(line, sizeof(line), "CHILD-DEFAULT %s\n", path_of(def));
	write(fd, line, strlen(line));
	close(fd);
	if (def)
		f_release(def);
	if (png)
		f_release(png);
	return def ? 0 : 1;
}

static int child_set_a(int fd)
{
	CFStringRef png = mkstr("public.png");
	CFStringRef bidA = mkstr("com.test.a");
	OSStatus rc = f_set_role ? f_set_role(png, kLSRolesAll, bidA) : -1;
	char line[64];
	snprintf(line, sizeof(line), "%d\n", (int)rc);
	write(fd, line, strlen(line));
	close(fd);
	if (png) f_release(png);
	if (bidA) f_release(bidA);
	return rc == 0 ? 0 : 1;
}

static int check_persist(void)
{
	CFStringRef png = mkstr("public.png");
	CFStringRef bidB = mkstr("com.test.b");
	CFStringRef bidA = mkstr("com.test.a");
	CFStringRef web = mkstr("http");
	CFURLRef def;
	OSStatus rc;
	int ok;
	if (!f_set_role || !f_default_for_type || !f_set_scheme || !f_default_scheme) {
		report("set-default-persists", 0, "symbol missing");
		if (png) f_release(png);
		if (bidB) f_release(bidB);
		if (bidA) f_release(bidA);
		if (web) f_release(web);
		return 0;
	}
	clean_apps();
	write_app("persist/A.app", "com.test.a", doc_xml("public.png", "Default", "Viewer"), NULL);
	write_app("persist/B.app", "com.test.b", doc_xml("public.png", "Default", "Viewer"), NULL);
	def = f_default_for_type(png, kLSRolesAll, NULL);
	rc = f_set_role(png, kLSRolesAll, bidB);
	{
		CFURLRef def2 = f_default_for_type(png, kLSRolesAll, NULL);
		ok = def && contains(path_of(def), "A.app") && rc == 0 &&
		     def2 && contains(path_of(def2), "B.app");
		report("set-default", ok, "rc=%d before=%s after=%s", (int)rc, path_of(def), path_of(def2));
		if (def2) f_release(def2);
	}
	/* the choice is visible to a new process (separate exec) */
	{
		char prog[HOME_MAX], out[1024], fdtxt[32];
		uint32_t sz = sizeof(prog);
		int pfd[2], n, status;
		pid_t pid;
		if (pipe(pfd) == 0 && _NSGetExecutablePath(prog, &sz) == 0) {
			snprintf(fdtxt, sizeof(fdtxt), "%d", pfd[1]);
			pid = fork();
			if (pid == 0) {
				close(pfd[0]);
				execl(prog, prog, "--child", fdtxt, (char *)NULL);
				_exit(127);
			}
			close(pfd[1]);
			n = (int)read(pfd[0], out, sizeof(out) - 1);
			if (n < 0) n = 0;
			out[n] = 0;
			close(pfd[0]);
			waitpid(pid, &status, 0);
			report("child-persists", contains(out, "B.app"), "child=%s", out);
		} else {
			report("child-persists", 0, "pipe or executable path failed");
		}
	}
	/* a second choice from a SEPARATE process overwrites the first, and a third read sees it */
	{
		char prog[HOME_MAX], out[1024], fdtxt[32];
		uint32_t sz = sizeof(prog);
		int pfd[2], n, status;
		pid_t pid;
		OSStatus rc2 = 0;
		CFURLRef def3 = NULL;
		if (pipe(pfd) == 0 && _NSGetExecutablePath(prog, &sz) == 0) {
			snprintf(fdtxt, sizeof(fdtxt), "%d", pfd[1]);
			pid = fork();
			if (pid == 0) {
				close(pfd[0]);
				execl(prog, prog, "--set-a", fdtxt, (char *)NULL);
				_exit(127);
			}
			close(pfd[1]);
			n = (int)read(pfd[0], out, sizeof(out) - 1);
			if (n < 0) n = 0;
			out[n] = 0;
			close(pfd[0]);
			waitpid(pid, &status, 0);
			rc2 = (int)strtol(out, NULL, 10);
		} else {
			rc2 = -999;
		}
		def3 = f_default_for_type(png, kLSRolesAll, NULL);
		report("set-default-twice", rc2 == 0 && def3 && contains(path_of(def3), "A.app"),
		       "rc=%d final=%s", (int)rc2, path_of(def3));
		if (def3) f_release(def3);
	}
	if (def) f_release(def);

	clean_apps();
	write_app("scheme/Html.app", "com.test.html", doc_xml("public.html", "Owner", "Viewer"), NULL);
	write_app("scheme/Web.app", "com.test.web", NULL,
	          "<key>CFBundleURLSchemes</key><array><string>http</string></array>");
	/* web-address: the scheme decides, although Html.app comes first by path and names the type of page.html */
	{
		Ref (*make_url_str)(Ref, Ref, Ref);
		CFStringRef urlstr = mkstr("http://example.invalid/page.html");
		CFURLRef httpurl = NULL;
		CFURLRef defhttp = NULL;
		LOAD(f_cf, make_url_str, "CFURLCreateWithString");
		if (make_url_str && urlstr)
			httpurl = (CFURLRef)make_url_str(NULL, urlstr, NULL);
		if (httpurl && f_default_for_url)
			defhttp = f_default_for_url(httpurl, kLSRolesAll, NULL);
		report("web-address", defhttp && contains(path_of(defhttp), "Web.app"), "default=%s", path_of(defhttp));
		if (defhttp) f_release(defhttp);
		if (httpurl) f_release(httpurl);
		if (urlstr) f_release(urlstr);
	}
	def = (CFURLRef)f_default_scheme(web);
	{
		CFArrayRef all = f_all_schemes ? f_all_schemes(web) : NULL;
		CFStringRef unknown = mkstr("com.test.unknown");
		CFStringRef real = mkstr("com.test.web");
		rc = f_set_scheme(web, unknown);
		{
			CFStringRef mid = f_default_scheme(web);
			OSStatus rc2 = f_set_scheme(web, real);
			CFStringRef after = f_default_scheme(web);
			ok = str_eq(def, "com.test.web") && all && f_arr_count(all) >= 1 &&
			     str_eq(first_of(all), "com.test.web") && rc == 0 && str_eq(mid, "com.test.web") && rc2 == 0 &&
			     str_eq(after, "com.test.web");
			report("http-scheme", ok, "before=%s unknown=%s after=%s",
			       str_of(def), str_of(mid), str_of(after));
			if (mid) f_release(mid);
			if (after) f_release(after);
		}
		if (unknown) f_release(unknown);
		if (real) f_release(real);
		if (all) f_release(all);
	}
	if (def) f_release(def);
	if (png) f_release(png);
	if (bidB) f_release(bidB);
	if (bidA) f_release(bidA);
	if (web) f_release(web);
	return 1;
}

static int check_uttype(void)
{
	CFStringRef png = mkstr("public.png");
	CFStringRef image = mkstr("public.image");
	CFStringRef data = mkstr("public.data");
	CFStringRef ext = mkstr("public.filename-extension");
	CFStringRef tag = mkstr("png");
	CFStringRef ident, back;
	int ok;
	if (!f_conforms || !f_preferred_id || !f_preferred_tag) {
		report("uttype-conforms", 0, "symbol missing");
		return 0;
	}
	ident = f_preferred_id(ext, tag, NULL);
	back = f_preferred_tag(png, ext);
	ok = f_conforms(png, image) && f_conforms(png, data) && !f_conforms(image, png) &&
	     str_eq(ident, "public.png") && str_eq(back, "png") &&
	     (!f_retain_count || f_retain_count(ident) == 1);
	report("uttype-conforms", ok, "png->image=%d image->png=%d id=%s tag=%s rc=%ld",
	       (int)f_conforms(png, image), (int)f_conforms(image, png),
	       str_of(ident), str_of(back), ident ? (long)f_retain_count(ident) : -1L);
	if (ident)
		f_release(ident);
	if (back)
		f_release(back);
	if (png)
		f_release(png);
	if (image)
		f_release(image);
	if (data)
		f_release(data);
	if (ext)
		f_release(ext);
	if (tag)
		f_release(tag);
	return 1;
}

static int check_extension_one_letter(void)
{
	char path[HOME_MAX];
	CFURLRef url, def;
	if (!f_default_for_url) {
		report("extension-one-letter", 0, "symbol missing");
		return 0;
	}
	clean_apps();
	/* a C source file is handled by an app that declares the "c" extension (from uti-table) */
	write_app("csrc/C.app", "com.test.csrc",
	          "<key>CFBundleTypeExtensions</key><array><string>c</string></array>"
	          "<key>LSHandlerRank</key><string>Default</string>"
	          "<key>CFBundleTypeRole</key><string>Viewer</string>", NULL);
	put_path(path, sizeof(path), home, "Applications/csrc/main.c");
	{
		FILE *f = fopen(path, "w");
		if (f) { fputs("int main(void){return 0;}\n", f); fclose(f); }
	}
	url = file_url(path, 0);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	report("extension-one-letter", def && contains(path_of(def), "C.app"), "default=%s", path_of(def));
	if (def) f_release(def);
	if (url) f_release(url);
	return 1;
}

static int check_broken_plist(void)
{
	char path[HOME_MAX];
	CFURLRef url, def;
	if (!f_default_for_url) {
		report("broken-plist", 0, "symbol missing");
		return 0;
	}
	clean_apps();
	/* a good app and several broken ones: the broken ones must not crash or hide the good one */
	write_app("good/Good.app", "com.test.good", doc_xml("public.png", "Default", "Viewer"), NULL);
	write_raw_plist("bad1/Bad1.app",
	                "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict>"
	                "<key>CFBundleIdentifier</key><string>com.test.bad1</string>"
	                "<key>CFBundleDocumentTypes</key><string>not-an-array</string>"
	                "</dict></plist>");
	write_raw_plist("bad2/Bad2.app",
	                "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict>"
	                "<key>CFBundleIdentifier</key><string>com.test.bad2</string>"
	                "<key>CFBundleDocumentTypes</key><array><integer>42</integer></array>"
	                "</dict></plist>");
	write_raw_plist("bad3/Bad3.app",
	                "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict>"
	                "<key>CFBundleIdentifier</key><string>com.test.bad3</string>"
	                "<key>CFBundleDocumentTypes</key><array><dict>"
	                "<key>LSItemContentTypes</key><string>not-an-array</string>"
	                "<key>LSHandlerRank</key><string>Default</string>"
	                "<key>CFBundleTypeRole</key><string>Viewer</string>"
	                "</dict></array></dict></plist>");
	put_path(path, sizeof(path), home, "Applications/good/pic.png");
	url = file_url(path, 0);
	def = f_default_for_url(url, kLSRolesViewer, NULL);
	report("broken-plist", def && contains(path_of(def), "Good.app"), "default=%s", path_of(def));
	if (def) f_release(def);
	if (url) f_release(url);
	return 1;
}

int main(int argc, char **argv)
{
	char apps[HOME_MAX], pref[HOME_MAX];
	alarm(90);
	setup_symbols();
	if (argc > 2 && !strcmp(argv[1], "--child"))
		return check_child(atoi(argv[2]));
	if (argc > 2 && !strcmp(argv[1], "--set-a"))
		return child_set_a(atoi(argv[2]));
	{
		char tmpl[] = "/tmp/launch-services-probe.XXXXXX";
		char *made = mkdtemp(tmpl);
		if (!made) {
			printf("PROBE-FAIL launch-services-probe: cannot make temp home\n");
			return 1;
		}
		strncpy(home, made, sizeof(home) - 1);
		home[sizeof(home) - 1] = 0;
	}
	setenv("HOME", home, 1);
	setenv("CFFIXED_USER_HOME", home, 1);
	put_path(apps, sizeof(apps), home, "Applications");
	put_path(pref, sizeof(pref), home, "Library/Preferences");
	mkdirs(apps);
	mkdirs(pref);

	check_no_app();
	check_ranking();
	check_types();
	check_extension_one_letter();
	check_broken_plist();
	check_persist();
	check_uttype();
	remove_tree(home);
	if (failed)
		printf("PROBE-FAIL launch-services-probe: %d of %d cases failed\n", failed, cases);
	else
		printf("PROBE-OK launch-services-probe: %d cases\n", cases);
	return failed != 0;
}
