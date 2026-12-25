/* workspace-probe: NSWorkspace gives a picture for every file and type, and answers what a program asks of it when there
 * is no application database: nothing is found, and a request to open tells its completion handler so.
 *
 * START_AI_HEADER
 * MODULE: tests/src/workspace-probe.c
 * PURPOSE: the NSWorkspace messages Chromium sends: icons drawn the way it draws them, queries for applications, the
 *   completion handlers of requests to open, NSWorkspaceOpenConfiguration and file packages.
 * INTERFACE: sh build-freebsd/guest-probe.sh workspace-probe 60
 *   WORKSPACE <case> ok|FAIL
 *   PROBE-OK workspace-probe: N cases
 *   PROBE-FAIL workspace-probe: F of N cases failed
 * The only link dependency is libSystem; everything else is loaded at run time, and no display is needed.
 * END_AI_HEADER */
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;
typedef struct { double w, h; } Size;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static void *(*color_space)(void);
static void *(*bitmap_context)(void *, size_t, size_t, size_t, size_t, void *, uint32_t);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id workspace;
static int failed, total;

static void check(const char *name, int ok)
{
	printf("WORKSPACE %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	failed += !ok;
}

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL workspace-probe: %s%s%s\n", what, why ? ": " : "", why ? why : "");
	fflush(stdout);
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void load(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	void *types = dlopen(FW "UniformTypeIdentifiers.framework/Versions/A/UniformTypeIdentifiers",
	    RTLD_NOW | RTLD_GLOBAL);
	void *graphics = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit || !types || !graphics)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	pool_pop = need(objc, "objc_autoreleasePoolPop");
	color_space = need(graphics, "CGColorSpaceCreateDeviceRGB");
	bitmap_context = need(graphics, "CGBitmapContextCreate");
}

static id str(const char *text)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static id file_url(const char *path)
{
	return SEND(id, id)(C("NSURL"), S("fileURLWithPath:"), str(path));
}

static int responds(id object, const char *name)
{
	return object && SEND(signed char, SEL)(object, S("respondsToSelector:"), S(name));
}

static unsigned long count(id collection)
{
	return collection ? SEND(unsigned long)(collection, S("count")) : 0;
}

static id content_type(const char *identifier)
{
	return SEND(id, id)(C("UTType"), S("typeWithIdentifier:"), str(identifier));
}

static id icon_of(const char *message, id argument)
{
	return responds(workspace, message) ? SEND(id, id)(workspace, S(message), argument) : 0;
}

/* START_ICON_PIXELS */
struct pixel { int red, green, blue, alpha; };

/* draws the icon as Chromium does: the representation for the size, drawn into a bitmap of that size */
static int draw(id icon, int side, uint8_t *data)
{
	if (!icon || !count(SEND(id)(icon, S("representations"))))
		return 0;
	Rect wanted = { 0, 0, side, side }, whole = { 0, 0, 0, 0 };
	memset(data, 0, (size_t)side * side * 4);
	id rep = SEND(id, Rect, id, id)(icon, S("bestRepresentationForRect:context:hints:"), wanted, 0, 0);
	/* premultiplied ARGB in the byte order of the host: blue first in memory, the top row first */
	void *context = bitmap_context(data, side, side, 8, side * 4, color_space(), 2 | (2 << 12));
	if (!rep || !context)
		return 0;
	id graphics = SEND(id, void *, signed char)(C("NSGraphicsContext"), S("graphicsContextWithCGContext:flipped:"),
	    context, 0);
	SEND(void)(C("NSGraphicsContext"), S("saveGraphicsState"));
	SEND(void, id)(C("NSGraphicsContext"), S("setCurrentContext:"), graphics);
	SEND(signed char, Rect, Rect, unsigned long, double, signed char, id)(rep,
	    S("drawInRect:fromRect:operation:fraction:respectFlipped:hints:"), wanted, whole, 1, 1.0, 0, 0);
	SEND(void)(C("NSGraphicsContext"), S("restoreGraphicsState"));
	return 1;
}

static struct pixel at(const uint8_t *data, int side, int x, int y)
{
	const uint8_t *p = data + (y * side + x) * 4;
	return (struct pixel){ p[2], p[1], p[0], p[3] };
}

static int is(struct pixel p, int red, int green, int blue)
{
	return p.alpha > 250 && abs(p.red - red) < 8 && abs(p.green - green) < 8 && abs(p.blue - blue) < 8;
}

/* a sheet of paper: white in the middle and, where there is room to tell, the top right corner folded away while the
 * bottom right one is there, so the picture is also the right way up */
static int document(id icon, int side)
{
	static uint8_t data[64 * 64 * 4];
	int unit = side / 16;
	if (!draw(icon, side, data) || !is(at(data, side, side / 2, side / 2), 255, 255, 255) || at(data, side, 0, 0).alpha)
		return 0;
	return side < 32 ||
	    (at(data, side, 13 * unit - 1, unit).alpha == 0 && is(at(data, side, 12 * unit - 1, 14 * unit - 1), 255, 255, 255));
}

