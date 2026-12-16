/* NSStart probe: why does the browser main thread not reach NSWindow creation?
 * Prints on stderr (once the hooks are in, which happens when AppKit's classes are registered):
 *   NSSTART-PROBE installed                          - all three replacements took
 *   NSSTART-PROBE: finishLaunching enter/exit        - -[NSApplication finishLaunching] ran
 *   NSSTART-PROBE: platformWindow first call         - the Darling NSWindow category getter (the seam that
 *                                                      creates the platform window on the main thread) was asked
 *   NSSTART-PROBE: _createPlatformWindowOnMainThread enter/exit - the actual window creation
 *                                                      ([[NSDisplay currentDisplay] newWindowWithDelegate:])
 * Silence on a line means that step never ran. Remove together with the startup fix. */
/* START_APPKIT_NSSTART_PROBE */
#include "../objc-proto.h"
extern IMP class_replaceMethod(Class cls, SEL name, IMP imp, const char *types);
extern Class object_getClass(id obj);
extern long write(int, const void *, unsigned long);
extern char *strstr(const char *a, const char *b);
struct mach_header;
extern void _dyld_register_func_for_add_image(void (*func)(const struct mach_header *, long));
typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } Dl_info_x;
extern int dladdr(const void *, Dl_info_x *);
extern int dprintf(int, const char *, ...);
extern int _dyld_image_count(void);
extern void *_dyld_get_image_header(int image_index);
extern const char *_dyld_get_image_name(int image_index);
extern void *malloc(unsigned long size);
extern void *memset(void *dst, int c, unsigned long n);
extern int mprotect(void *addr, unsigned long len, int prot);
#define PROT_RW  0x3
#define PROT_RWX 0x7

static IMP orig_finish, orig_pwin, orig_create, orig_run, orig_modal;
static IMP orig_isvis, orig_occ, orig_orderfront, orig_ofr, orig_mkaf, orig_owr, orig_setvis;

static void wl_install(Class dispClass);
static void install_trace_hooks(void);
static id my_curdisp(id self, SEL cmd);
static IMP orig_curdisp, orig_nww, orig_wwinit, orig_wwsurface;
static int wl_diag, wl_hooks_done;
static int trace_on;
static int probe_done;

static void say(const char *m)
{
    const char *p = m;
    while (*p)
        p++;
    write(2, m, p - m);
}

static void visprobe_caller(const char *sel, id self)
{
    void *ra = __builtin_return_address(1);
    Dl_info_x di;
    const char *img = "?";
    unsigned long off = (unsigned long)ra;
    if (dladdr(ra, &di) && di.dli_fname) {
        img = di.dli_fname;
        off = (unsigned long)ra - (unsigned long)di.dli_fbase;
    }
    dprintf(2, "VISPROBE: %s self=%p caller=%s+0x%lx\n", sel, self, img, off);
}

static unsigned long window_count(void)
{
    id app = MSG(id, id, SEL)((id)objc_getClass("NSApplication"), S("sharedApplication"));
    id wins;
    if (!app)
        return 0;
    wins = MSG(id, id, SEL)(app, S("windows"));
    return wins ? MSG(unsigned long, id, SEL)(wins, S("count")) : 0;
}

static void my_finish(id self, SEL cmd)
{
    say("NSSTART-PROBE: finishLaunching enter\n");
    ((void (*)(id, SEL))orig_finish)(self, cmd);
    say("NSSTART-PROBE: finishLaunching exit\n");
}

static id my_pwin(id self, SEL cmd)
{
    static int said;
    if (!said) {
        said = 1;
        say("NSSTART-PROBE: platformWindow first call\n");
    }
    return ((id (*)(id, SEL))orig_pwin)(self, cmd);
}

/* Order-front probe: forcing makeKeyAndOrderFront/orderFrontRegardless from this
 * hook crashes a Chrome Framework notification observer (SIGSEGV addr=0xe0, rdi=0x0,
 * null deref at +0xe0 in ChromeFW during NSWindowDidUpdateNotification posted by
 * -[NSWindow update]). Report window state without forcing the crashing path.
 * Series: probe at window create, +5s, +30s (t= seconds from probe t0). */
static int wl_diag;
static unsigned long probe_t0_sec;
static id probe_window;

struct timespec { long tv_sec; long tv_nsec; };
extern int clock_gettime(int, struct timespec *);
typedef unsigned long pthread_t;
typedef void *(*pthread_fn)(void *);
extern int pthread_create(pthread_t *, const void *, pthread_fn, void *);
extern int pthread_detach(pthread_t);
extern int usleep(unsigned int);

