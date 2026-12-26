#include "NSInvocationABI.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void ___invoke__(void *imp, void *retdata, void *frame, size_t len, const char *rettype);
extern void __CF_forwarding_prep_0(void);
extern void __CF_forwarding_prep_1(void);
extern void ___objc_personality_v0(void);
extern void _objc_msgSend(void);
extern void _objc_msgSend_stret(void);
extern void ___block_forwarding__(void *);
extern int host_invoke_with_regs(void *imp, void *retdata, void *args,
                                 size_t frame_length, const char *rettype);
void _NSInvocationABIPackReturn(const char *type, const void *block, void *retdata);

struct LL { long a, b; };
struct DD { double x, y; };
struct DL { double d; long l; };
struct FF { float x, y; };
struct A4 { double a[4]; };
struct C3 { char c[3]; };
struct NR { unsigned long loc, len; };
struct NSRect4 { double x, y, w, h; };
struct LD { long double v; };

static int target_ret_i(void) { return -123456; }
static signed char target_ret_B(void) { return 1; }
static float target_ret_f(void) { return 36.25f; }
static double target_ret_d(void) { return 36.25; }
static long double target_ret_D(void) { return 123.456L; }
static struct LL target_ret_LL(void) { struct LL v = { 0x1122334455667788L, 0x99aabbccddeeff00L }; return v; }
static struct DD target_ret_DD(void) { struct DD v = { 1.5, -2.25 }; return v; }
static struct DL target_ret_DL(void) { struct DL v = { 3.75, 0x123456789abcdef0L }; return v; }
static struct FF target_ret_FF(void) { struct FF v = { 1.25f, -2.5f }; return v; }
static struct A4 target_ret_A4(void) { struct A4 v = { { 1.0, 2.0, 3.0, 4.0 } }; return v; }
static struct C3 target_ret_C3(void) { struct C3 v = { { 'a', 'b', 'c' } }; return v; }
static struct LD target_ret_LD(void) { struct LD v = { 123.456L }; return v; }
static struct NSRect4 target_ret_NSRect_args(void *self, struct NSRect4 r, double d)
{
    (void)self;
    struct NSRect4 v = { r.x + d, r.y + 2 * d, r.w + 3 * d, r.h + 4 * d };
    return v;
}
static struct A4 target_ret_A4_6int(int a1, int a2, int a3, int a4, int a5, int a6)
{
    struct A4 v = { { (double)a1, (double)a2, (double)a3, (double)(a1 + a2 + a3 + a4 + a5 + a6) } };
    return v;
}
static struct A4 target_ret_A4_double(double d)
{
    struct A4 v = { { d, 2 * d, 3 * d, 4 * d } };
    return v;
}

static int target_args8int(int a1, int a2, int a3, int a4, int a5, int a6, int a7, int a8)
{
    return a1 + 2 * a2 + 3 * a3 + 4 * a4 + 5 * a5 + 6 * a6 + 7 * a7 + 8 * a8;
}
static double target_args9double(double a1, double a2, double a3, double a4,
                                 double a5, double a6, double a7, double a8, double a9)
{
    return a1 + 2 * a2 + 3 * a3 + 4 * a4 + 5 * a5 + 6 * a6 + 7 * a7 + 8 * a8 + 9 * a9;
}
static double target_6d_FF(double a1, double a2, double a3, double a4, double a5, double a6, struct FF p)
{
    return a1 + a2 + a3 + a4 + a5 + a6 + 10.0 * p.x + 100.0 * p.y;
}
static double target_7d_DD(double a1, double a2, double a3, double a4,
                           double a5, double a6, double a7, struct DD p)
{
    return a1 + a2 + a3 + a4 + a5 + a6 + a7 + p.x + 10.0 * p.y;
}
static double target_DL_int(struct DL v, int k)
{
    return v.d + (double)v.l + (double)k;
}
static int target_qualifiers(int a, double b, struct FF p)
{
    return a + (int)b + (int)(p.x + p.y);
}

