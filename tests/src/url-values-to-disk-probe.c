/* url-values-to-disk-probe: writing NSURL resource properties (date, hidden, immutable,
 * backup exclusion, name) reaches the disk and is visible through a second address.
 *
 * START_AI_HEADER
 * MODULE: tests/src/url-values-to-disk-probe.c
 * PURPOSE: each key is written through one CFURL address, then verified through lstat/getxattr
 *   and through a second CFURL address of the same path; refusals check the Cocoa error code
 *   and the POSIX errno behind it.
 * INTERFACE: sh build-freebsd/guest-probe.sh url-values-to-disk-probe 60
 *   RESOURCE <case> ok|FAIL
 *   PROBE-OK url-values-to-disk-probe: N cases
 *   PROBE-FAIL url-values-to-disk-probe: F of N cases failed
 * PROBE-TRUNK: properties are only remembered, never written to disk
 * END_AI_HEADER
 */
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <sys/types.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

typedef void *CFURLRef;
typedef void *CFStringRef;
typedef void *CFTypeRef;
typedef void *CFDateRef;
typedef void *CFBooleanRef;
typedef void *CFAllocatorRef;
typedef void *CFDictionaryRef;
typedef unsigned char Boolean;
typedef double CFAbsoluteTime;
typedef long CFIndex;
typedef unsigned long CFTypeID;

#define kCFAllocatorDefault ((CFAllocatorRef)0)
static CFBooleanRef kCFBooleanTrue;
static CFBooleanRef kCFBooleanFalse;
static CFStringRef kCFErrorDomainPOSIX;
static CFStringRef kCFErrorUnderlyingErrorKey;
#define kCFStringEncodingUTF8 0x00000400
#define kCFURLPOSIXPathStyle 0
#define kCFTypeDictionaryKeyCallBacks ((void *)0)
#define kCFTypeDictionaryValueCallBacks ((void *)0)

static CFURLRef (*CFURLCreateWithFileSystemPath)(CFAllocatorRef, CFStringRef, unsigned, Boolean);
static CFStringRef (*CFStringCreateWithCString)(CFAllocatorRef, const char *, unsigned);
static Boolean (*CFURLSetResourcePropertyForKey)(CFURLRef, CFStringRef, CFTypeRef, void **);
static Boolean (*CFURLCopyResourcePropertyForKey)(CFURLRef, CFStringRef, void *, void **);
static Boolean (*CFURLSetResourcePropertiesForKeys)(CFURLRef, CFDictionaryRef, void **);
static CFDictionaryRef (*CFDictionaryCreate)(CFAllocatorRef, const void **, const void **, CFIndex,
    const void *, const void *);
static void (*CFRelease)(CFTypeRef);
static CFDateRef (*CFDateCreate)(CFAllocatorRef, CFAbsoluteTime);
static CFAbsoluteTime (*CFDateGetAbsoluteTime)(CFDateRef);
static CFAbsoluteTime (*CFAbsoluteTimeGetCurrent)(void);
static CFIndex (*CFStringGetLength)(CFStringRef);
static Boolean (*CFStringGetCString)(CFStringRef, char *, CFIndex, unsigned);
static CFTypeID (*CFGetTypeID)(CFTypeRef);
static CFTypeID (*CFStringGetTypeID)(void);
static CFTypeID (*CFDateGetTypeID)(void);
static CFTypeID (*CFBooleanGetTypeID)(void);
static Boolean (*CFEqual)(CFTypeRef, CFTypeRef);
static CFStringRef (*CFErrorGetDomain)(CFTypeRef);
static long (*CFErrorGetCode)(CFTypeRef);
static CFTypeRef (*CFErrorCopyUserInfo)(CFTypeRef);
static CFTypeRef (*CFDictionaryGetValue)(CFTypeRef, const void *);