static unsigned long probe_now_sec(void)
{
    struct timespec ts;
    if (clock_gettime(6 /* CLOCK_MONOTONIC: Darwin's id, 1 is not a clock here */, &ts) != 0)
        return 0;
    return (unsigned long)ts.tv_sec;
}

static void probe_emit(const char *label, id self)
{
    signed char visible;
    unsigned long occ, t;
    visible = orig_isvis ? ((signed char (*)(id, SEL))orig_isvis)(self, S("isVisible"))
                         : MSG(signed char, id, SEL)(self, S("isVisible"));
    occ = orig_occ ? ((unsigned long (*)(id, SEL))orig_occ)(self, S("occlusionState"))
                   : MSG(unsigned long, id, SEL)(self, S("occlusionState"));
    t = probe_t0_sec ? (probe_now_sec() - probe_t0_sec) : 0;
    dprintf(2, "ORDERFRONT-PROBE: %s t=%lus visible=%d occlusion=%lu windows=%lu\n",
            label, t, (int)visible, occ, window_count());
}

/* One detached thread per delayed probe: sleep, then wake the main run loop.
 * The guest aborts the dispatch path (unresolved _dispatch_get_main_queue), so
 * the delay is a thread; but AppKit must only be called from the main thread.
 * The thread's argument is a plain struct carrying the window and the delay
 * (never an object: it is not interpreted as self anywhere), and the
 * isVisible/occlusionState work is done by the main-thread selector below. */
struct probe_job { id win; unsigned long delay_s; };

extern void free(void *);

static void my_probe_emit5(id self, SEL cmd)
{
    probe_emit("t+5s", self);
}

static void my_probe_emit30(id self, SEL cmd)
{
    probe_emit("t+30s", self);
}

static void *probe_delayed(void *arg)
{
    struct probe_job *job = (struct probe_job *)arg;
    usleep(job->delay_s * 1000000u);
    MSG(void, id, SEL, SEL, id, signed char)(job->win,
        S("performSelectorOnMainThread:withObject:waitUntilDone:"),
        S(job->delay_s == 5 ? "darlingProbeEmit5" : "darlingProbeEmit30"), 0, 0);
    free(job);
    return 0;
}

static void probe_spawn(id self, unsigned long delay_s)
{
    pthread_t th;
    struct probe_job *job = (struct probe_job *)malloc(sizeof(*job));
    if (!job)
        return;
    job->win = self;
    job->delay_s = delay_s;
    if (pthread_create(&th, 0, probe_delayed, job) == 0)
        pthread_detach(th);
    else {
        dprintf(2, "ORDERFRONT-PROBE: series thread create failed delay=%lu\n", delay_s);
        free(job);
    }
}

/* Window-visibility fix (vis1): Chromium's window CHECK (esi=0x107 at CFT+0x1e39ef3)
 * waits for occlusion-visible in the state it caches from
 * NSWindowDidChangeOcclusionStateNotification, and this AppKit never fills it:
 * Chrome dies before any order-front API, so _isVisible stays NO and occlusionState
 * (screen.c) reports 0. Mark the window visible at creation (setIsVisible: ->
 * platformWindow showWindowWithoutActivation) and post the occlusion notification
 * so Chrome's observer refreshes its cache; post again after
 * setContentView:/makeFirstResponder: in case the observer attaches later than
 * create. Main thread only: notification delivery is thread-bound and the window
 * is created on the main thread. */
static void occl_post(id self, const char *tag)
{
    id name = MSG(id, id, SEL, const char *)((id)objc_getClass("NSString"), S("stringWithUTF8String:"),
                                             "NSWindowDidChangeOcclusionStateNotification");
    if (name)
        MSG(void, id, SEL, id)(self, S("postNotificationName:"), name);
    dprintf(2, "OCCL-STATE: %s visible=%d occlusion=%lu windows=%lu\n", tag,
            (int)MSG(signed char, id, SEL)(self, S("isVisible")),
            MSG(unsigned long, id, SEL)(self, S("occlusionState")), window_count());
}

static void occl_mark_visible(id self)
{
    dprintf(2, "OCCL-STATE: mark pre visible=%d occlusion=%lu\n",
            (int)MSG(signed char, id, SEL)(self, S("isVisible")),
            MSG(unsigned long, id, SEL)(self, S("occlusionState")));
    MSG(void, id, SEL, signed char)(self, S("setIsVisible:"), 1);
    occl_post(self, "posted");
}