#ifdef OLD_ABI
static size_t abi_align_old(size_t v, size_t a)
{
    return a ? (v + a - 1) & ~(a - 1) : v;
}

static int old_layout(const char *const *types, size_t count, NSInvABILayout *out, char *err, size_t errlen)
{
    memset(out, 0, sizeof(*out));
    NSInvABIType ret;
    if (NSInvocationABIClassify(types[0], &ret, err, errlen) != 0)
        return -1;
    out->ret = ret;
    size_t frameSize = abi_align_old(ret.size, ret.alignment < (size_t)sizeof(int) ? (size_t)sizeof(int) : ret.alignment);
    unsigned short gp = 0, sse = 0;
    size_t len = NSINV_ABI_FRAME_BASE;
    if (*types[0] == '{' && frameSize > sizeof(int))
    {
        out->stret = 1;
        gp++;
    }
    for (size_t i = 0; i < count; i++)
    {
        NSInvABIType t;
        if (NSInvocationABIClassify(types[i + 1], &t, err, errlen) != 0)
            return -1;
        out->args[i] = t;
        size_t align = t.alignment < (size_t)sizeof(int) ? (size_t)sizeof(int) : t.alignment;
        size_t fs = abi_align_old(t.size, align);
        const char *ct = types[i + 1];
        if (ct[0] == 'f' || ct[0] == 'd')
        {
            unsigned short need = abi_align_old(fs, 16) / 16;
            if (sse + need > 8)
            {
                out->args[i].offset = len;
                len += fs;
            }
            else
            {
                out->args[i].offset = 0x30 + sse * 16;
                sse += need;
            }
        }
        else
        {
            unsigned short need = abi_align_old(fs, 8) / 8;
            if (gp + need > 6 || fs > 16)
            {
                out->args[i].offset = len;
                len += fs;
            }
            else
            {
                out->args[i].offset = gp * 8;
                gp += need;
            }
        }
        out->args[i].partCount = 1;
        out->args[i].parts[0].frame_offset = out->args[i].offset;
        out->args[i].parts[0].value_offset = 0;
        out->args[i].parts[0].size = t.size;
        out->args[i].parts[0].cls = NSINV_MEMORY;
    }
    out->count = count;
    out->frameLength = len;
    out->varargsSSE = 0;
    return 0;
}

#define ABI_LAYOUT old_layout
#else
#define ABI_LAYOUT NSInvocationABILayoutArgs
#endif

static int fails, total;
static void report(const char *name, int ok, const char *detail)
{
    total++;
    if (!ok)
        fails++;
    printf("%s %s%s%s\n", ok ? "ABI-OK" : "ABI-FAIL", name, detail ? " " : "", detail ? detail : "");
    fflush(stdout);
}

typedef struct {
    const char *name;
    const char *retType;
    const char *const argTypes[12];
    int nargs;
    void *imp;
    void *argValues[12];
    const void *want;
    size_t wantLen;
    int stret;
} abi_case;

static int run_forward(const abi_case *c)
{
    const char *types[NSINV_ABI_MAX_ARGS + 1];
    types[0] = c->retType;
    for (int i = 0; i < c->nargs; i++)
        types[i + 1] = c->argTypes[i];
    NSInvABILayout layout;
    char err[160];
    if (ABI_LAYOUT(types, (size_t)c->nargs, &layout, err, sizeof(err)) != 0)
    {
        report(c->name, 0, err);
        return 0;
    }
    if (c->stret && c->nargs > 0 && layout.args[0].offset == 0)
    {
        report(c->name, 0, "stret-gp-not-reserved");
        return 0;
    }
    unsigned char *frame = calloc(1, layout.frameLength + 64);
    unsigned char *retdata = calloc(1, 128);
    if (c->stret)
        memcpy(frame, &retdata, sizeof(retdata));
    for (int i = 0; i < c->nargs; i++)
        NSInvocationABICopyToFrame(&layout.args[i], frame, c->argValues[i]);
    frame[NSINV_ABI_AL_OFFSET] = 8;
    host_invoke_with_regs(c->imp, retdata, frame, layout.frameLength, c->retType);
    int ok = memcmp(retdata, c->want, c->wantLen) == 0;
    char detail[160] = "";
    if (!ok)
    {
        size_t n = c->wantLen < 32 ? c->wantLen : 32;
        for (size_t i = 0; i < n; i++)
            snprintf(detail + 2 * i, sizeof(detail) - 2 * i, "%02x", retdata[i]);
        const unsigned char *w = c->want;
        for (size_t i = 0; i < n; i++)
            snprintf(detail + 2 * n + 1 + 2 * i, sizeof(detail) - 2 * n - 1 - 2 * i, "%02x", w[i]);
        detail[2 * n] = '/';
    }
    report(c->name, ok, ok ? "" : detail);
    free(frame);
    free(retdata);
    return ok;
}