#define kCFURLNameKey "NSURLNameKey"
#define kCFURLIsRegularFileKey "NSURLIsRegularFileKey"
#define kCFURLIsDirectoryKey "NSURLIsDirectoryKey"
#define kCFURLIsSymbolicLinkKey "NSURLIsSymbolicLinkKey"
#define kCFURLIsUserImmutableKey "NSURLIsUserImmutableKey"
#define kCFURLIsHiddenKey "NSURLIsHiddenKey"
#define kCFURLContentAccessDateKey "NSURLContentAccessDateKey"
#define kCFURLContentModificationDateKey "NSURLContentModificationDateKey"
#define kCFURLIsExcludedFromBackupKey "NSURLIsExcludedFromBackupKey"
#define kCFURLFileResourceTypeKey "NSURLFileResourceTypeKey"
#define kCFURLFileSizeKey "NSURLFileSizeKey"
#define ATTR "com.apple.metadata:com_apple_backup_excludeItem"

#define TESTDIR "/tmp/url-values-to-disk-probe"
#define TESTFILE TESTDIR "/file"

static int failed, total;

static void check(const char *name, int ok)
{
    printf("RESOURCE %s %s\n", name, ok ? "ok" : "FAIL");
    fflush(stdout);
    total++;
    failed += !ok;
}

static void *cf_handle;

static void *load_sym(const char *name)
{
    void *s = cf_handle ? dlsym(cf_handle, name) : dlsym(RTLD_DEFAULT, name);
    if (!s)
        fprintf(stderr, "missing symbol: %s\n", name);
    return s;
}

static int load_symbols(void)
{
    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
    if (!objc)
        fprintf(stderr, "cannot load libobjc: %s\n", dlerror());
    void *foundation = dlopen("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation",
        RTLD_NOW | RTLD_GLOBAL);
    if (!foundation)
        fprintf(stderr, "cannot load Foundation: %s\n", dlerror());
    cf_handle = dlopen("/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation",
        RTLD_NOW | RTLD_GLOBAL);
    if (!cf_handle)
    {
        fprintf(stderr, "cannot load CoreFoundation: %s\n", dlerror());
        return 0;
    }
    CFBooleanRef *true_ref = dlsym(cf_handle, "kCFBooleanTrue");
    CFBooleanRef *false_ref = dlsym(cf_handle, "kCFBooleanFalse");
    CFStringRef *posix_ref = dlsym(cf_handle, "kCFErrorDomainPOSIX");
    CFStringRef *under_ref = dlsym(cf_handle, "kCFErrorUnderlyingErrorKey");
    if (true_ref) kCFBooleanTrue = *true_ref;
    if (false_ref) kCFBooleanFalse = *false_ref;
    if (posix_ref) kCFErrorDomainPOSIX = *posix_ref;
    if (under_ref) kCFErrorUnderlyingErrorKey = *under_ref;
    CFURLCreateWithFileSystemPath = load_sym("CFURLCreateWithFileSystemPath");
    CFStringCreateWithCString = load_sym("CFStringCreateWithCString");
    CFURLSetResourcePropertyForKey = load_sym("CFURLSetResourcePropertyForKey");
    CFURLCopyResourcePropertyForKey = load_sym("CFURLCopyResourcePropertyForKey");
    CFURLSetResourcePropertiesForKeys = load_sym("CFURLSetResourcePropertiesForKeys");
    CFDictionaryCreate = load_sym("CFDictionaryCreate");
    CFRelease = load_sym("CFRelease");
    CFDateCreate = load_sym("CFDateCreate");
    CFDateGetAbsoluteTime = load_sym("CFDateGetAbsoluteTime");
    CFAbsoluteTimeGetCurrent = load_sym("CFAbsoluteTimeGetCurrent");
    CFStringGetLength = load_sym("CFStringGetLength");
    CFStringGetCString = load_sym("CFStringGetCString");
    CFGetTypeID = load_sym("CFGetTypeID");
    CFStringGetTypeID = load_sym("CFStringGetTypeID");
    CFDateGetTypeID = load_sym("CFDateGetTypeID");
    CFBooleanGetTypeID = load_sym("CFBooleanGetTypeID");
    CFEqual = load_sym("CFEqual");
    CFErrorGetDomain = load_sym("CFErrorGetDomain");
    CFErrorGetCode = load_sym("CFErrorGetCode");
    CFErrorCopyUserInfo = load_sym("CFErrorCopyUserInfo");
    CFDictionaryGetValue = load_sym("CFDictionaryGetValue");
    return CFURLCreateWithFileSystemPath && CFStringCreateWithCString &&
           CFURLSetResourcePropertyForKey && CFURLCopyResourcePropertyForKey &&
           CFURLSetResourcePropertiesForKeys && CFDictionaryCreate && CFRelease &&
           CFDateCreate && CFDateGetAbsoluteTime && CFAbsoluteTimeGetCurrent &&
           CFStringGetLength && CFStringGetCString && CFGetTypeID &&
           CFStringGetTypeID && CFDateGetTypeID && CFBooleanGetTypeID &&
           CFEqual && CFErrorGetDomain && CFErrorGetCode && CFErrorCopyUserInfo &&
           CFDictionaryGetValue && kCFBooleanTrue && kCFBooleanFalse &&
           kCFErrorDomainPOSIX && kCFErrorUnderlyingErrorKey;
}

