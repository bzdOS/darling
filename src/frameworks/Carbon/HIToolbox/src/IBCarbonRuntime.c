#include <HIToolbox/IBCarbonRuntime.h>
#include <stdlib.h>
#include <stdio.h>

static int verbose = 0;

__attribute__((constructor))
static void initme(void) {
    verbose = getenv("STUB_VERBOSE") != NULL;
}


OSStatus CreateMenuBarFromNib(IBNibRef inNibRef, CFStringRef inName, Handle *outMenuBar)
{
    if (verbose) {
        fputs("STUB: CreateMenuBarFromNib\n", stderr);
    }

	return noErr;
}
OSStatus CreateMenuFromNib(IBNibRef inNibRef, CFStringRef inName, MenuRef *outMenuRef)
{
    if (verbose) {
        fputs("STUB: CreateMenuFromNib\n", stderr);
    }

	return noErr;
}
OSStatus CreateNibReference(CFStringRef inNibName, IBNibRef *outNibRef)
{
    if (verbose) {
        fputs("STUB: CreateNibReference\n", stderr);
    }

	return noErr;
}
OSStatus CreateNibReferenceWithCFBundle(CFBundleRef inBundle, CFStringRef inNibName, IBNibRef *outNibRef)
{
    if (verbose) {
        fputs("STUB: CreateNibReferenceWithCFBundle\n", stderr);
    }

	return noErr;
}
OSStatus CreateWindowFromNib(IBNibRef inNibRef, CFStringRef inName, WindowRef *outWindow)
{
    if (verbose) {
        fputs("STUB: CreateWindowFromNib\n", stderr);
    }

	return noErr;
}

void DisposeNibReference(IBNibRef inNibRef)
{
    if (verbose) {
        fputs("STUB: DisposeNibReference\n", stderr);
    }
}

OSStatus SetMenuBarFromNib(IBNibRef inNibRef, CFStringRef inName)
{
    if (verbose) {
        fputs("STUB: SetMenuBarFromNib\n", stderr);
    }

	return noErr;
}