static const int a8[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
static const double d9[] = { 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0 };
static const struct FF arg_ff = { 1.25f, -2.5f };
static const struct DD arg_dd = { 3.5, -4.25 };
static const struct DL arg_dl = { 2.5, 100 };
static const struct NSRect4 arg_rect = { 1.0, 2.0, 3.0, 4.0 };
static const int a6[] = { 1, 2, 3, 4, 5, 6 };
static const double d_one = 3.5;

static const abi_case cases[] = {
    { "ret-int", "i", { 0 }, 0, (void *)target_ret_i, { 0 }, &(int){ -123456 }, sizeof(int), 0 },
    { "ret-BOOL", "B", { 0 }, 0, (void *)target_ret_B, { 0 }, &(signed char){ 1 }, 1, 0 },
    { "ret-float", "f", { 0 }, 0, (void *)target_ret_f, { 0 }, &(float){ 36.25f }, sizeof(float), 0 },
    { "ret-double", "d", { 0 }, 0, (void *)target_ret_d, { 0 }, &(double){ 36.25 }, sizeof(double), 0 },
    { "ret-long-double", "D", { 0 }, 0, (void *)target_ret_D, { 0 }, &(long double){ 123.456L }, 10, 0 },
    { "ret-LL", "{LL=qq}", { 0 }, 0, (void *)target_ret_LL, { 0 }, &(struct LL){ 0x1122334455667788L, 0x99aabbccddeeff00L }, sizeof(struct LL), 0 },
    { "ret-DD", "{DD=dd}", { 0 }, 0, (void *)target_ret_DD, { 0 }, &(struct DD){ 1.5, -2.25 }, sizeof(struct DD), 0 },
    { "ret-DL", "{DL=dq}", { 0 }, 0, (void *)target_ret_DL, { 0 }, &(struct DL){ 3.75, 0x123456789abcdef0L }, sizeof(struct DL), 0 },
    { "ret-FF", "{FF=ff}", { 0 }, 0, (void *)target_ret_FF, { 0 }, &(struct FF){ 1.25f, -2.5f }, sizeof(struct FF), 0 },
    { "ret-A4-stret", "{A4=[4d]}", { 0 }, 0, (void *)target_ret_A4, { 0 }, &(struct A4){ { 1.0, 2.0, 3.0, 4.0 } }, sizeof(struct A4), 1 },
    { "ret-C3", "{C3=[3c]}", { 0 }, 0, (void *)target_ret_C3, { 0 }, &(struct C3){ { 'a', 'b', 'c' } }, 3, 0 },
    { "ret-LD-x87", "{LD=D}", { 0 }, 0, (void *)target_ret_LD, { 0 }, &(struct LD){ 123.456L }, 10, 0 },
    { "ret-NSRect-args", "{NSRect=dddd}", { "@", "{NSRect=dddd}", "d" }, 3,
      (void *)target_ret_NSRect_args, { (void *)&arg_rect, (void *)&arg_rect, (void *)&d_one },
      &(struct NSRect4){ 4.5, 9.0, 13.5, 18.0 }, sizeof(struct NSRect4), 1 },
    { "ret-A4-stret-6int", "{A4=[4d]}", { "i", "i", "i", "i", "i", "i" }, 6,
      (void *)target_ret_A4_6int, { (void *)&a6[0], (void *)&a6[1], (void *)&a6[2],
                                    (void *)&a6[3], (void *)&a6[4], (void *)&a6[5] },
      &(struct A4){ { 1.0, 2.0, 3.0, 21.0 } }, sizeof(struct A4), 1 },
    { "ret-A4-stret-double", "{A4=[4d]}", { "d" }, 1,
      (void *)target_ret_A4_double, { (void *)&d_one },
      &(struct A4){ { 3.5, 7.0, 10.5, 14.0 } }, sizeof(struct A4), 1 },
    { "args-8int", "i", { "i", "i", "i", "i", "i", "i", "i", "i" }, 8,
      (void *)target_args8int, { (void *)&a8[0], (void *)&a8[1], (void *)&a8[2], (void *)&a8[3],
                                 (void *)&a8[4], (void *)&a8[5], (void *)&a8[6], (void *)&a8[7] },
      &(int){ 204 }, sizeof(int), 0 },
    { "args-9double", "d", { "d", "d", "d", "d", "d", "d", "d", "d", "d" }, 9,
      (void *)target_args9double, { (void *)&d9[0], (void *)&d9[1], (void *)&d9[2], (void *)&d9[3],
                                    (void *)&d9[4], (void *)&d9[5], (void *)&d9[6], (void *)&d9[7], (void *)&d9[8] },
      &(double){ 285.0 }, sizeof(double), 0 },
    { "args-6d-FF", "d", { "d", "d", "d", "d", "d", "d", "{FF=ff}" }, 7,
      (void *)target_6d_FF, { (void *)&d9[0], (void *)&d9[1], (void *)&d9[2], (void *)&d9[3],
                              (void *)&d9[4], (void *)&d9[5], (void *)&arg_ff },
      &(double){ 21.0 + 12.5 - 250.0 }, sizeof(double), 0 },
    { "args-7d-DD-stack", "d", { "d", "d", "d", "d", "d", "d", "d", "{DD=dd}" }, 8,
      (void *)target_7d_DD, { (void *)&d9[0], (void *)&d9[1], (void *)&d9[2], (void *)&d9[3],
                              (void *)&d9[4], (void *)&d9[5], (void *)&d9[6], (void *)&arg_dd },
      &(double){ 28.0 + 3.5 - 42.5 }, sizeof(double), 0 },
    { "args-DL-int", "d", { "{DL=dq}", "i" }, 2,
      (void *)target_DL_int, { (void *)&arg_dl, (void *)&a8[0] }, &(double){ 103.5 }, sizeof(double), 0 },
    { "args-qualifiers", "i", { "ri", "rd", "r{FF=ff}" }, 3,
      (void *)target_qualifiers, { (void *)&a8[0], (void *)&d9[0], (void *)&arg_ff },
      &(int){ 1 + 1 + (int)(1.25f - 2.5f) }, sizeof(int), 0 },
};

/* Reverse direction: clang caller -> __CF_forwarding_prep_0 -> ____forwarding___ stub -> target */
struct objc_sendv_margs { uintptr_t a[4]; uintptr_t stackArgs[]; };
static const char *const *g_types;
static size_t g_count;
static int g_case;
static const char *g_retType;
static void *g_target;

void *____forwarding___(struct objc_sendv_margs *args, void *returnStorage, int stret)
{
    NSInvABILayout layout;
    char err[160];
    ABI_LAYOUT(g_types, g_count, &layout, err, sizeof(err));
    void *vals[12];
    for (size_t i = 0; i < g_count; i++)
    {
        vals[i] = calloc(1, layout.args[i].size ? layout.args[i].size : 1);
        NSInvocationABICopyFromFrame(&layout.args[i], vals[i], (const void *)args->a);
    }
    unsigned char retbuf[32] = { 0 };
    switch (g_case)
    {
        case 0: { int v = ((int (*)(void))g_target)(); memcpy(retbuf, &v, sizeof(v)); break; }
        case 1: { double v = ((double (*)(void))g_target)(); memcpy(retbuf, &v, sizeof(v)); break; }
        case 2: { float v = ((float (*)(void))g_target)(); memcpy(retbuf, &v, sizeof(v)); break; }
        case 3: { long double v = ((long double (*)(void))g_target)(); memcpy(retbuf, &v, 10); break; }
        case 4: { struct DL v = ((struct DL (*)(void))g_target)(); memcpy(retbuf, &v, sizeof(v)); break; }
        case 5: { struct FF v = ((struct FF (*)(void))g_target)(); memcpy(retbuf, &v, sizeof(v)); break; }
        case 6: { struct LL v = ((struct LL (*)(void))g_target)(); memcpy(retbuf, &v, sizeof(v)); break; }
        case 7: {
            int (*f)(int,int,int,int,int,int,int,int) = g_target;
            int r = f(*(int *)vals[0], *(int *)vals[1], *(int *)vals[2], *(int *)vals[3],
                      *(int *)vals[4], *(int *)vals[5], *(int *)vals[6], *(int *)vals[7]);
            memcpy(retbuf, &r, sizeof(r));
            break;
        }
        case 11: { struct LD v = ((struct LD (*)(void))g_target)(); memcpy(retbuf, &v, sizeof(v)); break; }
        default: break;
    }
    for (size_t i = 0; i < g_count; i++)
        free(vals[i]);
    if (stret)
    {
        switch (g_case)
        {
            case 8: {
                int a[6];
                for (int i = 0; i < 6; i++)
                    NSInvocationABICopyFromFrame(&layout.args[i], &a[i], (const void *)args->a);
                struct A4 v = target_ret_A4_6int(a[0], a[1], a[2], a[3], a[4], a[5]);
                memcpy(returnStorage, &v, sizeof(v));
                break;
            }
            case 9: {
                void *self; struct NSRect4 r; double d;
                NSInvocationABICopyFromFrame(&layout.args[0], &self, (const void *)args->a);
                NSInvocationABICopyFromFrame(&layout.args[1], &r, (const void *)args->a);
                NSInvocationABICopyFromFrame(&layout.args[2], &d, (const void *)args->a);
                struct NSRect4 v = target_ret_NSRect_args(self, r, d);
                memcpy(returnStorage, &v, sizeof(v));
                break;
            }
            case 10: {
                double d;
                NSInvocationABICopyFromFrame(&layout.args[0], &d, (const void *)args->a);
                struct A4 v = target_ret_A4_double(d);
                memcpy(returnStorage, &v, sizeof(v));
                break;
            }
            default: break;
        }
        return NULL;
    }
#ifdef OLD_ABI
    memcpy(returnStorage, retbuf, layout.ret.size);
#else
    NSInvocationABIUnpackReturn(g_retType, retbuf, returnStorage);
#endif
    (void)stret;
    return NULL;
}

static int run_reverse(int id, const char *name, const char *retType,
                       const char *const *types, size_t count, void *target,
                       const void *want, size_t wantLen)
{
    if (id >= 8 && id <= 10)
    {
        NSInvABILayout pre;
        char err[160];
        if (ABI_LAYOUT(types, count, &pre, err, sizeof(err)) != 0 ||
            (count && pre.args[0].offset == 0))
        {
            report(name, 0, "stret-gp-not-reserved");
            return 0;
        }
    }
    g_types = types;
    g_count = count;
    g_case = id;
    g_retType = retType;
    g_target = target;
    unsigned char got[32] = { 0 };
    switch (id)
    {
        case 0: *(int *)got = ((int (*)(void))__CF_forwarding_prep_0)(); break;
        case 1: *(double *)got = ((double (*)(void))__CF_forwarding_prep_0)(); break;
        case 2: *(float *)got = ((float (*)(void))__CF_forwarding_prep_0)(); break;
        case 3: *(long double *)got = ((long double (*)(void))__CF_forwarding_prep_0)(); break;
        case 4: *(struct DL *)got = ((struct DL (*)(void))__CF_forwarding_prep_0)(); break;
        case 5: *(struct FF *)got = ((struct FF (*)(void))__CF_forwarding_prep_0)(); break;
        case 6: *(struct LL *)got = ((struct LL (*)(void))__CF_forwarding_prep_0)(); break;
        case 7: *(int *)got = ((int (*)(int,int,int,int,int,int,int,int))__CF_forwarding_prep_0)(1,2,3,4,5,6,7,8); break;
        case 8: {
            struct A4 v = ((struct A4 (*)(int,int,int,int,int,int))__CF_forwarding_prep_1)(1,2,3,4,5,6);
            memcpy(got, &v, sizeof(v));
            break;
        }
        case 9: {
            struct NSRect4 v = ((struct NSRect4 (*)(void *, struct NSRect4, double))__CF_forwarding_prep_1)((void *)&arg_rect, arg_rect, d_one);
            memcpy(got, &v, sizeof(v));
            break;
        }
        case 10: {
            struct A4 v = ((struct A4 (*)(double))__CF_forwarding_prep_1)(d_one);
            memcpy(got, &v, sizeof(v));
            break;
        }
        case 11: { struct LD v = ((struct LD (*)(void))__CF_forwarding_prep_0)(); memcpy(got, &v, sizeof(v)); break; }
        default: break;
    }
    int ok = memcmp(got, want, wantLen) == 0;
    char detail[160] = "";
    if (!ok)
    {
        size_t n = wantLen < 32 ? wantLen : 32;
        for (size_t i = 0; i < n; i++)
            snprintf(detail + 2 * i, sizeof(detail) - 2 * i, "%02x", got[i]);
    }
    report(name, ok, ok ? "" : detail);
    return ok;
}

static const char *const t_none[] = { "" };
static const char *const t_8int[] = { "i", "i", "i", "i", "i", "i", "i", "i", "i" };
static const char *const t_A4_6int[] = { "{A4=[4d]}", "i", "i", "i", "i", "i", "i" };
static const char *const t_NSRect_args[] = { "{NSRect=dddd}", "@", "{NSRect=dddd}", "d" };
static const char *const t_A4_double[] = { "{A4=[4d]}", "d" };
static const char *const t_LD[] = { "{LD=D}" };

static int check_classifier(void)
{
    NSInvABIType t;
    char err[128];
    int ok = 1;
    ok &= NSInvocationABIClassify("{S=^{B}dd}", &t, err, sizeof(err)) == 0 &&
          t.size == 24 && t.classes[0] == NSINV_MEMORY && t.stret == 0;
    ok &= NSInvocationABIClassify("{S=^{B}d}", &t, err, sizeof(err)) == 0 &&
          t.size == 16 && t.classes[0] == NSINV_INTEGER && t.classes[1] == NSINV_SSE;
    ok &= NSInvocationABIClassify("{BF=b1b31}", &t, err, sizeof(err)) == 0 &&
          t.size == 4 && t.classes[0] == NSINV_INTEGER;
    ok &= NSInvocationABIClassify("{LD=D}", &t, err, sizeof(err)) == 0 && t.x87 == 1;
    ok &= NSInvocationABIReturnUsesX87("{LD=D}") == 1 && NSInvocationABIReturnUsesX87("D") == 1 &&
          NSInvocationABIReturnUsesX87("d") == 0;
    ok &= NSInvocationABIClassify("A", &t, err, sizeof(err)) != 0 && strstr(err, "A") != NULL;
    ok &= NSInvocationABIClassify("j", &t, err, sizeof(err)) != 0 && strstr(err, "j") != NULL;
    ok &= NSInvocationABIClassify("![4i]", &t, err, sizeof(err)) != 0 && strstr(err, "![4i]") != NULL;
    ok &= NSInvocationABIClassify("{B}", &t, err, sizeof(err)) != 0 && strstr(err, "{B}") != NULL;

    const char *types[NSINV_ABI_MAX_ARGS + 2];
    types[0] = "i";
    for (size_t i = 0; i <= NSINV_ABI_MAX_ARGS; i++)
        types[i + 1] = "i";
    NSInvABILayout layout;
    ok &= NSInvocationABILayoutArgs(types, NSINV_ABI_MAX_ARGS + 1, &layout, err, sizeof(err)) != 0;

    const char *arr[] = { "i", "[4i]" };
    ok &= NSInvocationABILayoutArgs(arr, 1, &layout, err, sizeof(err)) == 0 &&
          layout.args[0].size == sizeof(void *) && layout.args[0].offset == 0;
    report("classifier-rules", ok, ok ? "" : "opaque/bitfield/array/limit/x87");
    return ok;
}

int main(void)
{
    char err[128];
    NSInvABIType bad;
    int unsupported = NSInvocationABIClassify("jd", &bad, err, sizeof(err)) != 0 &&
                      NSInvocationABIClassify("{Opaque}", &bad, err, sizeof(err)) != 0;
    report("unsupported-type-names", unsupported, unsupported ? "" : err);
    check_classifier();

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        run_forward(&cases[i]);

    run_reverse(0, "prep0-ret-int", "i", t_none, 0, (void *)target_ret_i, &(int){ -123456 }, sizeof(int));
    run_reverse(1, "prep0-ret-double", "d", t_none, 0, (void *)target_ret_d, &(double){ 36.25 }, sizeof(double));
    run_reverse(2, "prep0-ret-float", "f", t_none, 0, (void *)target_ret_f, &(float){ 36.25f }, sizeof(float));
    run_reverse(3, "prep0-ret-long-double", "D", t_none, 0, (void *)target_ret_D, &(long double){ 123.456L }, 10);
    run_reverse(4, "prep0-ret-DL", "{DL=dq}", t_none, 0, (void *)target_ret_DL,
                &(struct DL){ 3.75, 0x123456789abcdef0L }, sizeof(struct DL));
    run_reverse(5, "prep0-ret-FF", "{FF=ff}", t_none, 0, (void *)target_ret_FF,
                &(struct FF){ 1.25f, -2.5f }, sizeof(struct FF));
    run_reverse(6, "prep0-ret-LL", "{LL=qq}", t_none, 0, (void *)target_ret_LL,
                &(struct LL){ 0x1122334455667788L, 0x99aabbccddeeff00L }, sizeof(struct LL));
    run_reverse(7, "prep0-args-8int", "i", t_8int, 8, (void *)target_args8int, &(int){ 204 }, sizeof(int));
    run_reverse(11, "prep0-ret-LD-x87", "{LD=D}", t_LD, 0, (void *)target_ret_LD,
                &(struct LD){ 123.456L }, 10);
    run_reverse(8, "prep1-ret-A4-stret-6int", "{A4=[4d]}", t_A4_6int, 6,
                (void *)target_ret_A4_6int, &(struct A4){ { 1.0, 2.0, 3.0, 21.0 } }, sizeof(struct A4));
    run_reverse(9, "prep1-ret-NSRect-args", "{NSRect=dddd}", t_NSRect_args, 3,
                (void *)target_ret_NSRect_args,
                &(struct NSRect4){ 4.5, 9.0, 13.5, 18.0 }, sizeof(struct NSRect4));
    run_reverse(10, "prep1-ret-A4-stret-double", "{A4=[4d]}", t_A4_double, 1,
                (void *)target_ret_A4_double,
                &(struct A4){ { 3.5, 7.0, 10.5, 14.0 } }, sizeof(struct A4));

    printf("NSINVOKE-ARGS-TEST %s cases=%d failed=%d\n", fails ? "FAIL" : "pass", total, fails);
    fflush(stdout);
    return fails ? 1 : 0;
}
