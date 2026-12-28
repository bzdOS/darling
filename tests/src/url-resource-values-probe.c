/* url-resource-values-probe: CFURLResourceIsReachable, CFURLResourceInfo cache,
 * reset, and temporary values in NSURL/CoreFoundation.
 *
 * START_AI_HEADER
 * MODULE: tests/src/url-resource-values-probe.c
 * PURPOSE: "file is present" check and fresh file properties in NSURL
 * INTERFACE: sh build-freebsd/guest-probe.sh url-resource-values-probe 60
 *   URL-RESOURCE-VALUES <case> ok|FAIL
 *   PROBE-OK url-resource-values-probe: N cases
 *   PROBE-FAIL url-resource-values-probe: F of N cases failed
 * END_AI_HEADER */

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;
typedef int BOOL;
typedef void *CFURLRef;
typedef void *CFErrorRef;
typedef const void *CFStringRef;
typedef unsigned char Boolean;

static void *(*msg)(id, SEL, ...);
static id (*getClass)(const char *);
static SEL (*sel)(const char *);
static void *(*pool_push)(void);
static void (*pool_pop)(void *);
static Boolean (*CFURLResourceIsReachable_fn)(CFURLRef, CFErrorRef *);

#define S(name) sel(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;

/* The code of a Cocoa error, or -1: no error, or one of another domain. */
static long code_of(id error)
{
    if (!error || strcmp(SEND(const char *)(SEND(id)(error, S("domain")), S("UTF8String")), "NSCocoaErrorDomain"))
        return -1;
    return SEND(long)(error, S("code"));
}

static void check(const char *name, int ok)
{
    printf("URL-RESOURCE-VALUES %s %s\n", name, ok ? "ok" : "FAIL");
    fflush(stdout);
    total++;
    failed += !ok;
}

static void die(const char *what)
{
    const char *why = dlerror();
    printf("PROBE-FAIL url-resource-values-probe: %s%s%s\n", what, why ? ": " : "", why ? why : "");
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

static id str(const char *text)
{
    return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), text);
}

static id file_url(const char *path)
{
    return SEND(id, id)(C("NSURL"), S("fileURLWithPath:"), str(path));
}

static void load(void)
{
    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
    void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
    void *corefoundation = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW | RTLD_GLOBAL);
    if (!objc || !foundation || !corefoundation)
        die("cannot load the frameworks");
    msg = need(objc, "objc_msgSend");
    getClass = need(objc, "objc_getClass");
    sel = need(objc, "sel_registerName");
    pool_push = need(objc, "objc_autoreleasePoolPush");
    pool_pop = need(objc, "objc_autoreleasePoolPop");
    CFURLResourceIsReachable_fn = need(corefoundation, "CFURLResourceIsReachable");
}

/* Without the method the case is red by itself, and the cases after it still run. */
static int answers(id object, const char *name)
{
    return (unsigned char)SEND(BOOL, SEL)(object, S("respondsToSelector:"), S(name));
}

static id resource_value(id url, id key, id *error_out)
{
    id value = NULL;
    id error = NULL;
    SEND(BOOL, id *, id, id *)(url, S("getResourceValue:forKey:error:"), &value, key, &error);
    *error_out = error;
    return value;
}

