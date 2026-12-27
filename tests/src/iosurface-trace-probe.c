/* iosurface-trace-probe: two processes over one pool of NV12 IOSurfaces. The writer publishes a
 * frame number and slot; the reader copies the ordinary path and, on a mismatch, re-reads the
 * same surface under IOSurfaceLock read-only. With DARLING_IOSURFACE_TRACE set, every lock and
 * unlock appends a 64-byte record to the process's mmap ring for iosurface-trace-merge.py.
 * Diagnostic only: not registered in any gate list. Prints MISMATCH frame=.. copy=.. locked=..
 * and IOSURFACE-TRACE-PROBE frames=.. mismatches=..; exit 0 when both processes finish. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdatomic.h>
#include <dlfcn.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 0x0001
#define MAP_ANON 0x1000
#define MAP_FAILED ((void *)-1)
#define SURFACES 4
#define FRAMES 40
#define SPLIT_AT 30
#define LOCK_RO 1
#define LOCK_RW 0

extern void *mmap(void *, size_t, int, int, int, off_t);
extern int munmap(void *, size_t);
extern pid_t fork(void);
extern pid_t waitpid(pid_t, int *, int);

typedef void *id;
typedef void *SEL;
typedef void *(*msg_fn)(id, SEL, ...);
static msg_fn msg;
static id (*get_class)(const char *);
static SEL (*sel_register)(const char *);
#define C(n) get_class(n)
#define S(n) sel_register(n)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static void *(*surf_create)(void *);
static int (*surf_lock)(void *, unsigned int, unsigned int *);
static int (*surf_unlock)(void *, unsigned int, unsigned int *);
static void *(*surf_plane_base)(void *, size_t);
static size_t (*surf_plane_row)(void *, size_t);
static size_t (*surf_plane_height)(void *, size_t);
static uint32_t (*surf_seed)(void *);
static uint32_t (*surf_id)(void *);
static void **width_key, **height_key, **alloc_key, **format_key, **plane_info_key;
static void **plane_width_key, **plane_height_key, **plane_row_key, **plane_size_key, **plane_offset_key;

typedef struct {
    uint8_t y, u, v;
    int r, g, b;
} Color;
static const Color COLORS[5] = {
    { 81, 90, 240, 254, 0, 0 },
    { 145, 54, 34, 0, 254, 0 },
    { 41, 240, 110, 0, 0, 254 },
    { 235, 128, 128, 254, 254, 254 },
    { 16, 128, 128, 0, 0, 0 },
};

typedef struct {
    _Atomic uint32_t seq;
    _Atomic uint32_t frame;
    _Atomic uint32_t slot;
} Publication;

static void *need(void *lib, const char *name)
{
    void *p = dlsym(lib, name);
    if (p == NULL) {
        fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL symbol %s\n", name);
        exit(1);
    }
    return p;
}

static void *open_lib(const char *path)
{
    void *p = dlopen(path, 2);
    if (p == NULL) {
        fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL open %s\n", path);
        exit(1);
    }
    return p;
}

static id number(int value)
{
    return SEND(id, int)(C("NSNumber"), S("numberWithInt:"), value);
}

static void add_num(id dict, void **key, int value)
{
    SEND(void, void *, void *)(dict, S("setObject:forKey:"), number(value), *key);
}

static id make_plane(int width, int height, int offset)
{
    id d = SEND(id)(SEND(id)(C("NSMutableDictionary"), S("dictionary")), S("retain"));
    add_num(d, plane_width_key, width);
    add_num(d, plane_height_key, height);
    add_num(d, plane_row_key, width);
    add_num(d, plane_offset_key, offset);
    add_num(d, plane_size_key, width * height);
    return d;
}

static id make_surface(int width, int y_height, int uv_height)
{
    id props = SEND(id)(SEND(id)(C("NSMutableDictionary"), S("dictionary")), S("retain"));
    id planes = SEND(id)(SEND(id)(C("NSMutableArray"), S("array")), S("retain"));
    id y = make_plane(width, y_height, 0);
    id uv = make_plane(width, uv_height, width * y_height);
    id surf;

    SEND(void, void *)(planes, S("addObject:"), y);
    SEND(void, void *)(planes, S("addObject:"), uv);
    add_num(props, width_key, width);
    add_num(props, height_key, y_height);
    add_num(props, format_key, (int)'420v');
    add_num(props, alloc_key, width * (y_height + uv_height));
    SEND(void, void *, void *)(props, S("setObject:forKey:"), planes, *plane_info_key);
    surf = (id)surf_create((void *)props);
    SEND(void)(y, S("release"));
    SEND(void)(uv, S("release"));
    SEND(void)(planes, S("release"));
    SEND(void)(props, S("release"));
    if (surf == NULL) {
        fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL IOSurfaceCreate\n");
        exit(1);
    }
    return surf;
}

static void fill_plane(id surf, size_t plane, uint8_t a, uint8_t b)
{
    uint8_t *base = (uint8_t *)surf_plane_base(surf, plane);
    size_t row = surf_plane_row(surf, plane);
    size_t height = surf_plane_height(surf, plane);
    size_t y, x;

    if (base == NULL) {
        fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL plane base %zu\n", plane);
        exit(1);
    }
    for (y = 0; y < height; y++)
        for (x = 0; x < row; x += 2) {
            base[y * row + x] = a;
            if (x + 1 < row)
                base[y * row + x + 1] = b;
        }
}

static void read_sample(id surf, uint8_t y[8], uint8_t uv[8])
{
    size_t yrow = surf_plane_row(surf, 0), yheight = surf_plane_height(surf, 0);
    size_t uvrow = surf_plane_row(surf, 1), uvheight = surf_plane_height(surf, 1);
    uint8_t *ybase = (uint8_t *)surf_plane_base(surf, 0);
    uint8_t *uvbase = (uint8_t *)surf_plane_base(surf, 1);
    size_t yo = yrow * (yheight / 2) + yrow / 2;
    size_t uvo = uvrow * (uvheight / 2) + uvrow / 2;

    if (yo + 8 > yrow * yheight) yo = (yrow * yheight - 8) & ~(size_t)7;
    if (uvo + 8 > uvrow * uvheight) uvo = (uvrow * uvheight - 8) & ~(size_t)7;
    memcpy(y, ybase + yo, 8);
    memcpy(uv, uvbase + uvo, 8);
}

static void sample_rgb(const uint8_t y[8], const uint8_t uv[8], int rgb[3])
{
    double c = y[0] - 16.0, d = uv[0] - 128.0, e = uv[1] - 128.0;
    int v;

    v = (int)(1.164 * c + 1.596 * e + 0.5);
    rgb[0] = v < 0 ? 0 : (v > 255 ? 255 : v);
    v = (int)(1.164 * c - 0.392 * d - 0.813 * e + 0.5);
    rgb[1] = v < 0 ? 0 : (v > 255 ? 255 : v);
    v = (int)(1.164 * c + 2.017 * d + 0.5);
    rgb[2] = v < 0 ? 0 : (v > 255 ? 255 : v);
}

static void writer(id *surfaces, Publication *pub)
{
    int i;

    for (i = 0; i < FRAMES; i++) {
        int slot = i % SURFACES;
        Color c = COLORS[i % 5];
        id surf = surfaces[slot];
        unsigned int seed = 0;

        if (surf_lock(surf, LOCK_RW, &seed) != 0) {
            fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL writer lock %d\n", i);
            exit(1);
        }
        fill_plane(surf, 0, c.y, c.y);
        if (i >= SPLIT_AT) {
            /* split publication: Y and UV released separately, as on SwANGLE ReleaseTexImage */
            if (surf_unlock(surf, LOCK_RW, &seed) != 0) {
                fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL writer Y unlock %d\n", i);
                exit(1);
            }
            if (surf_lock(surf, LOCK_RW, &seed) != 0) {
                fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL writer UV lock %d\n", i);
                exit(1);
            }
        }
        fill_plane(surf, 1, c.u, c.v);
        if (surf_unlock(surf, LOCK_RW, &seed) != 0) {
            fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL writer unlock %d\n", i);
            exit(1);
        }
        printf("TRACE-PROBE-WRITE pid=%d frame=%d surface=%u seed=%u color=%d,%d,%d phase=%s\n",
               (int)getpid(), i, surf_id(surf), seed, c.r, c.g, c.b,
               i >= SPLIT_AT ? "split" : "whole");
        fflush(stdout);
        atomic_store_explicit(&pub->slot, (uint32_t)slot, memory_order_release);
        atomic_store_explicit(&pub->frame, (uint32_t)i, memory_order_release);
        atomic_store_explicit(&pub->seq, (uint32_t)(i + 1), memory_order_release);
    }
}