static CFURLRef make_url_of(const char *path, int is_directory)
{
    CFStringRef path_str = CFStringCreateWithCString(kCFAllocatorDefault, path, kCFStringEncodingUTF8);
    CFURLRef url = CFURLCreateWithFileSystemPath(kCFAllocatorDefault, path_str, kCFURLPOSIXPathStyle, is_directory);
    CFRelease(path_str);
    return url;
}

static CFURLRef make_url(const char *path)
{
    return make_url_of(path, 0);
}

static int set_prop_err(CFURLRef url, const char *key, CFTypeRef value, CFTypeRef *err)
{
    CFStringRef name = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    int r = CFURLSetResourcePropertyForKey(url, name, value, (void **)err);
    CFRelease(name);
    return r;
}

static int set_prop(CFURLRef url, const char *key, CFTypeRef value)
{
    return set_prop_err(url, key, value, NULL);
}

static CFTypeRef get_prop(CFURLRef url, const char *key)
{
    CFStringRef name = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    CFTypeRef out = NULL;
    Boolean ok = CFURLCopyResourcePropertyForKey(url, name, &out, NULL);
    CFRelease(name);
    return ok ? out : NULL;
}

static int error_is_cocoa(CFTypeRef err)
{
    if (!err)
        return 0;
    CFStringRef domain = CFErrorGetDomain(err);
    CFStringRef cocoa = CFStringCreateWithCString(kCFAllocatorDefault, "NSCocoaErrorDomain", kCFStringEncodingUTF8);
    int ok = domain && cocoa && CFEqual(domain, cocoa);
    if (cocoa)
        CFRelease(cocoa);
    return ok;
}

static long error_code(CFTypeRef err)
{
    if (!err)
        return 0;
    CFStringRef domain = CFErrorGetDomain(err);
    if (domain && CFEqual(domain, kCFErrorDomainPOSIX))
        return CFErrorGetCode(err);
    CFTypeRef info = CFErrorCopyUserInfo(err);
    CFTypeRef under = info ? CFDictionaryGetValue(info, kCFErrorUnderlyingErrorKey) : NULL;
    if (info)
        CFRelease(info);
    if (!under)
        return 0;
    domain = CFErrorGetDomain(under);
    if (!domain || !CFEqual(domain, kCFErrorDomainPOSIX))
        return 0;
    return CFErrorGetCode(under);
}

static int set_bool(CFURLRef url, const char *key, Boolean v)
{
    CFBooleanRef val = v ? kCFBooleanTrue : kCFBooleanFalse;
    return set_prop(url, key, (CFTypeRef)val);
}

static int set_date(CFURLRef url, const char *key, CFAbsoluteTime t)
{
    CFDateRef date = CFDateCreate(kCFAllocatorDefault, t);
    int r = set_prop(url, key, (CFTypeRef)date);
    CFRelease(date);
    return r;
}

static int set_name_err(CFURLRef url, const char *newname, CFTypeRef *err)
{
    CFStringRef name = CFStringCreateWithCString(kCFAllocatorDefault, newname, kCFStringEncodingUTF8);
    int r = set_prop_err(url, kCFURLNameKey, (CFTypeRef)name, (void **)err);
    CFRelease(name);
    return r;
}