/* a folder: blue, with a tab on the left */
static int folder(id icon, int side)
{
	static uint8_t data[64 * 64 * 4];
	int unit = side / 16;
	if (!draw(icon, side, data) || !is(at(data, side, side / 2, side / 2), 107, 178, 235) || at(data, side, 0, 0).alpha)
		return 0;
	return side < 32 ||
	    (is(at(data, side, 3 * unit, 4 * unit), 64, 140, 207) && at(data, side, 12 * unit, 4 * unit).alpha == 0);
}
/* END_ICON_PIXELS */

static int size_is_32(id icon)
{
	if (!icon)
		return 0;
	Size size = SEND(Size)(icon, S("size"));
	return size.w == 32 && size.h == 32;
}

static void icons(const char *file, const char *package)
{
	id data = icon_of("iconForContentType:", content_type("public.data"));
	check("content-type-size", size_is_32(data));
	check("content-type-document-16", document(data, 16));
	check("content-type-document-64", document(data, 64));
	check("content-type-folder", folder(icon_of("iconForContentType:", content_type("public.folder")), 32));
	check("content-type-volume", folder(icon_of("iconForContentType:", content_type("public.volume")), 16));
	/* a program that found no type asks with nil */
	check("content-type-none", document(icon_of("iconForContentType:", 0), 16));

	check("extension", document(icon_of("iconForFileType:", str("pdf")), 32));
	check("file-type-folder", folder(icon_of("iconForFileType:", str("public.folder")), 16));
	check("folder-type-code", folder(icon_of("iconForFileType:", str("'fldr'")), 16));

	check("file", document(icon_of("iconForFile:", str(file)), 32));
	check("directory", folder(icon_of("iconForFile:", str("/usr")), 32));
	check("package", document(icon_of("iconForFile:", str(package)), 32));
	check("missing-file", document(icon_of("iconForFile:", str("/nonexistent/workspace-probe")), 16));

	id none = SEND(id)(C("NSArray"), S("array"));
	id two = SEND(id, id)(C("NSMutableArray"), S("arrayWithObject:"), str("/usr"));
	check("files-none", responds(workspace, "iconForFiles:") && !icon_of("iconForFiles:", none));
	check("files-one", folder(icon_of("iconForFiles:", two), 16));
	SEND(void, id)(two, S("addObject:"), str(file));
	check("files-two", document(icon_of("iconForFiles:", two), 16));
}

/* Chromium reads icons on a thread of its pool, which no NSThread made */
static void icons_on_a_worker(void)
{
	static int drawn;
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
		void *pool = pool_push();
		id mine = SEND(id)(C("NSWorkspace"), S("sharedWorkspace"));
		if (responds(mine, "iconForContentType:"))
			drawn = document(SEND(id, id)(mine, S("iconForContentType:"), content_type("public.data")), 16);
		pool_pop(pool);
		dispatch_semaphore_signal(done);
	});
	long late = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC));
	check("icon-on-a-worker", !late && drawn);
}

static void packages(const char *file, const char *package)
{
	int has = responds(workspace, "isFilePackageAtPath:");
	check("package-application", has && SEND(signed char, id)(workspace, S("isFilePackageAtPath:"), str(package)) == 1);
	check("package-directory", has && SEND(signed char, id)(workspace, S("isFilePackageAtPath:"), str("/usr")) == 0);
	check("package-file", has && SEND(signed char, id)(workspace, S("isFilePackageAtPath:"), str(file)) == 0);
}

/* START_REQUESTS */
static dispatch_semaphore_t told;
static int calls;
static long code;
static int opened_nothing;

static void heard(id application, id error)
{
	calls++;
	opened_nothing = !application;
	code = error ? SEND(long)(error, S("code")) : 0;
	dispatch_semaphore_signal(told);
}

/* the handler ran once, with no application and with kLSApplicationNotFoundErr */
static int refused(void)
{
	if (dispatch_semaphore_wait(told, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)))
		return 0;
	int ok = calls == 1 && opened_nothing && code == -10814;
	calls = 0;
	return ok;
}

