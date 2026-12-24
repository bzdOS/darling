/* stub-return-probe: a stubbed function must leave a defined result for the type it returns.
 * The return registers and the result buffer are filled with a known pattern before each call, so a stub that leaves
 * them alone is seen. Every image of the list is part of the guest, so a symbol or an image that is not there
 * fails the probe. One verdict line: PROBE-OK checked=N absent=0, or PROBE-FAIL bad=K checked=N absent=M (the bad
 * and the absent ones are printed above it). */
#include <dlfcn.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

struct regs { uint64_t rax, rdx, xmm0, xmm1; };

/* calls fn(0, 0) with 12345.0 in rax, rdx, xmm0 and xmm1 and stores what they hold after the return */
extern void probe_regs(void *fn, struct regs *out);
__asm__(
    ".text\n"
    ".globl _probe_regs\n"
    "_probe_regs:\n"
    "    pushq %rbp\n"
    "    movq %rsp, %rbp\n"
    "    pushq %rbx\n"
    "    pushq %rsi\n"
    "    movq %rdi, %rbx\n"
    "    movabsq $0x40C81C8000000000, %rax\n"
    "    movq %rax, %rdx\n"
    "    movq %rax, %xmm0\n"
    "    movq %rax, %xmm1\n"
    "    xorl %edi, %edi\n"
    "    xorl %esi, %esi\n"
    "    call *%rbx\n"
    "    popq %rcx\n"
    "    movq %rax, 0(%rcx)\n"
    "    movq %rdx, 8(%rcx)\n"
    "    movq %xmm0, 16(%rcx)\n"
    "    movq %xmm1, 24(%rcx)\n"
    "    popq %rbx\n"
    "    popq %rbp\n"
    "    retq\n");

#define EXTRAS "/usr/lib/darling-extras.dylib"
#define CGX "/usr/lib/CoreGraphicsExtras.dylib"
#define CM "/System/Library/Frameworks/CoreMedia.framework/Versions/A/CoreMedia"
#define MA "/System/Library/Frameworks/MediaAccessibility.framework/Versions/A/MediaAccessibility"
#define ACC "/System/Library/Frameworks/Accelerate.framework/Versions/A/Accelerate"
#define CV "/System/Library/Frameworks/CoreVideo.framework/Versions/A/CoreVideo"
#define QC "/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore"

/* kind: d = double in xmm0, m = struct written through rdi, t = translation matrix written through rdi,
 * p = two integer registers (value: what rdx holds, rax is zero), i = integer in rax, v = void.
 * A name that a real framework exports is left out of the injected images, so it is asked of that framework: with no
 * buffer the clean rect is empty and the refresh period of no display link is kCVIndefiniteTime. */
static const struct { char kind; const char *image, *name; double value; unsigned size; } cases[] = {
    {'d', CGX, "CGEventSourceSecondsSinceLastEventType", 0.0, 0},
    {'d', EXTRAS, "CGDisplayRotation", 0.0, 0},
    {'d', CM, "CMTimeGetSeconds", 0.0, 0},
    {'d', MA, "MACaptionAppearanceGetRelativeCharacterSize", 1.0, 0},
    {'d', MA, "MACaptionAppearanceGetWindowRoundedCornerRadius", 0.0, 0},
    {'m', CM, "CMTimeMake", 0, 24},
    {'m', CM, "CMSampleBufferGetPresentationTimeStamp", 0, 24},
    {'m', EXTRAS, "CMTimeMake", 0, 24},
    {'m', CV, "CVImageBufferGetCleanRect", 0, 32},
    {'t', QC, "CATransform3DMakeTranslation", 0, 128},
    {'p', CV, "CVDisplayLinkGetNominalOutputVideoRefreshPeriod", 0x1p32, 0},
    {'i', EXTRAS, "AECreateAppleEvent", 0, 0},
    {'i', EXTRAS, "AECreateDesc", 0, 0},
    {'i', EXTRAS, "AEDisposeDesc", 0, 0},
    {'i', EXTRAS, "AEGetParamDesc", 0, 0},
    {'i', EXTRAS, "AEInstallEventHandler", 0, 0},
    {'v', EXTRAS, "CMSetAttachment", 0, 0},
    {'v', EXTRAS, "DADiskClaim", 0, 0},
    {'v', ACC, "vDSP_vadd", 0, 0},
    {'v', "/usr/lib/libsandbox.1.dylib", "sandbox_free_error", 0, 0},
    {'v', "/usr/lib/IOKitExtras.dylib", "IONotificationPortDestroy", 0, 0},
};