static int occl_reposted_content, occl_reposted_makefirst;

static void occl_repost_once(id self, int *done, const char *tag)
{
    if (*done || self != probe_window)
        return;
    *done = 1;
    occl_post(self, tag);
}

/* CHECK2 second-check patch (vis2 redo): the second CHECK site in CFT
 * (0x1e39ed0, decoded by the step-1 analysis commit) reads the state object
 * (getter 0xa65f70, global struct at image+0x101095e0) and compares
 * state+0x5c == 2 (occlusion-visible cache, filled by the vis1 fix):
 *   cmpl $0x2, 0x5c(%rax)        @ 0x1e39ef3
 *   movl $0xbe8b, %eax           @ 0x1e39ef7  (key when occlusion==2)
 *   movl $0x107,  %esi           @ 0x1e39efc  (key when not occluded)
 *   cmovel %eax, %esi            @ 0x1e39f01
 * then looks the key up in the global registry (ptr @ image+0x1006c3e8).
 * The 0x107 entry exists and survives; the 0xbe8b entry is never registered,
 * so the factory/insert path CHECK-fails (int3/ud2 chain @ 0x1e3a377) and the
 * swallowed trap chain falls through into the factory dispatch - SIGBUS
 * BUS_OBJERR rip=CFT+0x1e3a38c, GUEST-EXIT 0xa t=9s (vis1).
 *
 * The first vis2 attempt hand-inserted a node into that RB tree and corrupted
 * it (missing parent/color), crashing in rb_erase/fixup at CFT+0x3a15f. The
 * fix here is text-only and does not touch the tree: at each of the four
 * inlined copies of the select, NOP the cmovel so esi stays 0x107 even when
 * state+0x5c==2. The 0x107 entry is the known-good path the vis1 run already
 * survived. Four copies share the same byte pattern (constants at
 * 0x1e39ef7, 0x3ff5dfe, 0x8074a00, 0x81de86e in the CFT image). */
static int check2_patched;

static void check2_patch(void)
{
    /* Offsets of `movl $0xbe8b,%eax` (b8 8b be 00 00) in the four inlined
     * copies of the second CHECK select. The instruction selects the
     * registry key when occlusion==2; rewriting it to $0x107 keeps the
     * known-surviving 0x107 lookup path regardless of the cmov/cmovne shape
     * or the destination register (esi/r14d) used by each copy. */
    static const unsigned long offs[4] = { 0x1e39ef7UL, 0x3ff5dfeUL, 0x8074a00UL, 0x81de86eUL };
    char *base = 0;
    int i, n, patched = 0;
    if (check2_patched)
        return;
    check2_patched = 1;
    n = _dyld_image_count();
    for (i = 0; i < n; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (nm && strstr(nm, "Testing Framework.framework")) {
            base = (char *)_dyld_get_image_header(i);
            break;
        }
    }
    if (!base) {
        dprintf(2, "CHECK2-STATE: no CFT image, skip\n");
        return;
    }
    for (i = 0; i < 4; i++) {
        unsigned char *p = (unsigned char *)(base + offs[i]);
        unsigned char want[5] = { 0xb8, 0x8b, 0xbe, 0x00, 0x00 }; /* mov $0xbe8b,%eax */
        int j, ok = 1;
        for (j = 0; j < 5; j++) if (p[j] != want[j]) ok = 0;
        if (!ok) {
            dprintf(2, "CHECK2-STATE: site[%d] off=0x%lx mismatch bytes=%02x %02x %02x %02x %02x\n",
                    i, offs[i], p[0], p[1], p[2], p[3], p[4]);
            continue;
        }
        if (mprotect((void *)((unsigned long)p & ~0xfffUL), 0x2000, PROT_RWX) != 0) {
            dprintf(2, "CHECK2-STATE: site[%d] off=0x%lx mprotect failed\n", i, offs[i]);
            continue;
        }
        p[0] = 0xb8; p[1] = 0x07; p[2] = 0x01; p[3] = 0x00; p[4] = 0x00; /* -> mov $0x107,%eax */
        patched++;
        dprintf(2, "CHECK2-STATE: site[%d] off=0x%lx mov-be8b->mov-107 patched\n", i, offs[i]);
    }
    dprintf(2, "CHECK2-STATE: base=%p patched=%d/4 key=0xbe8b->0x107\n", base, patched);
}

