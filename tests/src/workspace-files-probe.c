/* workspace-files-probe: what a file manager asks for: a file goes to the trash whole and can be found there, the volumes
 * are listed, and a volume that is not there is not said to be ejected.
 *
 * START_AI_HEADER
 * MODULE: tests/src/workspace-files-probe.c
 * PURPOSE: NSFileManager trashItemAtURL: and the trash directory, NSWorkspace recycleURLs:, volumes and ejecting.
 * INTERFACE: sh build-freebsd/guest-probe.sh workspace-files-probe 60
 *   WORKSPACE-FILES <case> ok|FAIL
 *   PROBE-OK workspace-files-probe: N cases
 *   PROBE-FAIL workspace-files-probe: F of N cases failed
 * The only link dependency is libSystem; everything else is loaded at run time, and no display is needed. The files are
 * made in a directory of the probe's own; from the trash only the paths that the calls returned are removed.
 * PROBE-TRUNK: every trash case, the method has no body there
 * END_AI_HEADER */
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"
#define PATH_SIZE 1024

typedef void *id;
typedef void *SEL;

static void *msg;
static void *appKit;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static id files;
static char work[PATH_SIZE];
static int failed, total;

static void check(const char *name, int ok)
{
	printf("WORKSPACE-FILES %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	total++;
	failed += !ok;
}

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL workspace-files-probe: %s%s%s\n", what, why ? ": " : "", why ? why : "");
	fflush(stdout);
	exit(1);
}

static void on_hang(int sig)
{
	static const char text[] = "PROBE-FAIL timeout workspace-files-probe: no answer in 40 seconds\n";
	(void)sig;
	write(1, text, sizeof(text) - 1);
	_exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = lib ? dlsym(lib, name) : NULL;
	if (!symbol)
		die(name);
	return symbol;
}

static void load(void)
{
    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
    appKit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
    if (!dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL) ||
        !appKit)
        die("cannot load the frameworks");
    msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));
	files = SEND(id)(C("NSFileManager"), S("defaultManager"));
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

/* START_FILES */
static const char *in_work(const char *name)
{
	static char path[PATH_SIZE];
	snprintf(path, sizeof(path), "%s/%s", work, name);
	return path;
}

static void put(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	if (!f)
		die(path);
	fputs(text, f);
	fclose(f);
}

static int holds(const char *path, const char *text)
{
	char data[64] = "";
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	size_t got = fread(data, 1, sizeof(data) - 1, f);
	fclose(f);
	data[got] = 0;
	return strcmp(data, text) == 0;
}

static int present(const char *path)
{
	struct stat st;
	return lstat(path, &st) == 0;
}
/* END_FILES */

/* START_TRASH */
struct answer { int done; char path[PATH_SIZE]; id error; };

/* one item to the trash; the path it has there, empty when the call gave none */
static struct answer trash(id url)
{
	struct answer a = { 0, "", 0 };
	id result = 0;
	if (!responds(files, "trashItemAtURL:resultingItemURL:error:"))
		return a;
	a.done = SEND(signed char, id, id *, id *)(files, S("trashItemAtURL:resultingItemURL:error:"), url, &result, &a.error);
	const char *path = result ? SEND(const char *)(result, S("fileSystemRepresentation")) : NULL;
	if (path)
		snprintf(a.path, sizeof(a.path), "%s", path);
	if (!a.done && a.error)
		printf("WORKSPACE-FILES-NOTE error %s\n",
		    SEND(const char *)(SEND(id)(a.error, S("description")), S("UTF8String")));
	return a;
}

static int error_is(id error, const char *domain, long code)
{
	return error && SEND(signed char, id)(SEND(id)(error, S("domain")), S("isEqualToString:"), str(domain)) &&
	    SEND(long)(error, S("code")) == code;
}

static void drop(const struct answer *a)
{
	if (a->done && a->path[0])
		unlink(a->path);
}