static int checked, bad, absent;

static void verdict(const char *what, const char *where, int ok, const char *seen)
{
    checked++;
    if (!ok) {
        bad++;
        printf("stub-return BAD %s (%s): %s\n", what, where, seen);
    }
}

/* the first size bytes must be zero, the next one untouched, and rax must hand the buffer back */
static void check_buffer(const char *what, const char *where, const unsigned char *buf, unsigned size, const void *rax)
{
    char seen[96];
    unsigned z = 0;
    while (z < size && !buf[z])
        z++;
    snprintf(seen, sizeof seen, "zeroed=%u of %u, next=%02x, rax %s", z, size, buf[size],
             rax == buf ? "is the buffer" : "is not the buffer");
    verdict(what, where, z == size && buf[size] == 0xAA && rax == buf, seen);
}

/* the matrix that moves by (2, 3, 4), the byte after it untouched, and rax must hand the buffer back */
static void check_translation(const char *what, const char *where, void *fn)
{
    static const double want[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 2, 3, 4, 1};
    unsigned char buf[192];
    char seen[96];
    memset(buf, 0xAA, sizeof buf);
    void *rax = ((void *(*)(void *, double, double, double))fn)(buf, 2, 3, 4);
    int same = !memcmp(buf, want, sizeof want);
    snprintf(seen, sizeof seen, "matrix %s, next=%02x, rax %s", same ? "right" : "wrong", buf[sizeof want],
             rax == buf ? "is the buffer" : "is not the buffer");
    verdict(what, where, same && buf[sizeof want] == 0xAA && rax == buf, seen);
}

static void functions(void)
{
    unsigned i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        unsigned char buf[192];
        struct regs r;
        char seen[96];
        void *h = dlopen(cases[i].image, RTLD_NOW);
        void *fn = h ? dlsym(h, cases[i].name) : 0;
        if (!fn) {
            absent++;
            printf("stub-return absent %s (%s)%s\n", cases[i].name, cases[i].image, h ? "" : ": image not loaded");
            continue;
        }
        fflush(stdout);
        if (cases[i].kind == 't') {
            check_translation(cases[i].name, cases[i].image, fn);
            continue;
        }
        if (cases[i].kind == 'm') {
            memset(buf, 0xAA, sizeof buf);
            void *rax = ((void *(*)(void *, long, long))fn)(buf, 0, 0);
            check_buffer(cases[i].name, cases[i].image, buf, cases[i].size, rax);
            continue;
        }
        probe_regs(fn, &r);
        if (cases[i].kind == 'd') {
            double got;
            memcpy(&got, &r.xmm0, sizeof got);
            snprintf(seen, sizeof seen, "xmm0=%g, want %g", got, cases[i].value);
            verdict(cases[i].name, cases[i].image, got == cases[i].value, seen);
        } else if (cases[i].kind == 'p') {
            snprintf(seen, sizeof seen, "rax=%llx rdx=%llx", (unsigned long long)r.rax, (unsigned long long)r.rdx);
            verdict(cases[i].name, cases[i].image, !r.rax && r.rdx == (uint64_t)cases[i].value, seen);
        } else if (cases[i].kind == 'i') {
            snprintf(seen, sizeof seen, "rax=%llx", (unsigned long long)r.rax);
            verdict(cases[i].name, cases[i].image, !(uint32_t)r.rax, seen);
        } else {
            verdict(cases[i].name, cases[i].image, 1, "returned");
        }
    }
}

struct triple { long a, b, c; };
static void *taker;

static struct triple answer(void *self, void *cmd)
{
    (void)self, (void)cmd;
    return (struct triple){1, 2, 3};
}

static void *pass_on(void *self, void *cmd, void *asked)
{
    (void)self, (void)cmd, (void)asked;
    return taker;
}

static void refuse(void *self, void *cmd, void *asked)
{
    (void)self, (void)cmd, (void)asked;
    _exit(42);
}

/* an instance of a new NSObject subclass that has this one method */
static void *object_with(void *objc, const char *name, const char *selector, void *method, const char *types)
{
    void *(*get_class)(const char *) = (void *(*)(const char *))dlsym(objc, "objc_getClass");
    void *(*sel_of)(const char *) = (void *(*)(const char *))dlsym(objc, "sel_registerName");
    void *(*send)(void *, void *) = (void *(*)(void *, void *))dlsym(objc, "objc_msgSend");
    void *(*subclass)(void *, const char *, unsigned long) =
        (void *(*)(void *, const char *, unsigned long))dlsym(objc, "objc_allocateClassPair");
    unsigned char (*add)(void *, void *, void *, const char *) =
        (unsigned char (*)(void *, void *, void *, const char *))dlsym(objc, "class_addMethod");
    void (*enter)(void *) = (void (*)(void *))dlsym(objc, "objc_registerClassPair");
    void *cls = subclass(get_class("NSObject"), name, 0);
    add(cls, sel_of(selector), method, types);
    enter(cls);
    return send(send(cls, sel_of("alloc")), sel_of("init"));
}