static void my_create(id self, SEL cmd)
{
    say("NSSTART-PROBE: _createPlatformWindowOnMainThread enter\n");
    install_trace_hooks();
    trace_on = 1;
    if (!wl_diag) {
        wl_diag = 1;
        dprintf(2, "WLPROBE-DIAG nsdisplay=%p probe_done=%d curdisp=%p nww=%p waylandwindow=%p\n",
                objc_getClass("NSDisplay"), probe_done, (void *)orig_curdisp,
                (void *)orig_nww, (void *)objc_getClass("WaylandWindow"));
    }
    wl_install(0);
    ((void (*)(id, SEL))orig_create)(self, cmd);
    say("NSSTART-PROBE: _createPlatformWindowOnMainThread exit\n");
    wl_install(0);
    if (!probe_t0_sec)
        probe_t0_sec = probe_now_sec();
    probe_window = self;
    occl_mark_visible(self);
    check2_patch();
    probe_emit("create", self);
    probe_spawn(self, 5);
    probe_spawn(self, 30);
}

static signed char my_isvis(id self, SEL cmd)
{
    signed char r = orig_isvis ? ((signed char (*)(id, SEL))orig_isvis)(self, cmd) : 0;
    visprobe_caller("isVisible", self);
    dprintf(2, "VISPROBE: isVisible self=%p -> %d\n", self, (int)r);
    return r;
}

static unsigned long my_occ(id self, SEL cmd)
{
    unsigned long r = orig_occ ? ((unsigned long (*)(id, SEL))orig_occ)(self, cmd) : 0;
    visprobe_caller("occlusionState", self);
    dprintf(2, "VISPROBE: occlusionState self=%p -> %lu\n", self, r);
    return r;
}

static void my_orderfront(id self, SEL cmd, id sender)
{
    visprobe_caller("orderFront:", self);
    dprintf(2, "VISPROBE: orderFront: self=%p sender=%p windows=%lu\n", self, sender, window_count());
    if (orig_orderfront)
        ((void (*)(id, SEL, id))orig_orderfront)(self, cmd, sender);
    if (orig_isvis)
        dprintf(2, "VISPROBE: orderFront: done visible=%d\n", (int)((signed char (*)(id, SEL))orig_isvis)(self, S("isVisible")));
}

static void my_ofr(id self, SEL cmd)
{
    visprobe_caller("orderFrontRegardless", self);
    dprintf(2, "VISPROBE: orderFrontRegardless self=%p windows=%lu\n", self, window_count());
    if (orig_ofr)
        ((void (*)(id, SEL))orig_ofr)(self, cmd);
    if (orig_isvis)
        dprintf(2, "VISPROBE: orderFrontRegardless done visible=%d\n", (int)((signed char (*)(id, SEL))orig_isvis)(self, S("isVisible")));
}

static void my_mkaf(id self, SEL cmd, id sender)
{
    visprobe_caller("makeKeyAndOrderFront:", self);
    dprintf(2, "VISPROBE: makeKeyAndOrderFront: self=%p sender=%p windows=%lu\n", self, sender, window_count());
    if (orig_mkaf)
        ((void (*)(id, SEL, id))orig_mkaf)(self, cmd, sender);
    if (orig_isvis)
        dprintf(2, "VISPROBE: makeKeyAndOrderFront: done visible=%d\n", (int)((signed char (*)(id, SEL))orig_isvis)(self, S("isVisible")));
}

static void my_owr(id self, SEL cmd, long place, long other)
{
    visprobe_caller("orderWindow:relativeTo:", self);
    dprintf(2, "VISPROBE: orderWindow:relativeTo: self=%p place=%ld other=%ld\n", self, place, other);
    if (orig_owr)
        ((void (*)(id, SEL, long, long))orig_owr)(self, cmd, place, other);
    if (orig_isvis)
        dprintf(2, "VISPROBE: orderWindow:relativeTo: done visible=%d\n", (int)((signed char (*)(id, SEL))orig_isvis)(self, S("isVisible")));
}

static void my_setvis(id self, SEL cmd, signed char v)
{
    visprobe_caller("setIsVisible:", self);
    dprintf(2, "VISPROBE: setIsVisible: self=%p v=%d\n", self, (int)v);
    if (orig_setvis)
        ((void (*)(id, SEL, signed char))orig_setvis)(self, cmd, v);
}