static int set_name(CFURLRef url, const char *newname)
{
    return set_name_err(url, newname, NULL);
}

static int bool_value(CFURLRef url, const char *key, Boolean *out)
{
    CFTypeRef v = get_prop(url, key);
    if (!v || CFGetTypeID(v) != CFBooleanGetTypeID())
        return 0;
    *out = (v == kCFBooleanTrue);
    return 1;
}

static void test_dates(void)
{
    struct stat st;
    CFAbsoluteTime future = CFAbsoluteTimeGetCurrent() + 3600.0;
    CFURLRef url1 = make_url(TESTFILE);
    CFURLRef url2 = make_url(TESTFILE);
    CFTypeRef read;

    if (lstat(TESTFILE, &st) == 0)
    {
        time_t old_mtime = st.st_mtimespec.tv_sec;
        check("modification-date-write", set_date(url1, kCFURLContentModificationDateKey, future));
        check("modification-date-disk", lstat(TESTFILE, &st) == 0 && st.st_mtimespec.tv_sec != old_mtime);
        read = get_prop(url2, kCFURLContentModificationDateKey);
        check("modification-date-read", read && CFGetTypeID(read) == CFDateGetTypeID() &&
            CFDateGetAbsoluteTime((CFDateRef)read) - future < 1.0 &&
            future - CFDateGetAbsoluteTime((CFDateRef)read) < 1.0);
    }
    else
    {
        check("modification-date-write", 0);
        check("modification-date-disk", 0);
        check("modification-date-read", 0);
    }

    if (lstat(TESTFILE, &st) == 0)
    {
        time_t old_atime = st.st_atimespec.tv_sec;
        check("access-date-write", set_date(url2, kCFURLContentAccessDateKey, future));
        check("access-date-disk", lstat(TESTFILE, &st) == 0 && st.st_atimespec.tv_sec != old_atime);
        read = get_prop(url1, kCFURLContentAccessDateKey);
        check("access-date-read", read && CFGetTypeID(read) == CFDateGetTypeID() &&
            (CFDateGetAbsoluteTime((CFDateRef)read) - future < 1.0 &&
             future - CFDateGetAbsoluteTime((CFDateRef)read) < 1.0));
    }
    else
    {
        check("access-date-write", 0);
        check("access-date-disk", 0);
        check("access-date-read", 0);
    }

    chmod(TESTFILE, 0444);
    check("date-readonly-file", set_date(url1, kCFURLContentModificationDateKey, future + 60.0));
    chmod(TESTFILE, 0644);

    check("date-1969", set_date(url1, kCFURLContentModificationDateKey, -1009843200.0));
    check("date-1969-disk", lstat(TESTFILE, &st) == 0 && st.st_mtimespec.tv_sec < 0 &&
        st.st_mtimespec.tv_nsec >= 0);

    CFRelease(url1);
    CFRelease(url2);
}