static void trash_cases(void)
{
	char path[PATH_SIZE], name[64];
	snprintf(name, sizeof(name), "workspace-files-%d.txt", (int)getpid());
	snprintf(path, sizeof(path), "%s", in_work(name));

	put(path, "first");
	struct answer first = trash(file_url(path));
	check("trash-moves-the-file", first.done && !present(path) && holds(first.path, "first"));

	put(path, "second");
	struct answer second = trash(file_url(path));
	check("trash-keeps-the-same-name", second.done && !present(path) && strcmp(first.path, second.path) != 0 &&
	    holds(first.path, "first") && holds(second.path, "second"));
	drop(&first);
	drop(&second);

	char target[PATH_SIZE], link[PATH_SIZE];
	snprintf(target, sizeof(target), "%s", in_work("target"));
	snprintf(link, sizeof(link), "%s", in_work("link"));
	put(target, "target");
	if (symlink(target, link) != 0)
		die("symlink");
	struct answer a = trash(file_url(link));
	struct stat st;
	check("trash-takes-the-link-itself", a.done && !present(link) && holds(target, "target") &&
	    lstat(a.path, &st) == 0 && S_ISLNK(st.st_mode));
	drop(&a);
	unlink(link);
	unlink(target);

	a = trash(file_url(in_work("missing")));
	check("trash-no-such-file", !a.done && !a.path[0] && error_is(a.error, "NSCocoaErrorDomain", 4));

	a = trash(SEND(id, id)(C("NSURL"), S("URLWithString:"), str("http://example.invalid/a")));
	check("trash-not-a-file-address", !a.done && !a.path[0] && a.error != 0);
}
/* END_TRASH */

/* START_RECYCLE */
#if __BLOCKS__
static volatile int recycle_handler_called;
static unsigned long long recycle_handler_newURLs_count;
static int recycle_handler_has_error;
static int recycle_handler_underlying_count;
static char recycle_handler_result_path[PATH_SIZE];

static void recycle_cases(void)
{
    id workspace = SEND(id)(C("NSWorkspace"), S("sharedWorkspace"));

    if (!responds(workspace, "recycleURLs:completionHandler:")) {
        check("recycle-responds", 0);
        check("recycle-0-handler-moves-file", 0);
        check("recycle-handler-called", 0);
        check("recycle-handler-one-pair", 0);
        check("recycle-handler-error", 0);
        check("recycle-underlying-errors", 0);
        return;
    }
    check("recycle-responds", 1);

    /* Case 7: nil handler — file moved, no crash */
    char path[PATH_SIZE];
    snprintf(path, sizeof(path), "%s", in_work("recycle-live.txt"));
    put(path, "recycle-me");
    id url = file_url(path);

    SEND(void, id, id)(workspace, S("recycleURLs:completionHandler:"),
        SEND(id, id)(C("NSArray"), S("arrayWithObject:"), url), 0);

    /* nobody says when the move is over, so the file is watched */
    for (int waited = 0; present(path) && waited < 400; waited++)
        usleep(25000);
    check("recycle-0-handler-moves-file", !present(path));

    /* Case 6: handler — one live, one missing */
    recycle_handler_called = 0;
    recycle_handler_newURLs_count = 0;
    recycle_handler_has_error = 0;
    recycle_handler_underlying_count = 0;
    recycle_handler_result_path[0] = 0;

    snprintf(path, sizeof(path), "%s", in_work("recycle-live.txt"));
    put(path, "recycle-me-again");
    url = file_url(path);

    snprintf(path, sizeof(path), "%s", in_work("recycle-missing.txt"));
    id urlMissing = file_url(path);

    id urls = SEND(id, id, id, id)(C("NSArray"), S("arrayWithObjects:"), url, urlMissing, 0);

    void (^handler)(id, id) = ^(id newURLs, id error) {
        recycle_handler_newURLs_count = newURLs ? SEND(unsigned long long)(newURLs, S("count")) : 0;
        recycle_handler_has_error = error != 0;
        if (error) {
            id userInfo = SEND(id)(error, S("userInfo"));
            id underlying = userInfo ? SEND(id, id)(userInfo, S("objectForKey:"), str("NSUnderlyingErrors")) : 0;
            recycle_handler_underlying_count = underlying ? SEND(unsigned long long)(underlying, S("count")) : 0;
        }
        if (newURLs) {
            id resultingURL = SEND(id, id)(newURLs, S("objectForKey:"), url);
            if (resultingURL) {
                const char *resultPath = SEND(const char *)(resultingURL, S("fileSystemRepresentation"));
                if (resultPath)
                    snprintf(recycle_handler_result_path, sizeof(recycle_handler_result_path), "%s", resultPath);
            }
        }
        /* last: the case reads the rest as soon as it sees this */
        __sync_synchronize();
        recycle_handler_called = 1;
    };

    SEND(void, id, id)(workspace, S("recycleURLs:completionHandler:"), urls, handler);

    int waited = 0;
    while (!recycle_handler_called && waited < 400) {
        usleep(25000);
        waited++;
    }

    __sync_synchronize();
    check("recycle-handler-called", recycle_handler_called);
    if (recycle_handler_called) {
        check("recycle-handler-one-pair", recycle_handler_newURLs_count == 1);
        check("recycle-handler-error", recycle_handler_has_error);
        check("recycle-underlying-errors", recycle_handler_underlying_count == 1);

        if (recycle_handler_result_path[0])
            unlink(recycle_handler_result_path);
    }

    unlink(in_work("recycle-live.txt"));
    unlink(in_work("recycle-missing.txt"));
}
#else
static void recycle_cases(void)
{
    check("recycle-responds", 0);
    check("recycle-0-handler-moves-file", 0);
    check("recycle-handler-called", 0);
    check("recycle-handler-one-pair", 0);
    check("recycle-handler-error", 0);
    check("recycle-underlying-errors", 0);
}
#endif
/* END_RECYCLE */

