/* cg-databind-probe: one-hypothesis lens, variant (b) for kCGColorSpaceITUR_2100_PQ.
 * The dlsym-by-handle path is already disproven as a global defect (letter=a: dlsym is
 * good on overlay images), so this probe does NOT call dlsym. It makes the symbols
 * ordinary imports and lets the loader bind them at load time:
 *   - _kCGColorSpaceITUR_2100_PQ : data import from CoreGraphics (undefined, bound by the loader)
 *   - _kCGColorSpaceDisplayP3 : data import, control (a known CoreGraphics data export)
 *   - CGColorSpaceCreateDeviceRGB : functional import, control (a known CoreGraphics function)
 * C names in the source carry no leading '_': the compiler adds it for the Mach-O symbol.
 * Prints one BIND-DATA line per symbol; ok=0 prints the loader's error verbatim.
 * Run under launch-dynamic with PROVENANCE from the caller. */
#include <stdio.h>

/* CFStringRef from CFBase.h: typedef const struct __CFString * CFStringRef; */
typedef const struct __CFString * CFStringRef;

/* Data imports, weak so the probe still starts and prints a line if one does not bind:
 * a strongly-undefined data symbol that misses would kill the process at load time
 * with only the loader's message, and the probe's own BIND-DATA line would never print. */
extern const CFStringRef kCGColorSpaceITUR_2100_PQ __attribute__((weak_import));
extern const CFStringRef kCGColorSpaceDisplayP3 __attribute__((weak_import));

/* Functional import control: same CoreGraphics export, called normally. */
extern CFStringRef CGColorSpaceCreateDeviceRGB(void);

static void report_data(const char *name, const CFStringRef *slot)
{
	if (slot != NULL && *slot != NULL) {
		printf("BIND-DATA sym=%s ok=1 ptr=%p\n", name, (const void *)*slot);
	} else if (slot == NULL) {
		printf("BIND-DATA sym=%s ok=0 err=symbol not found (bind wrote no slot)\n", name);
	} else {
		printf("BIND-DATA sym=%s ok=0 err=slot bound to NULL\n", name);
	}
}

int main(void)
{
	CFStringRef fn = CGColorSpaceCreateDeviceRGB();

	printf("BIND-FUNC sym=CGColorSpaceCreateDeviceRGB ok=%d ptr=%p\n",
	       fn != NULL, (const void *)fn);
	report_data("kCGColorSpaceITUR_2100_PQ", &kCGColorSpaceITUR_2100_PQ);
	report_data("kCGColorSpaceDisplayP3", &kCGColorSpaceDisplayP3);
	return 0;
}