static void test_flags(void)
{
    struct stat st;
    CFURLRef url1 = make_url(TESTFILE);
    CFURLRef url2 = make_url(TESTFILE);
    Boolean read_hidden, read_immutable;
    int works = 0;

    if (lstat(TESTFILE, &st) == 0)
    {
        u_long old = st.st_flags;
        works = (lchflags(TESTFILE, old | UF_HIDDEN) == 0);
        if (works)
            lchflags(TESTFILE, old);
        printf("GUEST-FACT lchflags %s errno=%d\n", works ? "works" : "unavailable", errno);
        printf("RESOURCE flags %s%s%s\n", works ? "stored" : "refused",
            works ? "" : " errno=", works ? "" : "45");
        fflush(stdout);
    }

    if (lstat(TESTFILE, &st) == 0)
    {
        u_long old = st.st_flags;
        CFTypeRef err = NULL;
        int ok = set_prop_err(url1, kCFURLIsHiddenKey, kCFBooleanTrue, &err);
        if (works)
        {
            check("hidden-write", ok);
            check("hidden-disk", lstat(TESTFILE, &st) == 0 && (st.st_flags & UF_HIDDEN) &&
                !(old & UF_HIDDEN));
            check("hidden-read", bool_value(url2, kCFURLIsHiddenKey, &read_hidden) && read_hidden);
        }
        else
        {
            check("hidden-write", !ok && error_is_cocoa(err) && error_code(err) == 45);
            check("hidden-disk", lstat(TESTFILE, &st) == 0 && !(st.st_flags & UF_HIDDEN));
            check("hidden-read", bool_value(url2, kCFURLIsHiddenKey, &read_hidden) && !read_hidden);
        }
        if (err) CFRelease(err);
    }
    else
    {
        check("hidden-write", 0);
        check("hidden-disk", 0);
        check("hidden-read", 0);
    }

    if (lstat(TESTFILE, &st) == 0)
    {
        u_long old = st.st_flags;
        CFTypeRef err = NULL;
        int ok = set_prop_err(url1, kCFURLIsUserImmutableKey, kCFBooleanTrue, &err);
        if (works)
        {
            check("immutable-write", ok);
            check("immutable-disk", lstat(TESTFILE, &st) == 0 && (st.st_flags & UF_IMMUTABLE) &&
                !(old & UF_IMMUTABLE) && (st.st_flags & UF_HIDDEN));
            check("immutable-read", bool_value(url2, kCFURLIsUserImmutableKey, &read_immutable) &&
                read_immutable);
            check("immutable-clear", set_bool(url1, kCFURLIsUserImmutableKey, false));
            check("hidden-clear", set_bool(url1, kCFURLIsHiddenKey, false));
        }
        else
        {
            check("immutable-write", !ok && error_is_cocoa(err) && error_code(err) == 45);
            check("immutable-disk", lstat(TESTFILE, &st) == 0 && !(st.st_flags & UF_IMMUTABLE));
            check("immutable-read", bool_value(url2, kCFURLIsUserImmutableKey, &read_immutable) &&
                !read_immutable);
            // the flags are clear already, so there is nothing to ask the file system for
            check("immutable-clear", set_bool(url1, kCFURLIsUserImmutableKey, false));
            check("hidden-clear", set_bool(url1, kCFURLIsHiddenKey, false));
        }
        if (err) CFRelease(err);
    }
    else
    {
        check("immutable-write", 0);
        check("immutable-disk", 0);
        check("immutable-read", 0);
        check("immutable-clear", 0);
        check("hidden-clear", 0);
    }

    check("hidden-clear-plain", set_bool(url1, kCFURLIsHiddenKey, false));
    check("immutable-clear-plain", set_bool(url1, kCFURLIsUserImmutableKey, false));

    CFRelease(url1);
    CFRelease(url2);
}

static void test_backup(void)
{
    CFURLRef url1 = make_url(TESTFILE);
    CFURLRef url2 = make_url(TESTFILE);
    char value[4096];
    ssize_t n;
    Boolean read;

    check("backup-exclude-write", set_bool(url1, kCFURLIsExcludedFromBackupKey, true));
    n = getxattr(TESTFILE, ATTR, value, sizeof(value), 0, 0);
    check("backup-exclude-disk", n > 0 && memmem(value, (size_t)n, "com.apple.backupd", 17) != NULL);
    check("backup-exclude-read", bool_value(url2, kCFURLIsExcludedFromBackupKey, &read) && read);

    check("backup-remove-write", set_bool(url1, kCFURLIsExcludedFromBackupKey, false));
    n = getxattr(TESTFILE, ATTR, value, sizeof(value), 0, 0);
    check("backup-remove-disk", n == -1 && errno == ENOATTR);
    // an address remembers what it has read: ask the disk through a new one
    CFRelease(url2);
    url2 = make_url(TESTFILE);
    check("backup-remove-read", bool_value(url2, kCFURLIsExcludedFromBackupKey, &read) && !read);

    check("backup-remove-none", set_bool(url1, kCFURLIsExcludedFromBackupKey, false));
    CFRelease(url2);
    url2 = make_url(TESTFILE);
    check("backup-remove-none-read", bool_value(url2, kCFURLIsExcludedFromBackupKey, &read) && !read);

    CFRelease(url1);
    CFRelease(url2);
}