static int reader(id *surfaces, Publication *pub)
{
    int mismatches = 0, i;

    for (i = 0; i < FRAMES; i++) {
        uint32_t seq = 0, frame = 0, slot = 0;
        Color want;
        uint8_t y[8], uv[8], ly[8], luv[8];
        int copy[3], locked[3];
        id surf;

        while (atomic_load_explicit(&pub->seq, memory_order_acquire) < (uint32_t)(i + 1))
            ;
        frame = atomic_load_explicit(&pub->frame, memory_order_acquire);
        slot = atomic_load_explicit(&pub->slot, memory_order_acquire);
        if (slot >= SURFACES || frame != (uint32_t)i)
            break;
        want = COLORS[i % 5];
        surf = surfaces[slot];
        if (surf_lock(surf, LOCK_RO, NULL) != 0) {
            fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL reader lock %d\n", i);
            return 1;
        }
        read_sample(surf, y, uv);
        if (surf_unlock(surf, LOCK_RO, NULL) != 0) {
            fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL reader unlock %d\n", i);
            return 1;
        }
        sample_rgb(y, uv, copy);
        if (abs(copy[0] - want.r) > 24 || abs(copy[1] - want.g) > 24 || abs(copy[2] - want.b) > 24) {
            if (surf_lock(surf, LOCK_RO, NULL) != 0) {
                fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL relock %d\n", i);
                return 1;
            }
            read_sample(surf, ly, luv);
            if (surf_unlock(surf, LOCK_RO, NULL) != 0) {
                fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL relock unlock %d\n", i);
                return 1;
            }
            sample_rgb(ly, luv, locked);
            printf("MISMATCH frame=%d copy=%d,%d,%d locked=%d,%d,%d surface=%u\n",
                   (int)frame, copy[0], copy[1], copy[2], locked[0], locked[1], locked[2],
                   surf_id(surf));
            mismatches++;
        } else
            printf("TRACE-PROBE-READ pid=%d frame=%d surface=%u seed=%u color=%d,%d,%d\n",
                   (int)getpid(), (int)frame, surf_id(surf), surf_seed(surf),
                   copy[0], copy[1], copy[2]);
        fflush(stdout);
    }
    printf("IOSURFACE-TRACE-PROBE frames=%d mismatches=%d\n", i, mismatches);
    return 0;
}

