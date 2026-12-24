/* FoundationExtras behaviour: a forward handler that gives a message to an unknown selector a defined result.
 *
 * CoreFoundation installs _CF_forwarding_prep_0 as the forward handler. In this tree that function is
 * `push %rbp; mov %rsp,%rbp; pop %rbp; ret`: it neither forwards nor raises, so a message to a selector the
 * receiver does not implement returns whatever happens to be in RAX. Measured: Chromium's
 * [NSApp effectiveAppearance] (no such method in this AppKit) came back as a heap pointer, objc_retain'ed
 * and then used as a receiver: "Attempt to use unknown class 0x...", abort. Every missing API is such a
 * time bomb, so the class of fault is closed here, once, instead of one selector at a time.
 *
 * The handler installed here, for the normal (register return) path:
 *   1. asks the receiver for forwardingTargetForSelector: when its class implements it, and if that gives
 *      another object, re-sends the message to it with the original arguments (tail jump);
 *   2. otherwise returns 0 in RAX/RDX/XMM0/XMM1, i.e. nil / NO / 0 / 0.0, the answer of a message to nil;
 *      the first time a (class, selector) pair is seen one line "OBJC-FWD-MISS -[Class sel]" goes to
 *      stderr, so the list of missing API is read from a run's log. With OBJC_FWD_FATAL=1 in the
 *      environment it calls doesNotRecognizeSelector: instead (the stock behaviour).
 * forwardInvocation: is not run (no NSInvocation here); a class that relies on it gets the nil answer, as
 * it got garbage before. The struct-return handler (objc_msgSend_stret) re-sends to a forwarding target in the same
 * way. Without one it zero fills the caller's buffer and hands it back (RAX = RDI), the size coming from the selector
 * table below. For an unlisted selector nothing in the call says how long the buffer is (a C++ value with a destructor
 * comes back through memory even at one byte), so nothing is written: the miss line names the selector and the
 * receiver gets doesNotRecognizeSelector:, which is how the stock runtime ends such a message.
 * It is installed from a constructor, after CoreFoundation's own initialiser (this image depends on it),
 * with objc_setForwardHandler. */
#include "../objc-proto.h"
extern Class object_getClass(id obj);
extern const char *class_getName(Class c);
extern unsigned char class_isMetaClass(Class c);
extern unsigned char class_respondsToSelector(Class c, SEL s);
extern const char *sel_getName(SEL s);
extern void objc_setForwardHandler(void *fwd, void *fwd_stret);
extern char *getenv(const char *);
extern int snprintf(char *, unsigned long, const char *, ...);
extern long write(int, const void *, unsigned long);
extern unsigned long strlen(const char *);
extern int strcmp(const char *, const char *);
extern void abort(void) __attribute__((noreturn));

extern char ext_fwd_handler[] __asm__("_ext_fwd_handler");
extern char ext_fwd_handler_stret[] __asm__("_ext_fwd_handler_stret");

/* around a call into C the argument registers are kept in 192 bytes under the frame pointer */
#define FWD_SAVE \
    "    pushq %rbp\n" \
    "    movq %rsp, %rbp\n" \
    "    subq $192, %rsp\n" \
    "    movq %rdi, 128(%rsp)\n" \
    "    movq %rsi, 136(%rsp)\n" \
    "    movq %rdx, 144(%rsp)\n" \
    "    movq %rcx, 152(%rsp)\n" \
    "    movq %r8, 160(%rsp)\n" \
    "    movq %r9, 168(%rsp)\n" \
    "    movq %rax, 176(%rsp)\n" \
    "    movdqu %xmm0, 0(%rsp)\n" \
    "    movdqu %xmm1, 16(%rsp)\n" \
    "    movdqu %xmm2, 32(%rsp)\n" \
    "    movdqu %xmm3, 48(%rsp)\n" \
    "    movdqu %xmm4, 64(%rsp)\n" \
    "    movdqu %xmm5, 80(%rsp)\n" \
    "    movdqu %xmm6, 96(%rsp)\n" \
    "    movdqu %xmm7, 112(%rsp)\n"

#define FWD_RESTORE \
    "    movq 128(%rsp), %rdi\n" \
    "    movq 136(%rsp), %rsi\n" \
    "    movq 144(%rsp), %rdx\n" \
    "    movq 152(%rsp), %rcx\n" \
    "    movq 160(%rsp), %r8\n" \
    "    movq 168(%rsp), %r9\n" \
    "    movdqu 0(%rsp), %xmm0\n" \
    "    movdqu 16(%rsp), %xmm1\n" \
    "    movdqu 32(%rsp), %xmm2\n" \
    "    movdqu 48(%rsp), %xmm3\n" \
    "    movdqu 64(%rsp), %xmm4\n" \
    "    movdqu 80(%rsp), %xmm5\n" \
    "    movdqu 96(%rsp), %xmm6\n" \
    "    movdqu 112(%rsp), %xmm7\n"

__asm__(
    ".text\n"
    ".p2align 4\n"
    "_ext_fwd_handler:\n"
    FWD_SAVE
    "    call _ext_fwd_resolve\n"
    "    movq %rax, %r11\n"
    FWD_RESTORE
    "    testq %r11, %r11\n"
    "    jz 1f\n"
    "    movq 176(%rsp), %rax\n"
    "    movq %r11, %rdi\n"
    "    leave\n"
    "    jmp _objc_msgSend\n"
    "1:  xorl %eax, %eax\n"
    "    xorl %edx, %edx\n"
    "    xorps %xmm0, %xmm0\n"
    "    xorps %xmm1, %xmm1\n"
    "    leave\n"
    "    ret\n"
    ".p2align 4\n"
    "_ext_fwd_handler_stret:\n"
    FWD_SAVE
    "    call _ext_fwd_zero_stret\n"      /* (buffer, self, sel) are already in rdi, rsi, rdx */
    "    movq %rax, %r11\n"
    FWD_RESTORE
    "    testq %r11, %r11\n"
    "    jz 1f\n"
    "    movq 176(%rsp), %rax\n"
    "    movq %r11, %rsi\n"
    "    leave\n"
    "    jmp _objc_msgSend_stret\n"
    "1:  movq %rdi, %rax\n"
    "    leave\n"
    "    ret\n");