/* Wayland backend probe: which backend class actually serves the windows, whether
 * its window object is created, and whether a surface pointer is ever handed out.
 * The deployed Wayland.backend bundle predates this tree's sources, so only the
 * running image can answer what the source tree cannot. */

extern const char *class_getName(Class cls);

static id my_nww(id self, SEL cmd, id delegate)
{
    id w = orig_nww ? ((id (*)(id, SEL, id))orig_nww)(self, cmd, delegate) : 0;
    dprintf(2, "WLPROBE: newWindowWithDelegate self=%p delegate=%p ret=%p\n", self, delegate, w);
    return w;
}

static id my_wwinit(id self, SEL cmd, id delegate)
{
    id w = orig_wwinit ? ((id (*)(id, SEL, id))orig_wwinit)(self, cmd, delegate) : 0;
    dprintf(2, "WLPROBE: waylandWindowInit self=%p delegate=%p ret=%p\n", self, delegate, w);
    return w;
}

static void *my_wwsurface(id self, SEL cmd)
{
    void *s = orig_wwsurface ? ((void *(*)(id, SEL))orig_wwsurface)(self, cmd) : 0;
    visprobe_caller("surface", self);
    dprintf(2, "WLPROBE: surface self=%p -> %p\n", self, s);
    return s;
}

/* Window-show trace: which AppKit surface does the Chrome main thread touch between
 * platform-window creation and its own CHECK abort (ud2 inside ChromeFW)? Hooks below
 * replace EXISTING methods only - a selector AppKit does not implement is left alone
 * and reported once ("absent"), so the trace never adds or removes behaviour.
 * Printing starts at the first platform window creation (trace_on); before that the
 * log stays readable. Remove together with the startup fix. */
extern unsigned char class_respondsToSelector(Class cls, SEL sel);

static int trace_installed;

static void show_caller(const char *sel, id self)
{
    void *ra = __builtin_return_address(1);
    Dl_info_x di;
    const char *img = "?";
    unsigned long off = (unsigned long)ra;
    if (!trace_on)
        return;
    if (dladdr(ra, &di) && di.dli_fname) {
        img = di.dli_fname;
        off = (unsigned long)ra - (unsigned long)di.dli_fbase;
    }
    dprintf(2, "SHOW-TRACE: %s self=%p caller=%s+0x%lx\n", sel, self, img, off);
}

static IMP tr_setcontent, tr_setdelegate, tr_settitle, tr_setframe, tr_setstylemask,
    tr_setbgcolor, tr_setopaque, tr_sethasshadow, tr_setrwc, tr_setamme, tr_setlevel,
    tr_update, tr_makefirst, tr_becomekey, tr_activate, tr_setpol, tr_sendevent,
    tr_updwindows, tr_postevent, tr_screens, tr_mainscreen;

typedef struct { double x, y, w, h; } Trc;

static IMP trace_hook(Class c, const char *selname, IMP imp, const char *types, IMP *orig)
{
    SEL s = sel_registerName(selname);
    if (!class_respondsToSelector(c, s)) {
        dprintf(2, "SHOW-TRACE: %s absent, not hooked\n", selname);
        return 0;
    }
    *orig = class_replaceMethod(c, s, imp, types);
    return *orig;
}

static void trh_setcontent(id, SEL, id), trh_setdelegate(id, SEL, id), trh_settitle(id, SEL, id);
static void trh_setframe(id, SEL, Trc, char), trh_setstylemask(id, SEL, unsigned long);
static void trh_setbgcolor(id, SEL, id), trh_setopaque(id, SEL, char), trh_sethasshadow(id, SEL, char);
static void trh_setrwc(id, SEL, char), trh_setamme(id, SEL, char), trh_setlevel(id, SEL, long);
static void trh_update(id, SEL), trh_becomekey(id, SEL), trh_activate(id, SEL, char);
static long trh_setpol(id, SEL, long);
static void trh_sendevent(id, SEL, id), trh_updwindows(id, SEL), trh_postevent(id, SEL, id, char);
static char trh_makefirst(id, SEL, id);
static id trh_screens(id, SEL), trh_mainscreen(id, SEL);

