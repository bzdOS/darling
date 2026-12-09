/* cg-bind-resolver-probe: step-8 lens for bind-time resolution of kCGColorSpaceITUR_2100_PQ.
 * Tests two-level bind of the PQ data symbol from CoreGraphicsExtras.dylib (ordinal 3 of Chrome imports).
 * If bind succeeds, prints pointer; if bind fails, dyld throws "Symbol not found" at load time.
 * Run under launch-dynamic with PROVENANCE from the caller. */
#include <stdio.h>

/* CFStringRef from CFBase.h: typedef const struct __CFString * CFStringRef; */
typedef const struct __CFString * CFStringRef;

/* Apple headers declare it as kCGColorSpaceITUR_2100_PQ (no leading underscore in C).
 * The compiler adds one underscore for the symbol: _kCGColorSpaceITUR_2100_PQ. */
extern const CFStringRef kCGColorSpaceITUR_2100_PQ;

int main(void)
{
    printf("BIND_PROBE sym=kCGColorSpaceITUR_2100_PQ ptr=%p\n", (const void *)kCGColorSpaceITUR_2100_PQ);
    if (kCGColorSpaceITUR_2100_PQ != NULL) {
        printf("BIND_PROBE RESULT ok class=bind-succeeded\n");
    } else {
        printf("BIND_PROBE RESULT FAIL class=bind-null\n");
    }
    return 0;
}
