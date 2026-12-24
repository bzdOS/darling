/* framework-short-path-probe.c - a framework opens by its short path as by its versioned one.
 * START_AI_HEADER
 * MODULE: tests/src/framework-short-path-probe.c
 * PURPOSE: on macOS X.framework/X is a symlink into Versions/<v>, and programs dlopen that name; a framework
 *   installed without the link cannot be opened by it.
 * INTERFACE: sh build-freebsd/guest-probe.sh framework-short-path-probe 60
 *   PROBE-OK framework-short-path: <N> frameworks
 *   PROBE-FAIL framework-short-path: <failed> of <N> (every failed framework has its own FSP line above)
 * CONTRACT: both paths give one image: dlsym() of a symbol of the framework returns one address through both
 *   handles, and dladdr() puts that address into the framework.
 * END_AI_HEADER */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

/* the frameworks which this tree builds itself; the ones installed by cmake come with the links */
static const struct {
	const char *dir, *name, *version, *symbol;
} list[] = {
	{ "Frameworks", "CoreData", "A", "OBJC_CLASS_$_NSManagedObjectContext" },
	{ "Frameworks", "CoreGraphics", "A", "CGColorSpaceCreateDeviceRGB" },
	{ "Frameworks", "CoreText", "A", "CTFontCreateWithName" },
	{ "Frameworks", "Foundation", "C", "NSStringFromClass" },
	{ "Frameworks", "IOKit", "A", "IOServiceMatching" },
	{ "Frameworks", "ImageIO", "A", "CGImageDestinationCopyTypeIdentifiers" },
	{ "Frameworks", "LaunchServices", "A", "LSFindApplicationForInfo" },
	{ "Frameworks", "QuartzCore", "A", "CACurrentMediaTime" },
	{ "PrivateFrameworks", "Onyx2D", "A", "O2AffineTransformConcat" },
};

/* START_ONE_IMAGE */
/* what is wrong with framework i, or NULL; the text lives until the next call */
static const char *wrong(int i)
{
	static char why[768];
	char shortp[256], full[256], own[96];
	Dl_info info;

	snprintf(shortp, sizeof shortp, "/System/Library/%s/%s.framework/%s",
	    list[i].dir, list[i].name, list[i].name);
	snprintf(full, sizeof full, "/System/Library/%s/%s.framework/Versions/%s/%s",
	    list[i].dir, list[i].name, list[i].version, list[i].name);
	snprintf(own, sizeof own, "/%s.framework/", list[i].name);

	/* the short path first: opened after the other one it could be answered from what is loaded */
	void *by_short = dlopen(shortp, RTLD_NOW);
	if (!by_short) {
		const char *e = dlerror();
		snprintf(why, sizeof why, "short path does not open: %.600s", e ? e : "?");
		return why;
	}
	void *by_full = dlopen(full, RTLD_NOW);
	if (!by_full) {
		const char *e = dlerror();
		snprintf(why, sizeof why, "versioned path does not open: %.600s", e ? e : "?");
		return why;
	}
	void *a = dlsym(by_short, list[i].symbol), *b = dlsym(by_full, list[i].symbol);
	if (!a || !b)
		snprintf(why, sizeof why, "no %s (short %p, versioned %p)", list[i].symbol, a, b);
	else if (a != b)
		snprintf(why, sizeof why, "two images: %s is at %p and at %p", list[i].symbol, a, b);
	else if (!dladdr(a, &info) || !info.dli_fname || !strstr(info.dli_fname, own))
		snprintf(why, sizeof why, "%s is not in the framework", list[i].symbol);
	else
		return NULL;
	return why;
}
/* END_ONE_IMAGE */

int main(void)
{
	int n = sizeof list / sizeof list[0], failed = 0;

	for (int i = 0; i < n; i++) {
		const char *why = wrong(i);

		if (why) {
			failed++;
			printf("FSP %s: %s\n", list[i].name, why);
		} else
			printf("FSP %s: one image\n", list[i].name);
		fflush(stdout);
	}
	if (failed)
		printf("PROBE-FAIL framework-short-path: %d of %d\n", failed, n);
	else
		printf("PROBE-OK framework-short-path: %d frameworks\n", n);
	fflush(stdout);
	return failed != 0;
}
