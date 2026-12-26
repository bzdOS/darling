#include "NSInvocationABI.h"

#include <stdio.h>
#include <string.h>

static int fails = 0;
static int total = 0;

static void check(const char *id, const char *const *types, size_t argc,
                  int stret, size_t frameLength, const size_t *offsets)
{
    NSInvABILayout layout;
    char err[128];
    int ok = NSInvocationABILayoutArgs(types, argc, &layout, err, sizeof(err)) == 0 &&
             layout.stret == stret && layout.frameLength == frameLength &&
             layout.count == argc;
    for (size_t i = 0; ok && i < argc; i++)
        ok = layout.args[i].offset == offsets[i] &&
             layout.args[i].partCount == 1 &&
             layout.args[i].parts[0].frame_offset == offsets[i];
    total++;
    if (!ok)
        fails++;
    printf("%s I386-LAYOUT %s stret=%d len=%zu offsets=", ok ? "ABI-OK" : "ABI-FAIL",
           id, layout.stret, layout.frameLength);
    for (size_t i = 0; i < argc; i++)
        printf("%zu%s", layout.args[i].offset, i + 1 < argc ? "," : "");
    printf(" want=%d/%zu", stret, frameLength);
    for (size_t i = 0; i < argc; i++)
        printf("%s%zu", i ? "," : "/", offsets[i]);
    printf("\n");
}

int main(void)
{
    {
        const char *const t[] = { "v", "@", ":", "@" };
        const size_t off[] = { 0, 4, 8 };
        check("v@:id", t, 3, 0, 12, off);
    }
    {
        const char *const t[] = { "{NSRect=ffff}", "@", ":" };
        const size_t off[] = { 4, 8 };
        check("NSRect-stret", t, 2, 1, 12, off);
    }
    {
        const char *const t[] = { "i", "@", ":", "{NSPoint=ff}", "q" };
        const size_t off[] = { 0, 4, 8, 16 };
        check("NSPoint-q", t, 4, 0, 24, off);
    }
    printf("I386-LAYOUT-TEST %s cases=%d failed=%d\n", fails ? "FAIL" : "pass", total, fails);
    return fails ? 1 : 0;
}