static void test_name(void)
{
    char newpath[1024], occupied[1024], dangling[1024];
    snprintf(newpath, sizeof(newpath), "%s/renamed", TESTDIR);
    snprintf(occupied, sizeof(occupied), "%s/occupied", TESTDIR);
    snprintf(dangling, sizeof(dangling), "%s/dangling", TESTDIR);
    struct stat st;
    CFURLRef url1 = make_url(TESTFILE);
    CFURLRef url2 = make_url(newpath);
    CFTypeRef read;
    CFTypeRef err;
    int fd;

    unlink(newpath);
    check("name-write", set_name(url1, "renamed"));
    check("name-disk", lstat(newpath, &st) == 0 && lstat(TESTFILE, &st) != 0);
    read = get_prop(url2, kCFURLNameKey);
    check("name-read", read && CFGetTypeID(read) == CFStringGetTypeID() &&
        CFStringGetLength((CFStringRef)read) == 7);
    CFRelease(url2);

    check("name-same", set_name(url2 = make_url(newpath), "renamed"));
    CFRelease(url2);

    mkdir(TESTDIR "/folder", 0755);
    url2 = make_url_of(TESTDIR "/folder", 1);
    check("name-folder", set_name(url2, "folder-2") && lstat(TESTDIR "/folder-2", &st) == 0 && S_ISDIR(st.st_mode));
    CFRelease(url2);
    rmdir(TESTDIR "/folder");
    rmdir(TESTDIR "/folder-2");

    fd = open("/url-values-root", O_CREAT | O_WRONLY, 0644);
    if (fd >= 0)
    {
        close(fd);
        check("name-same-in-root", set_name(url2 = make_url("/url-values-root"), "url-values-root"));
        CFRelease(url2);
        check("name-in-root", set_name(url2 = make_url("/url-values-root"), "url-values-root-2") &&
            lstat("/url-values-root-2", &st) == 0 && lstat("/url-values-root", &st) != 0);
        CFRelease(url2);
        unlink("/url-values-root");
        unlink("/url-values-root-2");
    }
    else
        printf("GUEST-FACT the root directory takes no file errno=%d\n", errno);

    err = NULL;
    check("name-slash", !set_name_err(url1, "sub/file", &err) &&
        error_is_cocoa(err) && CFErrorGetCode(err) == 512);
    if (err) CFRelease(err);

    fd = open(occupied, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    write(fd, "keep", 4);
    close(fd);
    err = NULL;
    check("name-occupied", !set_name_err(url2 = make_url(newpath), "occupied", &err) &&
        error_is_cocoa(err) && error_code(err) == 17 && CFErrorGetCode(err) == 516);
    if (err) CFRelease(err);
    check("name-occupied-neighbor", lstat(occupied, &st) == 0 && st.st_size == 4 &&
        lstat(newpath, &st) == 0);
    CFRelease(url2);

    unlink(dangling);
    symlink(TESTDIR "/absent", dangling);
    err = NULL;
    check("name-dangling", !set_name_err(url2 = make_url(newpath), "dangling", &err) &&
        error_is_cocoa(err) && CFErrorGetCode(err) == 516);
    if (err) CFRelease(err);
    check("name-dangling-intact", lstat(dangling, &st) == 0 && S_ISLNK(st.st_mode) &&
        lstat(newpath, &st) == 0);
    CFRelease(url2);

    unlink(occupied);
    unlink(dangling);
    check("name-restore", set_name(url2 = make_url(newpath), "file"));
    CFRelease(url2);
    unlink(newpath);
    CFRelease(url1);
}

static void test_refusal(void)
{
    struct stat st;
    char rodir[1024], rofile[1024];
    snprintf(rodir, sizeof(rodir), "%s/readonly", TESTDIR);
    snprintf(rofile, sizeof(rofile), "%s/file", rodir);
    CFURLRef url = make_url(TESTFILE);
    CFTypeRef err = NULL;
    CFStringRef keys[1];
    CFTypeRef vals[1];
    CFDictionaryRef dict;
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent() + 3600.0;

    err = NULL;
    check("refusal-size-key", !set_prop_err(url, kCFURLFileSizeKey, (CFTypeRef)kCFBooleanTrue, &err) &&
        error_is_cocoa(err) && CFErrorGetCode(err) == 513);
    if (err) CFRelease(err);

    err = NULL;
    check("refusal-directory-key", !set_prop_err(url, kCFURLIsDirectoryKey, (CFTypeRef)kCFBooleanTrue, &err) &&
        error_is_cocoa(err) && CFErrorGetCode(err) == 513);
    if (err) CFRelease(err);

    err = NULL;
    check("refusal-resource-type-key", !set_prop_err(url, kCFURLFileResourceTypeKey,
        (CFTypeRef)kCFBooleanTrue, &err) && error_is_cocoa(err) && CFErrorGetCode(err) == 513);
    if (err) CFRelease(err);

    keys[0] = CFStringCreateWithCString(kCFAllocatorDefault, kCFURLContentModificationDateKey, kCFStringEncodingUTF8);
    CFDateRef date = CFDateCreate(kCFAllocatorDefault, now);
    vals[0] = (CFTypeRef)kCFBooleanTrue;
    dict = CFDictionaryCreate(kCFAllocatorDefault, (const void **)keys, (const void **)vals, 1,
        NULL, NULL);
    err = NULL;
    check("wrong-value-type", !CFURLSetResourcePropertiesForKeys(url, dict, (void **)&err) &&
        error_is_cocoa(err) && CFErrorGetCode(err) == 512);
    if (err) CFRelease(err);
    if (dict) CFRelease(dict);
    CFRelease(keys[0]);

    keys[0] = CFStringCreateWithCString(kCFAllocatorDefault, kCFURLContentModificationDateKey, kCFStringEncodingUTF8);
    vals[0] = (CFTypeRef)date;
    dict = CFDictionaryCreate(kCFAllocatorDefault, (const void **)keys, (const void **)vals, 1,
        NULL, NULL);
    err = NULL;
    check("properties-dict-iterates",
        CFURLSetResourcePropertiesForKeys(url, dict, (void **)&err) &&
        lstat(TESTFILE, &st) == 0 && st.st_mtimespec.tv_sec == (time_t)(now + 978307200.0));
    if (err) CFRelease(err);
    if (dict) CFRelease(dict);
    CFRelease(keys[0]);

    err = NULL;
    CFURLRef missing = make_url(TESTDIR "/absent");
    check("refusal-missing-file", !set_prop_err(missing, kCFURLContentModificationDateKey,
        (CFTypeRef)date, &err) && error_is_cocoa(err) && CFErrorGetCode(err) == 4 &&
        error_code(err) == ENOENT);
    if (err) CFRelease(err);
    CFRelease(missing);
    CFRelease(date);
    CFRelease(url);

    if (geteuid() == 0)
    {
        printf("GUEST-FACT euid=0 chmod cannot refuse the rename\n");
        fflush(stdout);
    }
    else
    {
        mkdir(rodir, 0555);
        chmod(rodir, 0555);
        int fd = open(rofile, O_CREAT | O_TRUNC | O_WRONLY, 0444);
        close(fd);
        err = NULL;
        url = make_url(rofile);
        check("refusal-readonly-dir", !set_name(url, "moved") &&
            error_is_cocoa(err) && CFErrorGetCode(err) == 513);
        if (err) CFRelease(err);
        CFRelease(url);
        chmod(rodir, 0777);
        unlink(rofile);
        rmdir(rodir);
    }
}

int main(void)
{
    if (!load_symbols())
    {
        printf("PROBE-FAIL url-values-to-disk-probe: CoreFoundation symbols not loaded\n");
        return 1;
    }

    mkdir(TESTDIR, 0777);
    int fd = open(TESTFILE, O_CREAT|O_TRUNC|O_WRONLY, 0644);
    close(fd);

    test_dates();
    test_flags();
    test_backup();
    test_name();
    test_refusal();

    unlink(TESTFILE);
    rmdir(TESTDIR);

    if (failed == 0)
        printf("PROBE-OK url-values-to-disk-probe: %d cases\n", total);
    else
        printf("PROBE-FAIL url-values-to-disk-probe: %d of %d cases failed\n", failed, total);
    return failed ? 1 : 0;
}