static void requests(const char *file)
{
	void (^opening)(id, id) = ^(id application, id error) { heard(application, error); };
	void (^choosing)(id) = ^(id error) { heard(0, error); };
	id url = SEND(id, id)(C("NSURL"), S("URLWithString:"), str("https://example.org/"));
	id urls = SEND(id, id)(C("NSArray"), S("arrayWithObject:"), url);
	id application = file_url("/Applications/Missing.app");
	int has_configuration = responds(C("NSWorkspaceOpenConfiguration"), "configuration");
	id configuration = has_configuration ? SEND(id)(C("NSWorkspaceOpenConfiguration"), S("configuration")) : 0;
	told = dispatch_semaphore_create(0);

	const char *open_url = "openURL:configuration:completionHandler:";
	int has = responds(workspace, open_url);
	if (has)
		SEND(void, id, id, void *)(workspace, S(open_url), url, configuration, (void *)opening);
	check("open-url", has && refused());
	if (has)
		SEND(void, id, id, void *)(workspace, S(open_url), url, configuration, 0);
	check("open-url-without-handler", has);

	const char *open_urls = "openURLs:withApplicationAtURL:configuration:completionHandler:";
	has = responds(workspace, open_urls);
	if (has)
		SEND(void, id, id, id, void *)(workspace, S(open_urls), urls, application, configuration, (void *)opening);
	check("open-urls", has && refused());

	const char *open_application = "openApplicationAtURL:configuration:completionHandler:";
	has = responds(workspace, open_application);
	if (has)
		SEND(void, id, id, void *)(workspace, S(open_application), application, configuration, (void *)opening);
	check("open-application", has && refused());

	const char *for_scheme = "setDefaultApplicationAtURL:toOpenURLsWithScheme:completionHandler:";
	has = responds(workspace, for_scheme);
	if (has)
		SEND(void, id, id, void *)(workspace, S(for_scheme), application, str("https"), (void *)choosing);
	check("default-for-scheme", has && refused());

	const char *for_type = "setDefaultApplicationAtURL:toOpenContentType:completionHandler:";
	has = responds(workspace, for_type);
	if (has)
		SEND(void, id, id, void *)(workspace, S(for_type), application, content_type("public.html"), (void *)choosing);
	check("default-for-type", has && refused());

	const char *for_file = "setDefaultApplicationAtURL:toOpenFileAtURL:completionHandler:";
	has = responds(workspace, for_file);
	if (has)
		SEND(void, id, id, void *)(workspace, S(for_file), application, file_url(file), (void *)choosing);
	check("default-for-file", has && refused());

	check("application-for-url", responds(workspace, "URLForApplicationToOpenURL:") &&
	    !SEND(id, id)(workspace, S("URLForApplicationToOpenURL:"), url));
	check("application-for-type", responds(workspace, "URLForApplicationToOpenContentType:") &&
	    !SEND(id, id)(workspace, S("URLForApplicationToOpenContentType:"), content_type("public.html")));
	id found = responds(workspace, "URLsForApplicationsToOpenURL:") ?
	    SEND(id, id)(workspace, S("URLsForApplicationsToOpenURL:"), url) : 0;
	check("applications-for-url", found && !count(found));
	found = responds(workspace, "URLsForApplicationsWithBundleIdentifier:") ?
	    SEND(id, id)(workspace, S("URLsForApplicationsWithBundleIdentifier:"), str("org.example.missing")) : 0;
	check("applications-with-identifier", found && !count(found));
}
/* END_REQUESTS */

static void configuration(void)
{
	id class = C("NSWorkspaceOpenConfiguration");
	id one = responds(class, "configuration") ? SEND(id)(class, S("configuration")) : 0;
	int instance = one && one != class && SEND(signed char, id)(one, S("isKindOfClass:"), class);
	check("configuration-is-an-object", instance);
	int activates = 0, keeps = 0, copies = 0;
	if (instance) {
		activates = SEND(signed char)(one, S("activates"));
		id arguments = SEND(id, id)(C("NSArray"), S("arrayWithObject:"), str("--probe"));
		SEND(void, id)(one, S("setArguments:"), arguments);
		SEND(void, signed char)(one, S("setCreatesNewApplicationInstance:"), 1);
		SEND(void, signed char)(one, S("setActivates:"), 0);
		keeps = count(SEND(id)(one, S("arguments"))) == 1 && SEND(signed char)(one, S("createsNewApplicationInstance")) &&
		    !SEND(signed char)(one, S("activates"));
		id other = SEND(id)(one, S("copy"));
		copies = other && other != one && count(SEND(id)(other, S("arguments"))) == 1 &&
		    SEND(signed char)(other, S("createsNewApplicationInstance")) && !SEND(signed char)(other, S("activates"));
	}
	check("configuration-activates-at-first", activates);
	check("configuration-keeps-what-it-is-told", keeps);
	check("configuration-copy", copies);
}

int main(void)
{
	char file[64], package[64];
	load();
	void *pool = pool_push();
	snprintf(file, sizeof file, "/tmp/workspace-probe-%d", (int)getpid());
	snprintf(package, sizeof package, "/tmp/workspace-probe-%d.app", (int)getpid());
	int descriptor = open(file, O_CREAT | O_WRONLY, 0600);
	if (descriptor < 0 || mkdir(package, 0700) != 0)
		die("cannot make the files to ask about");
	close(descriptor);

	workspace = SEND(id)(C("NSWorkspace"), S("sharedWorkspace"));
	check("shared-workspace", workspace != 0);
	icons(file, package);
	icons_on_a_worker();
	packages(file, package);
	requests(file);
	configuration();

	unlink(file);
	rmdir(package);
	pool_pop(pool);
	if (failed)
		printf("PROBE-FAIL workspace-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK workspace-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
