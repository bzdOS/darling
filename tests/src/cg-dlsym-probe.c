/* cg-dlsym-probe: step-6 lens for missing kCGColorSpaceITUR_2100_PQ.
 * Probes dlopen/dlsym for the PQ symbol and a control symbol in CoreGraphics,
 * then probes the PQ symbol in CoreGraphicsExtras. Prints one VERDICT letter:
 *   (a) PQ ok via CoreGraphics dlsym (identity)
 *   (b/c) PQ fail but CGColorSpaceCreateDeviceRGB ok (export/alias class)
 *   (c) both fail
 * Run under launch-dynamic with PROVENANCE from the caller. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdint.h>

/* dlsym() takes the C name and prepends '_' itself (dyld dlsym_internal:
 * underscoredName[0]='_'; strcpy(&underscoredName[1], symbolName)). The
 * caller here names the Mach-O symbol as it appears in the library
 * (_kCGColorSpaceITUR_2100_PQ), so strip exactly that one loader prefix
 * before the call; passing the underscored name searches for "__kCG...". */
static int probe_sym(void *h, const char *lib, const char *name)
{
	const char *cname = (name[0] == '_') ? name + 1 : name;
	void *p = dlsym(h, cname);
	if (p) {
		printf("DLSYM lib=%s sym=%s ok=1 ptr=%p\n", lib, name, p);
		return 1;
	} else {
		const char *e = dlerror();
		printf("DLSYM lib=%s sym=%s ok=0 err=%s\n", lib, name, e ? e : "(null)");
		return 0;
	}
}

int main(void)
{
	const char *cg_path = "/System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics";
	const char *extras_path = "/System/Library/PrivateFrameworks/CoreGraphicsExtras.framework/Versions/A/CoreGraphicsExtras";
	const char *extras_flat = "/usr/lib/CoreGraphicsExtras.dylib";
	const char *pq = "_kCGColorSpaceITUR_2100_PQ";
	const char *ctrl = "_CGColorSpaceCreateDeviceRGB";
	void *cg = NULL;
	void *extras = NULL;
	int cg_pq = 0;
	int cg_ctrl = 0;
	int ex_pq = 0;

	/* Preload Onyx2D if present; CG depends on it. */
	void *onyx = dlopen("/System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D", RTLD_NOW|RTLD_GLOBAL);
	if (!onyx) {
		const char *eo = dlerror();
		printf("DLOPEN lib=Onyx2D ok=0 err=%s\n", eo ? eo : "(null)");
	} else {
		printf("DLOPEN lib=Onyx2D ok=1 handle=%p\n", onyx);
	}

	cg = dlopen(cg_path, RTLD_NOW);
	if (!cg) {
		const char *e = dlerror();
		printf("DLOPEN lib=CoreGraphics mode=RTLD_NOW ok=0 err=%s\n", e ? e : "(null)");
		cg = dlopen(cg_path, RTLD_LAZY);
		if (!cg) {
			const char *e2 = dlerror();
			printf("DLOPEN lib=CoreGraphics mode=RTLD_LAZY ok=0 err=%s\n", e2 ? e2 : "(null)");
		} else {
			printf("DLOPEN lib=CoreGraphics mode=RTLD_LAZY ok=1 handle=%p\n", cg);
		}
	} else {
		printf("DLOPEN lib=CoreGraphics ok=1 handle=%p\n", cg);
		cg_pq = probe_sym(cg, "CoreGraphics", pq);
		cg_ctrl = probe_sym(cg, "CoreGraphics", ctrl);
	}

	extras = dlopen(extras_path, RTLD_NOW);
	if (!extras) {
		const char *e1 = dlerror();
		printf("DLOPEN lib=CoreGraphicsExtras ok=0 path=%s err=%s\n", extras_path, e1 ? e1 : "(null)");
		extras = dlopen(extras_flat, RTLD_NOW);
	}
	if (!extras) {
		const char *e2 = dlerror();
		printf("DLOPEN lib=CoreGraphicsExtras ok=0 path=%s err=%s\n", extras_flat, e2 ? e2 : "(null)");
	} else {
		printf("DLOPEN lib=CoreGraphicsExtras ok=1 handle=%p\n", extras);
		ex_pq = probe_sym(extras, "CoreGraphicsExtras", pq);
	}

	/* second-image control: is dlsym broken for every image or only CG?
	 * _O2AffineTransformMake is a known Onyx2D export (nm: T 0xd70). */
	if (onyx)
		probe_sym(onyx, "Onyx2D", "_O2AffineTransformMake");

	if (cg_pq) {
		printf("VERDICT letter=a class=identity (PQ dlsym ok via CoreGraphics; extras_pq=%d)\n", ex_pq);
	} else if (cg_ctrl) {
		printf("VERDICT letter=b/c class=PQ-miss+control-ok (PQ absent but CGColorSpaceCreateDeviceRGB resolves; extras_pq=%d)\n", ex_pq);
	} else {
		printf("VERDICT letter=c class=both-fail (PQ and CGColorSpaceCreateDeviceRGB both absent; extras_pq=%d)\n", ex_pq);
	}
	return 0;
}