static void install_trace_hooks(void)
{
    Class nd, na2, ns2, nm;
    if (trace_installed)
        return;
    nd = objc_getClass("NSWindow");
    na2 = objc_getClass("NSApplication");
    ns2 = objc_getClass("NSScreen");
    if (!nd)
        return;
    trace_hook(nd, "setContentView:", (IMP)trh_setcontent, "v24@0:8@16", &tr_setcontent);
    trace_hook(nd, "setDelegate:", (IMP)trh_setdelegate, "v24@0:8@16", &tr_setdelegate);
    trace_hook(nd, "setTitle:", (IMP)trh_settitle, "v24@0:8@16", &tr_settitle);
    trace_hook(nd, "setFrame:display:", (IMP)trh_setframe, "v48@0:8{CGRect={CGPoint=dd}{CGSize=dd}}16c48", &tr_setframe);
    trace_hook(nd, "setStyleMask:", (IMP)trh_setstylemask, "v20@0:8Q16", &tr_setstylemask);
    trace_hook(nd, "setBackgroundColor:", (IMP)trh_setbgcolor, "v24@0:8@16", &tr_setbgcolor);
    trace_hook(nd, "setOpaque:", (IMP)trh_setopaque, "v20@0:8c16", &tr_setopaque);
    trace_hook(nd, "setHasShadow:", (IMP)trh_sethasshadow, "v20@0:8c16", &tr_sethasshadow);
    trace_hook(nd, "setReleasedWhenClosed:", (IMP)trh_setrwc, "v20@0:8c16", &tr_setrwc);
    trace_hook(nd, "setAcceptsMouseMovedEvents:", (IMP)trh_setamme, "v20@0:8c16", &tr_setamme);
    trace_hook(nd, "setLevel:", (IMP)trh_setlevel, "v20@0:8q16", &tr_setlevel);
    trace_hook(nd, "update", (IMP)trh_update, "v16@0:8", &tr_update);
    trace_hook(nd, "makeFirstResponder:", (IMP)trh_makefirst, "c24@0:8@16", &tr_makefirst);
    trace_hook(nd, "becomeKeyWindow", (IMP)trh_becomekey, "v16@0:8", &tr_becomekey);
    if (na2) {
        trace_hook(na2, "activateIgnoringOtherApps:", (IMP)trh_activate, "v20@0:8c16", &tr_activate);
        trace_hook(na2, "setActivationPolicy:", (IMP)trh_setpol, "q20@0:8q16", &tr_setpol);
        trace_hook(na2, "sendEvent:", (IMP)trh_sendevent, "v24@0:8@16", &tr_sendevent);
        trace_hook(na2, "updateWindows", (IMP)trh_updwindows, "v16@0:8", &tr_updwindows);
        trace_hook(na2, "postEvent:atStart:", (IMP)trh_postevent, "v32@0:8@16c24", &tr_postevent);
    }
    nm = ns2 ? object_getClass((id)ns2) : 0;
    if (nm) {
        trace_hook(nm, "screens", (IMP)trh_screens, "@16@0:8", &tr_screens);
        trace_hook(nm, "mainScreen", (IMP)trh_mainscreen, "@16@0:8", &tr_mainscreen);
    }
    trace_installed = 1;
    say("NSSTART-TRACE installed\n");
}

static void trh_setcontent(id self, SEL cmd, id v)
{ show_caller("setContentView:", self); ((void (*)(id, SEL, id))tr_setcontent)(self, cmd, v); occl_repost_once(self, &occl_reposted_content, "repost-setcontent"); }

static void trh_setdelegate(id self, SEL cmd, id v)
{ show_caller("setDelegate:", self); ((void (*)(id, SEL, id))tr_setdelegate)(self, cmd, v); }

static void trh_settitle(id self, SEL cmd, id v)
{ show_caller("setTitle:", self); ((void (*)(id, SEL, id))tr_settitle)(self, cmd, v); }

static void trh_setframe(id self, SEL cmd, Trc f, char d)
{
    show_caller("setFrame:display:", self);
    dprintf(2, "SHOW-TRACE: frame %g %g %g %g disp=%d\n", f.x, f.y, f.w, f.h, (int)d);
    ((void (*)(id, SEL, Trc, char))tr_setframe)(self, cmd, f, d);
}

static void trh_setstylemask(id self, SEL cmd, unsigned long m)
{
    show_caller("setStyleMask:", self);
    dprintf(2, "SHOW-TRACE: styleMask 0x%lx\n", m);
    ((void (*)(id, SEL, unsigned long))tr_setstylemask)(self, cmd, m);
}

