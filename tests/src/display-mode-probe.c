/* display-mode-probe: the current display mode is answered by the window-server backend and agrees with the
 * display bounds. Needs a Wayland compositor (WAYLAND_DISPLAY, XDG_RUNTIME_DIR).
 * The only link dependency is libSystem; libobjc, CoreFoundation, AppKit and CoreGraphics are loaded at
 * run time. Prints "DISPLAY <case> ok|FAIL" and then "PROBE-OK ..." or "PROBE-FAIL ..."; exit code 0 / 1.
 * A backend without the mode methods ends at "DISPLAY mode start" with an unrecognized selector. */
#include <stdio.h>
#include <stdint.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"

typedef struct { double x, y, w, h; } R;
typedef void *Ref;

static int bad;
static void res(const char *name, int ok)
{
	printf("DISPLAY %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	if (!ok)
		bad++;
}

int main(void)
{
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW);
	void *cf = dlopen(FW "CoreFoundation.framework/Versions/A/CoreFoundation", RTLD_NOW);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	void *cg = dlopen(FW "CoreGraphics.framework/Versions/A/CoreGraphics", RTLD_NOW);
	if (!objc || !cf || !appkit || !cg) {
		printf("PROBE-FAIL display-mode cannot load: %s\n", dlerror());
		return 1;
	}
	void *(*poolPush)(void) = (void *(*)(void))dlsym(objc, "objc_autoreleasePoolPush");
	if (poolPush)
		poolPush();
#define LOAD(lib, ret, name, args) \
	ret(*name) args = (ret(*) args)dlsym(lib, #name); \
	if (!name) { printf("PROBE-FAIL display-mode missing " #name "\n"); return 1; }
	LOAD(cg, uint32_t, CGMainDisplayID, (void))
	LOAD(cg, R, CGDisplayBounds, (uint32_t))
	LOAD(cg, Ref, CGDisplayCopyDisplayMode, (uint32_t))
	LOAD(cg, size_t, CGDisplayModeGetWidth, (Ref))
	LOAD(cg, size_t, CGDisplayModeGetHeight, (Ref))
	LOAD(cg, double, CGDisplayModeGetRefreshRate, (Ref))
	LOAD(cg, Ref, CGDisplayCopyAllDisplayModes, (uint32_t, Ref))
	LOAD(cg, int32_t, CGDisplaySetDisplayMode, (uint32_t, Ref, Ref))
	LOAD(cf, long, CFArrayGetCount, (Ref))

	uint32_t display = CGMainDisplayID();
	R bounds = CGDisplayBounds(display);
	printf("DISPLAY info id=%u bounds=%.0fx%.0f\n", display, bounds.w, bounds.h);
	res("main-display", display != 0 && bounds.w > 0 && bounds.h > 0);

	printf("DISPLAY mode start\n");
	fflush(stdout);
	Ref mode = CGDisplayCopyDisplayMode(display);
	res("mode", mode != 0);
	if (mode) {
		size_t w = CGDisplayModeGetWidth(mode), h = CGDisplayModeGetHeight(mode);
		double hz = CGDisplayModeGetRefreshRate(mode);
		printf("DISPLAY info mode=%zux%zu refresh=%.3f\n", w, h, hz);
		res("mode-matches-bounds", w == (size_t)bounds.w && h == (size_t)bounds.h);
		res("mode-refresh", hz >= 0 && hz < 1000);
		res("set-current-mode", CGDisplaySetDisplayMode(display, mode, 0) == 0);
	}
	res("no-mode-for-unknown-display", CGDisplayCopyDisplayMode(99) == 0);
	Ref all = CGDisplayCopyAllDisplayModes(display, 0);
	res("all-modes", all != 0 && CFArrayGetCount(all) == 1);

	printf("%s display-mode fail=%d\n", bad ? "PROBE-FAIL" : "PROBE-OK", bad);
	fflush(stdout);
	return bad != 0;
}