int main(void)
{
    void *objc = open_lib("/usr/lib/libobjc.A.dylib");
    void *foundation = open_lib(FW "Foundation.framework/Versions/A/Foundation");
    void *io = open_lib(FW "IOSurface.framework/Versions/A/IOSurface");
    id surfaces[SURFACES];
    Publication *pub;
    pid_t child, parent = getpid();
    int status = 0, i, rc;

    if (getenv("DARLING_IOSURFACE_TRACE") == NULL) {
        fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL DARLING_IOSURFACE_TRACE not set\n");
        return 1;
    }
    msg = (msg_fn)need(objc, "objc_msgSend");
    get_class = need(objc, "objc_getClass");
    sel_register = need(objc, "sel_registerName");
    surf_create = need(io, "IOSurfaceCreate");
    surf_lock = need(io, "IOSurfaceLock");
    surf_unlock = need(io, "IOSurfaceUnlock");
    surf_plane_base = need(io, "IOSurfaceGetBaseAddressOfPlane");
    surf_plane_row = need(io, "IOSurfaceGetBytesPerRowOfPlane");
    surf_plane_height = need(io, "IOSurfaceGetHeightOfPlane");
    surf_seed = need(io, "IOSurfaceGetSeed");
    surf_id = need(io, "IOSurfaceGetID");
    width_key = need(io, "kIOSurfaceWidth");
    height_key = need(io, "kIOSurfaceHeight");
    alloc_key = need(io, "kIOSurfaceAllocSize");
    format_key = need(io, "kIOSurfacePixelFormat");
    plane_info_key = need(io, "kIOSurfacePlaneInfo");
    plane_width_key = need(io, "kIOSurfacePlaneWidth");
    plane_height_key = need(io, "kIOSurfacePlaneHeight");
    plane_row_key = need(io, "kIOSurfacePlaneBytesPerRow");
    plane_size_key = need(io, "kIOSurfacePlaneSize");
    plane_offset_key = need(io, "kIOSurfacePlaneOffset");
    (void)foundation;

    for (i = 0; i < SURFACES; i++)
        surfaces[i] = make_surface(64, 16, 8);
    pub = (Publication *)mmap(NULL, sizeof(*pub), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (pub == MAP_FAILED) {
        fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL mmap\n");
        return 1;
    }
    memset(pub, 0, sizeof(*pub));
    child = fork();
    if (child < 0) {
        fprintf(stderr, "IOSURFACE-TRACE-PROBE FAIL fork\n");
        return 1;
    }
    printf("TRACE-PROBE-PIDS parent=%d child=%d surfaces=%d frames=%d split_at=%d\n",
           (int)parent, (int)child, SURFACES, FRAMES, SPLIT_AT);
    fflush(stdout);
    if (child == 0) {
        writer(surfaces, pub);
        _exit(0);
    }
    rc = reader(surfaces, pub);
    waitpid(child, &status, 0);
    munmap(pub, sizeof(*pub));
    printf("PROBE-%s iosurface-trace\n", (rc == 0 && status == 0) ? "OK" : "FAIL");
    return (rc == 0 && status == 0) ? 0 : 1;
}