/* a struct returning message the receiver does not implement goes to the forward handler of FoundationExtras */
static void messages(void)
{
    static const struct { const char *sel; unsigned size; } sent[] = {
        {"frame", 32}, {"visibleFrame", 32}, {"operatingSystemVersion", 24},
    };
    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW);
    void *fx = dlopen("/usr/lib/FoundationExtras.dylib", RTLD_NOW);
    if (!objc || !fx) {
        absent++;
        printf("stub-return absent struct messages: %s not loaded\n", objc ? "FoundationExtras" : "libobjc");
        return;
    }
    void *(*get_class)(const char *) = (void *(*)(const char *))dlsym(objc, "objc_getClass");
    void *(*sel_of)(const char *) = (void *(*)(const char *))dlsym(objc, "sel_registerName");
    void *(*send)(void *, void *) = (void *(*)(void *, void *))dlsym(objc, "objc_msgSend");
    void *(*send_stret)(void *, void *, void *) = (void *(*)(void *, void *, void *))dlsym(objc, "objc_msgSend_stret");
    void *obj = send(send(get_class("NSObject"), sel_of("alloc")), sel_of("init"));
    unsigned i;
    for (i = 0; i < sizeof sent / sizeof sent[0]; i++) {
        unsigned char buf[192];
        memset(buf, 0xAA, sizeof buf);
        fflush(stdout);
        void *rax = send_stret(buf, obj, sel_of(sent[i].sel));
        check_buffer(sent[i].sel, "NSObject message", buf, sent[i].size, rax);
    }

    /* a forwarding target takes a struct returning message too */
    static const struct triple want = {1, 2, 3};
    unsigned char buf[192];
    char seen[96];
    taker = object_with(objc, "StubReturnProbeTaker", "stubReturnProbeForwarded", (void *)answer, "{?=qqq}@:");
    void *passer = object_with(objc, "StubReturnProbePasser", "forwardingTargetForSelector:", (void *)pass_on, "@@::");
    memset(buf, 0xAA, sizeof buf);
    fflush(stdout);
    void *rax = send_stret(buf, passer, sel_of("stubReturnProbeForwarded"));
    int same = !memcmp(buf, &want, sizeof want);
    snprintf(seen, sizeof seen, "answer %s, next=%02x, rax %s", same ? "of the target" : "not the target's",
             buf[sizeof want], rax == buf ? "is the buffer" : "is not the buffer");
    verdict("stubReturnProbeForwarded", "NSObject message", same && buf[sizeof want] == 0xAA && rax == buf, seen);

    /* where nothing says how long the result is, none of it is written and the receiver is asked to refuse */
    void *refuser = object_with(objc, "StubReturnProbeRefuser", "doesNotRecognizeSelector:", (void *)refuse, "v@::");
    unsigned char *shared = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    int status = 0, written = 0;
    if (shared == MAP_FAILED) {
        verdict("stubReturnProbeUnlisted", "NSObject message", 0, "no shared page");
        return;
    }
    memset(shared, 0xAA, 4096);
    fflush(stdout);
    pid_t child = fork();
    if (!child) {
        send_stret(shared, refuser, sel_of("stubReturnProbeUnlisted"));
        _exit(0);
    }
    int ended = child > 0 && waitpid(child, &status, 0) == child;
    for (i = 0; i < 4096; i++)
        written += shared[i] != 0xAA;
    snprintf(seen, sizeof seen, "status=%x, bytes written=%d", status, written);
    verdict("stubReturnProbeUnlisted", "NSObject message",
            ended && WIFEXITED(status) && WEXITSTATUS(status) == 42 && !written, seen);
    munmap(shared, 4096);
}

int main(void)
{
    functions();
    messages();
    if (bad || absent)
        printf("PROBE-FAIL bad=%d checked=%d absent=%d\n", bad, checked, absent);
    else
        printf("PROBE-OK checked=%d absent=%d\n", checked, absent);
    fflush(stdout);
    return bad || absent;
}