/* START_VOLUMES */
static void volumes_cases(void)
{
    id workspace = SEND(id)(C("NSWorkspace"), S("sharedWorkspace"));

    /* Case 8: mountedLocalVolumePaths contains "/" */
    if (!responds(workspace, "mountedLocalVolumePaths")) {
        check("volumes-contains-root", 0);
    } else {
        id paths = SEND(id)(workspace, S("mountedLocalVolumePaths"));
        id pathSlash = str("/");
        int found = 0;
        if (paths) {
            unsigned long long count = SEND(unsigned long long)(paths, S("count"));
            for (unsigned long long i = 0; i < count; i++) {
                id p = SEND(id, unsigned long long)(paths, S("objectAtIndex:"), i);
                if (SEND(signed char, id)(p, S("isEqualToString:"), pathSlash)) {
                    found = 1;
                    break;
                }
            }
        }
        check("volumes-contains-root", found);
    }

    /* Case 9: unmountAndEjectDeviceAtURL:error: for non-existent path */
    if (!responds(workspace, "unmountAndEjectDeviceAtURL:error:")) {
        check("eject-nonexistent", 0);
    } else {
        id error = 0;
        id badURL = SEND(id, id)(C("NSURL"), S("URLWithString:"),
            str("file:///nonexistent/path/that/does/not/exist"));
        signed char result = SEND(signed char, id, id *)(workspace,
            S("unmountAndEjectDeviceAtURL:error:"), badURL, &error);
        check("eject-nonexistent", !result && error != 0);
    }

    /* Case 10: four constants exist and are non-empty */
    const char *consts[] = {
        "NSWorkspaceVolumeLocalizedNameKey",
        "NSWorkspaceVolumeURLKey",
        "NSWorkspaceVolumeOldLocalizedNameKey",
        "NSWorkspaceVolumeOldURLKey",
    };
    for (size_t ci = 0; ci < sizeof(consts) / sizeof(consts[0]); ci++) {
        id *keyPtr = (id *)dlsym(appKit, consts[ci]);
        id key = keyPtr ? *keyPtr : 0;
        char name[128];
        snprintf(name, sizeof(name), "volume-constant-%s", consts[ci]);
        check(name, key != 0 && SEND(unsigned long long)(key, S("length")) > 0);
    }
}
/* END_VOLUMES */

int main(void)
{
	signal(SIGALRM, on_hang);
	alarm(40);
	load();
	snprintf(work, sizeof(work), "/tmp/workspace-files.XXXXXX");
	if (!mkdtemp(work))
		die("mkdtemp");
	trash_cases();
	recycle_cases();
	volumes_cases();
	rmdir(work);
	if (failed)
		printf("PROBE-FAIL workspace-files-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK workspace-files-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