/* START_STRET_SIZES */
/* system selectors that answer a struct longer than 16 bytes, with its size: CGRect and NSEdgeInsets 32, CMTime and
 * NSOperatingSystemVersion 24 */
static const struct { const char *sel; unsigned size; } stret_sizes[] = {
    {"frame", 32}, {"bounds", 32}, {"rect", 32}, {"visibleFrame", 32}, {"visibleRect", 32}, {"contentRect", 32},
    {"contentLayoutRect", 32}, {"accessibilityFrame", 32}, {"safeAreaInsets", 32},
    {"contentRectForFrameRect:", 32}, {"frameRectForContentRect:", 32}, {"frameRectForContentRect:styleMask:", 32},
    {"constrainFrameRect:toScreen:", 32}, {"backingAlignedRect:options:", 32},
    {"convertRect:fromView:", 32}, {"convertRect:toView:", 32}, {"convertRectFromScreen:", 32},
    {"convertRectToScreen:", 32}, {"convertRectToBacking:", 32}, {"convertRectFromBacking:", 32},
    {"firstRectForCharacterRange:actualRange:", 32},
    {"operatingSystemVersion", 24}, {"currentTime", 24}, {"duration", 24},
    /* the application's own selectors, sized by its method type encodings: CGRect, libc++ strings and vectors */
    {"boundsInScreen", 32}, {"constrainFrameRectForMoveLoop:", 32}, {"flipRectToNSRect:", 32}, {"frameForRange:", 32},
    {"rectInScreen:", 32}, {"bookmarkGUID", 24}, {"input", 24}, {"selectedText", 24}, {"stdStringForString:", 24},
    {"getHeadersFromHttpResponse:", 24}, {"computeTextEdit", 56},
};
/* END_STRET_SIZES */

#define SEEN_MAX 1024
static struct { Class cls; SEL sel; } seen[SEEN_MAX];
static unsigned seen_n;

static int first_time(Class cls, SEL sel)
{
    unsigned i, n = __atomic_load_n(&seen_n, __ATOMIC_ACQUIRE);
    if (n > SEEN_MAX)
        n = SEEN_MAX;
    for (i = 0; i < n; i++)
        if (seen[i].cls == cls && seen[i].sel == sel)
            return 0;
    i = __atomic_fetch_add(&seen_n, 1, __ATOMIC_ACQ_REL);
    if (i >= SEEN_MAX)
        return 1;
    seen[i].cls = cls;
    seen[i].sel = sel;
    return 1;
}

/* one line per (class, selector) on stderr; OBJC_FWD_FATAL=1 asks for the stock doesNotRecognizeSelector: */
static void report_miss(id self, Class cls, SEL sel, const char *note)
{
    if (first_time(cls, sel)) {
        char buf[320];
        int meta = class_isMetaClass(cls);
        int n = snprintf(buf, sizeof buf, "OBJC-FWD-MISS %c[%s %s]%s\n", meta ? '+' : '-',
                         meta ? class_getName(self) : class_getName(cls), sel_getName(sel), note);
        if (n > 0)
            write(2, buf, (unsigned long)(n < (int)sizeof buf ? n : (int)sizeof buf - 1));
    }
    {
        const char *e = getenv("OBJC_FWD_FATAL");
        if (e && e[0] == '1')
            objc_msgSend(self, sel_registerName("doesNotRecognizeSelector:"), sel);
    }
}

/* START_FORWARD_ANSWER */
static id forwarding_target(id self, SEL sel)
{
    SEL fts = sel_registerName("forwardingTargetForSelector:");
    if (class_respondsToSelector(object_getClass(self), fts)) {
        id t = objc_msgSend(self, fts, sel);
        if (t != self)
            return t;
    }
    return 0;
}

/* returns who takes the message instead, or zero fills the result when nobody does */
__attribute__((visibility("hidden"), used)) id ext_fwd_zero_stret(void *out, id self, SEL sel)
{
    const char *name = sel_getName(sel);
    unsigned i, size = 0;
    id t = forwarding_target(self, sel);
    if (t)
        return t;
    for (i = 0; i < sizeof stret_sizes / sizeof stret_sizes[0] && !size; i++)
        if (!strcmp(name, stret_sizes[i].sel))
            size = stret_sizes[i].size;
    if (!size) {
        /* any guess writes past some caller's result or leaves the rest of it as garbage */
        report_miss(self, object_getClass(self), sel, " (struct of unknown size)");
        objc_msgSend(self, sel_registerName("doesNotRecognizeSelector:"), sel);
        abort();
    }
    for (i = 0; i < size; i++)
        ((volatile unsigned char *)out)[i] = 0;
    report_miss(self, object_getClass(self), sel, " (struct)");
    return 0;
}

__attribute__((visibility("hidden"), used)) id ext_fwd_resolve(id self, SEL sel)
{
    id t = forwarding_target(self, sel);
    if (!t)
        report_miss(self, object_getClass(self), sel, "");
    return t;
}
/* END_FORWARD_ANSWER */

__attribute__((constructor)) static void foundation_extras_forward(void)
{
    objc_setForwardHandler(ext_fwd_handler, ext_fwd_handler_stret);
}