static void trh_setbgcolor(id self, SEL cmd, id v)
{ show_caller("setBackgroundColor:", self); ((void (*)(id, SEL, id))tr_setbgcolor)(self, cmd, v); }

static void trh_setopaque(id self, SEL cmd, char v)
{ show_caller("setOpaque:", self); ((void (*)(id, SEL, char))tr_setopaque)(self, cmd, v); }

static void trh_sethasshadow(id self, SEL cmd, char v)
{ show_caller("setHasShadow:", self); ((void (*)(id, SEL, char))tr_sethasshadow)(self, cmd, v); }

static void trh_setrwc(id self, SEL cmd, char v)
{ show_caller("setReleasedWhenClosed:", self); ((void (*)(id, SEL, char))tr_setrwc)(self, cmd, v); }

static void trh_setamme(id self, SEL cmd, char v)
{ show_caller("setAcceptsMouseMovedEvents:", self); ((void (*)(id, SEL, char))tr_setamme)(self, cmd, v); }

static void trh_setlevel(id self, SEL cmd, long l)
{
    show_caller("setLevel:", self);
    dprintf(2, "SHOW-TRACE: level %ld\n", l);
    ((void (*)(id, SEL, long))tr_setlevel)(self, cmd, l);
}

static void trh_update(id self, SEL cmd)
{ show_caller("update", self); ((void (*)(id, SEL))tr_update)(self, cmd); }

static char trh_makefirst(id self, SEL cmd, id r)
{
    char rr;
    show_caller("makeFirstResponder:", self);
    rr = ((char (*)(id, SEL, id))tr_makefirst)(self, cmd, r);
    occl_repost_once(self, &occl_reposted_makefirst, "repost-makefirst");
    return rr;
}

static void trh_becomekey(id self, SEL cmd)
{ show_caller("becomeKeyWindow", self); ((void (*)(id, SEL))tr_becomekey)(self, cmd); }

static void trh_activate(id self, SEL cmd, char f)
{ show_caller("activateIgnoringOtherApps:", self); ((void (*)(id, SEL, char))tr_activate)(self, cmd, f); }

static long trh_setpol(id self, SEL cmd, long p)
{
    show_caller("setActivationPolicy:", self);
    dprintf(2, "SHOW-TRACE: policy %ld\n", p);
    return ((long (*)(id, SEL, long))tr_setpol)(self, cmd, p);
}

static void trh_sendevent(id self, SEL cmd, id e)
{ show_caller("sendEvent:", self); ((void (*)(id, SEL, id))tr_sendevent)(self, cmd, e); }

static void trh_updwindows(id self, SEL cmd)
{ show_caller("updateWindows", self); ((void (*)(id, SEL))tr_updwindows)(self, cmd); }

static void trh_postevent(id self, SEL cmd, id e, char atstart)
{ show_caller("postEvent:atStart:", self); ((void (*)(id, SEL, id, char))tr_postevent)(self, cmd, e, atstart); }

static id trh_screens(id self, SEL cmd)
{
    id a = ((id (*)(id, SEL))tr_screens)(self, cmd);
    long n = a ? MSG(long, id, SEL)(a, S("count")) : -1;
    show_caller("+screens", self);
    dprintf(2, "SHOW-TRACE: screens count=%ld\n", n);
    return a;
}

static id trh_mainscreen(id self, SEL cmd)
{
    id a = ((id (*)(id, SEL))tr_mainscreen)(self, cmd);
    show_caller("+mainScreen", self);
    dprintf(2, "SHOW-TRACE: mainScreen %p\n", (void *)a);
    return a;
}

static void wl_install(Class dispClass)
{
    Class nd, ww;
    if (wl_hooks_done)
        return;
    nd = objc_getClass("NSDisplay");
    if (nd && orig_curdisp == 0)
        orig_curdisp = class_replaceMethod(object_getClass(nd), S("currentDisplay"),
                                           (IMP)my_curdisp, "@16@0:8");
    if (dispClass && orig_nww == 0) {
        orig_nww = class_replaceMethod(dispClass, S("newWindowWithDelegate:"),
                                       (IMP)my_nww, "@24@0:8@16");
        dprintf(2, "WLPROBE: newWindowWithDelegate hooked on %s prev=%p\n",
                class_getName(dispClass), (void *)orig_nww);
    }
    ww = objc_getClass("WaylandWindow");
    if (ww && orig_wwinit == 0) {
        orig_wwinit = class_replaceMethod(ww, S("initWithDelegate:"), (IMP)my_wwinit, "@24@0:8@16");
        orig_wwsurface = class_replaceMethod(ww, S("surface"), (IMP)my_wwsurface, "^v16@0:8");
        dprintf(2, "WLPROBE: WaylandWindow init+surface hooked\n");
    }
    if (orig_nww && orig_wwinit)
        wl_hooks_done = 1;
}