int main(void)
{
    char template[] = "/tmp/url-resource-values-probe-XXXXXX";
    int fd = mkstemp(template);
    if (fd < 0)
        die("cannot make test file");
    write(fd, "hello", 5);
    close(fd);

    load();
    void *pool = pool_push();

    /* Case 1: reachable-file — existing file returns true */
    id url = file_url(template);
    Boolean reachable = CFURLResourceIsReachable_fn(url, NULL);
    check("reachable-file", reachable);

    /* Case 2: reachable-missing — missing file returns false with an error */
    id missingUrl = file_url("/nonexistent/url-resource-values-probe");
    id error = NULL;
    reachable = CFURLResourceIsReachable_fn(missingUrl, &error);
    check("reachable-missing", !reachable && code_of(error) == 260);
    /* The reason is an error object with the number of the system error, not a text. */
    id reason = error ? SEND(id, id)(SEND(id)(error, S("userInfo")), S("objectForKey:"), str("NSUnderlyingError")) : 0;
    int is_error = reason && (unsigned char)SEND(BOOL, id)(reason, S("isKindOfClass:"), C("NSError"));
    check("underlying-error", is_error && SEND(long)(reason, S("code")) == 2);

    /* Case 3: not-a-file-address — non-file URL returns false with an error */
    id httpUrl = SEND(id, const char *)(C("NSURL"), S("URLWithString:"), str("http://example.com/"));
    error = NULL;
    reachable = CFURLResourceIsReachable_fn(httpUrl, &error);
    check("not-a-file-address", !reachable && code_of(error) == 262);

    /* Case 4: grown-file — read size, append, reset, read new size */
    id sizeKey = SEND(id, id)(C("NSString"), S("stringWithUTF8String:"), "NSURLFileSizeKey");
    id errorRef = NULL;
    id s1obj = resource_value(url, sizeKey, &errorRef);
    long long s1 = s1obj ? SEND(long long)(s1obj, S("longLongValue")) : -1;

    fd = open(template, O_WRONLY | O_APPEND);
    write(fd, "world", 5);
    close(fd);

    if (answers(url, "removeAllCachedResourceValues"))
        SEND(void)(url, S("removeAllCachedResourceValues"));

    id s2obj = resource_value(url, sizeKey, &errorRef);
    long long s2 = s2obj ? SEND(long long)(s2obj, S("longLongValue")) : -1;

    check("grown-file", s1 == 5 && s2 == 10);

    /* Case 5: appeared-file — property for non-existent file, then create file */
    char appeared[] = "/tmp/url-resource-values-appeared-XXXXXX";
    close(mkstemp(appeared));
    unlink(appeared);
    id appearedUrl = file_url(appeared);
    id errorRef2 = NULL;
    id valBefore = resource_value(appearedUrl, sizeKey, &errorRef2);

    fd = open(appeared, O_WRONLY | O_CREAT, 0600);
    write(fd, "data", 4);
    close(fd);

    id valAfter = resource_value(appearedUrl, sizeKey, &errorRef2);
    long long va = valAfter ? SEND(long long)(valAfter, S("longLongValue")) : -1;

    check("appeared-file", valBefore == NULL && va == 4);
    unlink(appeared);

    /* Case 6: temporary-value — set temporary value, read it back */
    id num = SEND(id, long long)(C("NSNumber"), S("numberWithLongLong:"), 42);
    if (answers(url, "setTemporaryResourceValue:forKey:"))
        SEND(void, id, id)(url, S("setTemporaryResourceValue:forKey:"), num, sizeKey);
    id errorRef3 = NULL;
    id tempVal = resource_value(url, sizeKey, &errorRef3);
    long long tv = tempVal ? SEND(long long)(tempVal, S("longLongValue")) : -1;

    check("temporary-value", tv == 42);
    if (answers(url, "removeCachedResourceValueForKey:"))
        SEND(void, id)(url, S("removeCachedResourceValueForKey:"), sizeKey);
    tempVal = resource_value(url, sizeKey, &errorRef3);
    check("temporary-value-removed", tempVal && SEND(long long)(tempVal, S("longLongValue")) == 10);

    /* Case 7: set-several-values: what is asked for is set, not what is cached */
    id labelKey = str("NSURLLabelNumberKey");
    id wanted = SEND(id, id, id)(C("NSDictionary"), S("dictionaryWithObject:forKey:"), SEND(id, long long)(C("NSNumber"), S("numberWithLongLong:"), 3), labelKey);
    SEND(BOOL, id, id *)(url, S("setResourceValues:error:"), wanted, 0);
    id label = resource_value(url, labelKey, &errorRef3);
    check("set-several-values", label && SEND(long long)(label, S("longLongValue")) == 3);

    pool_pop(pool);
    unlink(template);

    if (failed)
        printf("PROBE-FAIL url-resource-values-probe: %d of %d cases failed\n", failed, total);
    else
        printf("PROBE-OK url-resource-values-probe: %d cases\n", total);
    fflush(stdout);
    return failed != 0;
}
