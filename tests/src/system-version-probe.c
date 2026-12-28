/* system-version-probe: the guest has to know the version of its own system, the same one by every road.
 *
 * sysctl kern.osproductversion is the reference; no number is written here. The file, CoreFoundation's dictionary and
 * NSProcessInfo have to agree with it. Without the file NSProcessInfo answers 0.0.0, and every "at least" question is
 * answered no.
 *
 * PROBE-LINK: System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

typedef void *id;
typedef void *SEL;
typedef struct { long major, minor, patch; } Version;	/* NSOperatingSystemVersion, 24 bytes: returned through memory */

extern id objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern void objc_msgSend(void);
extern void objc_msgSend_stret(void);

#define MSG(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)

static int checks, failed;

static void check(const char *name, int ok, const char *got)
{
	checks++;
	if (!ok) failed++;
	printf("SYSTEM-VERSION %s %s got=%s\n", name, ok ? "ok" : "FAIL", got ? got : "nil");
	fflush(stdout);
}

static const char *utf8(id string)
{
	return string ? MSG(const char *)(string, sel_registerName("UTF8String")) : NULL;
}

static id literal(const char *text)
{
	return MSG(id, const char *)(objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), text);
}

static int at_least(id info, long major, long minor, long patch)
{
	Version v = { major, minor, patch };
	return MSG(signed char, Version)(info, sel_registerName("isOperatingSystemAtLeastVersion:"), v) != 0;
}

int main(void)
{
	char version[64] = "", build[64] = "", want[160], got[160];
	size_t size = sizeof version - 1;
	if (sysctlbyname("kern.osproductversion", version, &size, NULL, 0) != 0) version[0] = 0;
	size = sizeof build - 1;
	if (sysctlbyname("kern.osversion", build, &size, NULL, 0) != 0) build[0] = 0;
	check("sysctl-version", version[0] != 0, version);
	check("sysctl-build", build[0] != 0, build);
	Version ref = { 0, 0, 0 };
	sscanf(version, "%ld.%ld.%ld", &ref.major, &ref.minor, &ref.patch);

	id pool = MSG(id)(objc_getClass("NSAutoreleasePool"), sel_registerName("new"));
	SEL value = sel_registerName("objectForKey:");

	id file = MSG(id, id)(objc_getClass("NSDictionary"), sel_registerName("dictionaryWithContentsOfFile:"),
	    literal("/System/Library/CoreServices/SystemVersion.plist"));
	const char *text = file ? utf8(MSG(id, id)(file, value, literal("ProductVersion"))) : NULL;
	check("file-version", text && !strcmp(text, version), text);
	text = file ? utf8(MSG(id, id)(file, value, literal("ProductBuildVersion"))) : NULL;
	check("file-build", text && !strcmp(text, build), text);

	id (*copy)(void) = (id (*)(void))dlsym(RTLD_DEFAULT, "_CFCopySystemVersionDictionary");
	id dictionary = copy ? copy() : NULL;
	text = dictionary ? utf8(MSG(id, id)(dictionary, value, literal("ProductVersion"))) : NULL;
	check("cf-dictionary", text && !strcmp(text, version), text);

	id info = MSG(id)(objc_getClass("NSProcessInfo"), sel_registerName("processInfo"));
	Version v = ((Version (*)(id, SEL))objc_msgSend_stret)(info, sel_registerName("operatingSystemVersion"));
	snprintf(got, sizeof got, "%ld.%ld.%ld", v.major, v.minor, v.patch);
	check("process-info-numbers", ref.major > 0 && v.major == ref.major && v.minor == ref.minor && v.patch == ref.patch, got);

	snprintf(want, sizeof want, "Version %s (Build %s)", version, build);
	text = utf8(MSG(id)(info, sel_registerName("operatingSystemVersionString")));
	check("process-info-string", text && !strcmp(text, want), text);

	check("at-least-own", at_least(info, ref.major, ref.minor, ref.patch), "-");
	check("at-least-10.15", at_least(info, 10, 15, 0), "-");
	check("not-next-major", !at_least(info, ref.major + 1, 0, 0), "-");
	check("not-next-patch", !at_least(info, ref.major, ref.minor, ref.patch + 1), "-");

	MSG(void)(pool, sel_registerName("drain"));
	printf("PROBE-%s system-version-probe checks=%d failed=%d\n", failed ? "FAIL" : "OK", checks, failed);
	return failed != 0;
}