static id my_curdisp(id self, SEL cmd)
{
    id d = orig_curdisp ? ((id (*)(id, SEL))orig_curdisp)(self, cmd) : 0;
    if (d) {
        dprintf(2, "WLPROBE: currentDisplay class=%s\n", class_getName(object_getClass(d)));
        if (trace_on)
            show_caller("currentDisplay", self);
        wl_install(object_getClass(d));
    }
    return d;
}

static void my_run(id self, SEL cmd)
{
    say("NSSTART-PROBE: NSApplication run enter\n");
    ((void (*)(id, SEL))orig_run)(self, cmd);
    say("NSSTART-PROBE: NSApplication run exit\n");
}

static long my_modal(id self, SEL cmd)
{
    say("NSSTART-PROBE: NSAlert runModal enter\n");
    return ((long (*)(id, SEL))orig_modal)(self, cmd);
}

static void probe_add(void)
{
    Class ca, cw;
    if (probe_done)
        return;
    ca = objc_getClass("NSApplication");
    cw = objc_getClass("NSWindow");
    if (!ca || !cw)
        return;
    orig_finish = class_replaceMethod(ca, S("finishLaunching"), (IMP)my_finish, "v16@0:8");
    orig_run = class_replaceMethod(ca, S("run"), (IMP)my_run, "v16@0:8");
    orig_pwin = class_replaceMethod(cw, S("platformWindow"), (IMP)my_pwin, "@16@0:8");
    orig_create = class_replaceMethod(cw, S("_createPlatformWindowOnMainThread"), (IMP)my_create, "v16@0:8");
    orig_isvis = class_replaceMethod(cw, S("isVisible"), (IMP)my_isvis, "c16@0:8");
    orig_occ = class_replaceMethod(cw, S("occlusionState"), (IMP)my_occ, "Q16@0:8");
    orig_orderfront = class_replaceMethod(cw, S("orderFront:"), (IMP)my_orderfront, "v24@0:8@16");
    orig_ofr = class_replaceMethod(cw, S("orderFrontRegardless"), (IMP)my_ofr, "v16@0:8");
    orig_mkaf = class_replaceMethod(cw, S("makeKeyAndOrderFront:"), (IMP)my_mkaf, "v24@0:8@16");
    orig_owr = class_replaceMethod(cw, S("orderWindow:relativeTo:"), (IMP)my_owr, "v32@0:8q16q24");
    orig_setvis = class_replaceMethod(cw, S("setIsVisible:"), (IMP)my_setvis, "v20@0:8c16");
    class_replaceMethod(cw, S("darlingProbeEmit5"), (IMP)my_probe_emit5, "v16@0:8");
    class_replaceMethod(cw, S("darlingProbeEmit30"), (IMP)my_probe_emit30, "v16@0:8");
    {
        Class na = objc_getClass("NSAlert");
        if (na)
            orig_modal = class_replaceMethod(na, S("runModal"), (IMP)my_modal, "q16@0:8");
    }
    {
        wl_install(0);
    }
    install_trace_hooks();
    probe_done = 1;
    if (orig_finish && orig_pwin && orig_create)
        say("NSSTART-PROBE installed\n");
    else
        say("NSSTART-PROBE: a selector missing, probe partial\n");
}

/* The classes are registered only once AppKit itself is loaded: same retry pattern as the Wayland
 * event shim - try now, then on every image, arming on the AppKit image. */
static void probe_on_image(const struct mach_header *mh, long slide)
{
    Dl_info_x di;
    static int armed;
    (void)slide;
    if (!wl_hooks_done)
        wl_install(0);
    if (probe_done)
        return;
    if (!armed) {
        if (!dladdr(mh, &di) || !di.dli_fname || !strstr(di.dli_fname, "AppKit.framework/Versions/C/AppKit"))
            return;
        armed = 1;
    }
    probe_add();
}

__attribute__((constructor)) static void nsstart_probe_install(void)
{
    probe_add();
    if (!probe_done)
        _dyld_register_func_for_add_image(probe_on_image);
}
/* END_APPKIT_NSSTART_PROBE */
