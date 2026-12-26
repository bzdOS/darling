#include "NSInvocationABI.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "stret-decision.inc"

#define GUARD 64
#define GUARD_BYTE 0xA5

int NSInvocationABILayoutArgsWithStret(const char *const *types, size_t count,
                                       int stret, NSInvABILayout *out,
                                       char *err, size_t errlen);

struct stret_case {
    const char *name;
    const char *retType;
    const char *const argTypes[4];
    size_t nargs;
    size_t size;
    int stret;
    int expectStret;
    int expectArg0Offset;
};

static const struct stret_case cases[] = {
    { "stret-8-int",   "{Q=q}", { 0 }, 0, 8, 1, 1, -1 },
    { "stret-8-sse",   "{D=d}", { 0 }, 0, 8, 1, 1, -1 },
    { "stret-16-int",  "{QQ=qq}", { 0 }, 0, 16, 1, 1, -1 },
    { "stret-16-sse",  "{DD=dd}", { 0 }, 0, 16, 1, 1, -1 },
    { "stret-16-mix",  "{DL=dq}", { 0 }, 0, 16, 1, 1, -1 },
    { "stret-24-int",  "{QQQ=qqq}", { 0 }, 0, 24, 1, 1, -1 },
    { "stret-24-sse",  "{DDD=ddd}", { 0 }, 0, 24, 1, 1, -1 },
    { "stret-24-mix",  "{DLD=dqd}", { 0 }, 0, 24, 1, 1, -1 },
    { "stret-32-int",  "{QQQQ=qqqq}", { 0 }, 0, 32, 1, 1, -1 },
    { "stret-32-sse",  "{DDDD=dddd}", { 0 }, 0, 32, 1, 1, -1 },
    { "stret-32-mix",  "{DDQQ=ddqq}", { 0 }, 0, 32, 1, 1, -1 },
    { "stret-16-sse-arg", "{DD=dd}", { "i" }, 1, 16, 1, 1, 8 },
    { "reg-8-int",     "{Q=q}", { 0 }, 0, 8, 0, 0, -1 },
    { "reg-8-sse",     "{D=d}", { 0 }, 0, 8, 0, 0, -1 },
    { "reg-8-ff",      "{FF=ff}", { 0 }, 0, 8, 0, 0, -1 },
    { "reg-16-int",    "{QQ=qq}", { 0 }, 0, 16, 0, 0, -1 },
    { "reg-16-sse",    "{DD=dd}", { 0 }, 0, 16, 0, 0, -1 },
    { "reg-16-mix",    "{DL=dq}", { 0 }, 0, 16, 0, 0, -1 },
};

static int check_guards(const unsigned char *buf, size_t storageLen)
{
    for (size_t i = 0; i < GUARD; i++)
        if (buf[i] != GUARD_BYTE || buf[GUARD + storageLen + i] != GUARD_BYTE)
            return 0;
    return 1;
}

int main(void)
{
    int fails = 0;
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
    {
        const struct stret_case *t = &cases[c];
        const char *types[5];
        types[0] = t->retType;
        for (size_t i = 0; i < t->nargs; i++)
            types[i + 1] = t->argTypes[i];
        NSInvABILayout layout;
        char err[160];
        if (NSInvocationABILayoutArgsWithStret(types, t->nargs, t->stret,
                                               &layout, err, sizeof(err)) != 0)
        {
            printf("STRET-GUARD-FAIL %s layout: %s\n", t->name, err);
            fails++;
            continue;
        }
        int layoutOk = (layout.stret == t->expectStret) &&
                       (layout.ret.size == t->size) &&
                       (t->expectArg0Offset < 0 ||
                        (t->nargs > 0 && layout.args[0].offset == (size_t)t->expectArg0Offset));
        if (!layoutOk)
        {
            printf("STRET-GUARD-FAIL %s layout stret=%d size=%zu arg0=%zu\n",
                   t->name, layout.stret, layout.ret.size,
                   t->nargs ? layout.args[0].offset : (size_t)0);
            fails++;
            continue;
        }
        unsigned char want[32];
        for (size_t i = 0; i < t->size; i++)
            want[i] = (unsigned char)(0x11 + i + c * 7);
        size_t storageLen = t->stret ? t->size : 64;
        unsigned char buf[GUARD + 64 + GUARD];
        memset(buf, GUARD_BYTE, sizeof(buf));
        unsigned char *storage = buf + GUARD;

        /* model [inv getReturnValue:dest]: contiguous memory form of ret.size bytes */
        if (NSForwardingUsesStret(t->stret, &layout))
        {
            memcpy(storage, want, layout.ret.size);
        }
        else
        {
            unsigned char retbuf[16] = { 0 };
            memcpy(retbuf, want, layout.ret.size);
            NSInvocationABIUnpackReturn(t->retType, retbuf, storage);
        }
        unsigned char expect[64] = { 0 };
        if (t->stret)
        {
            memcpy(expect, want, t->size);
        }
        else
        {
            int gp = 0, sse = 0;
            for (int i = 0; i < layout.ret.eightbytes; i++)
            {
                size_t n = t->size - (size_t)8 * i;
                if (n > 8)
                    n = 8;
                if (layout.ret.classes[i] == NSINV_INTEGER)
                    memcpy(expect + 8 * (gp++), want + 8 * i, n);
                else if (layout.ret.classes[i] == NSINV_SSE)
                    memcpy(expect + 16 + 16 * (sse++), want + 8 * i, n);
                else if (layout.ret.classes[i] == NSINV_X87)
                {
                    memcpy(expect + NSINV_ABI_RET_ST0, want + 8 * i, n < 10 ? n : 10);
                    expect[NSINV_ABI_RET_ST0_FLAG] = 1;
                }
            }
        }
        int guards = check_guards(buf, storageLen);
        int value = memcmp(storage, expect, storageLen) == 0;
        if (guards && value)
            printf("STRET-GUARD-OK %s size=%zu stret=%d\n", t->name, t->size, t->stret);
        else
        {
            size_t bad = 0;
            for (size_t i = 0; i < GUARD; i++)
                if (buf[i] != GUARD_BYTE || buf[GUARD + storageLen + i] != GUARD_BYTE)
                    bad++;
            printf("STRET-GUARD-FAIL %s size=%zu stret=%d guards_bad=%zu value=%d\n",
                   t->name, t->size, t->stret, bad, value);
            fails++;
        }
    }
    printf("NSINVOKE-STRET-GUARD-TEST %s cases=%zu failed=%d\n",
           fails ? "FAIL" : "pass", sizeof(cases) / sizeof(cases[0]), fails);
    return fails ? 1 : 0;
}
