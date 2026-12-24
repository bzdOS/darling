/* AppKitExtras behaviour: what the Wayland backend does not do with compositor events.
 *
 * The backend waits for events in the run loop and hands their results to AppKit in -[WaylandDisplay
 * _deliverWindowState], outside libwayland. That method is wrapped once the backend is loaded (add-image retry as in
 * screen.c): first the compositor resize recorded during the dispatch is applied, then the backend's own delivery runs.
 * A connection error ends the process here. If the method or the wl_display ivar is missing, nothing is changed. */
#include "../objc-proto.h"
typedef void *Ivar;
typedef void *Method;
extern Method class_getInstanceMethod(Class cls, SEL name);
extern IMP class_replaceMethod(Class cls, SEL name, IMP imp, const char *types);
extern Ivar class_getInstanceVariable(Class cls, const char *name);
extern long ivar_getOffset(Ivar iv);
extern void *dlopen(const char *path, int mode);
extern void *dlsym(void *handle, const char *name);
extern unsigned int _dyld_image_count(void);
extern const char *_dyld_get_image_name(unsigned int index);
extern char *strstr(const char *a, const char *b);
extern unsigned long strlen(const char *a);
extern long write(int, const void *, unsigned long);
extern int snprintf(char *buf, unsigned long size, const char *fmt, ...);
extern void _exit(int status);
struct mach_header;
extern void _dyld_register_func_for_add_image(void (*func)(const struct mach_header *, long));

#define RTLD_NOLOAD 0x10
#define RTLD_LAZY 1

/* Compositor-driven resize. The backend's xdg_toplevel.configure callback ignores width/height, so after sway tiled the
 * window the shm buffer stayed at the size it was created with. -[WaylandWindow initWithDelegate:] is wrapped: once it has
 * returned, the window's xdg_toplevel proxy gets a copy of its listener whose configure records the size and then calls
 * the original; the recorded size is applied after the dispatch (outside libwayland) by resizing the NSWindow frame, which
 * makes the backend rebuild its context and reallocate the shm buffers at the next flush. Layout of wl_proxy (libwayland):
 * object{interface,implementation,id}=24 bytes, display, queue, flags/refcount, user_data at 48; the layout is verified
 * (user_data == window) before the listener is replaced. */
typedef struct { double x, y, w, h; } RectD;
extern void objc_msgSend_stret(void *, id, SEL, ...);
static IMP orig_win_init;
static void *orig_listener[4], *my_listener[4];
static long toplevel_off = -1, wdelegate_off = -1;
static id pending_win;
static int pending_w, pending_h;
/* fix-occlusion: the WaylandWindow proxy already given the real map/visibility post,
 * so the occlusion notification fires once per window at the compositor transition. */
static id real_occl_win;

/* START_WAYLAND_HELD_WINDOW
 * The pointers above are used after libwayland returns, and a dispatch or roundtrip inside AppKit can close the window
 * before that: each one holds a reference. A closed window is invalidated first, so its delegate reads nil. */
static void hold_window(id *slot, id win)
{
    id old = *slot;
    *slot = win ? ((id (*)(id, SEL))objc_msgSend)(win, S("retain")) : 0;
    if (old)
        ((void (*)(id, SEL))objc_msgSend)(old, S("release"));
}
/* END_WAYLAND_HELD_WINDOW */

static void my_toplevel_configure(void *data, void *toplevel, int w, int h, void *states)
{
    ((void (*)(void *, void *, int, int, void *))orig_listener[0])(data, toplevel, w, h, states);
    if (w > 0 && h > 0) {
        hold_window(&pending_win, (id)data);
        pending_w = w;
        pending_h = h;
    }
}

static int apply_pending(void)
{
    RectD f;
    id win = pending_win, del;
    if (!win || wdelegate_off < 0)
        return 0;
    pending_win = 0;
    ((id (*)(id, SEL))objc_msgSend)(win, S("autorelease"));
    del = *(id *)((char *)win + wdelegate_off);
    if (!del)
        return 0;
    /* START_WAYLAND_ORDERED_OUT */
    /* A configure can arrive after AppKit ordered the window out: making it visible would bring it back. */
    if (((signed char (*)(id, SEL))objc_msgSend)(win, S("isOrderedOut")))
        return 0;
    /* END_WAYLAND_ORDERED_OUT */
    /* START_OCCLUSION_REAL_LIFECYCLE
     * Contract: pending_win is set only by the xdg_toplevel configure listener on a real
     * compositor map/configure with w,h>0, and apply_pending runs outside libwayland after
     * the event wait/dispatch. On the first such transition for a window, make AppKit
     * visibility match the already-mapped backend window and post the occlusion
     * notification once, so Chromium's NSWindowDidChangeOcclusionStateNotification observer
     * refreshes its cache at the genuine Wayland map/order-front lifecycle instead of from
     * a probe create-time force. Main thread only (event wait and AppKit are main thread). */
    if (real_occl_win != win) {
        id notif_name;
        /* held: a new window at the address of a freed one would count as already posted */
        hold_window(&real_occl_win, win);
        ((void (*)(id, SEL, signed char))objc_msgSend)(del, S("setIsVisible:"), 1);
        notif_name = ((id (*)(id, SEL, const char *))objc_msgSend)(
            (id)objc_getClass("NSString"), S("stringWithUTF8String:"),
            "NSWindowDidChangeOcclusionStateNotification");
        if (notif_name)
            ((void (*)(id, SEL, id))objc_msgSend)(del, S("postNotificationName:"), notif_name);
        {
            static const char occ_msg[] = "OCCL-LOG REAL TRANSITION: wayland-events xdg_toplevel_configure map -> setIsVisible+occlusion post\n";
            write(2, occ_msg, sizeof(occ_msg) - 1);
        }
    }
    /* END_OCCLUSION_REAL_LIFECYCLE */
    objc_msgSend_stret(&f, del, S("frame"));
    if ((int)f.w == pending_w && (int)f.h == pending_h)
        return 0;
    f.w = pending_w;
    f.h = pending_h;
    ((void (*)(id, SEL, RectD, char))objc_msgSend)(del, S("setFrame:display:"), f, 1);
    write(2, "WAYLAND-EVENTS: configure resize applied\n", 41);
    return 1;
}

static id win_init(id self, SEL cmd, id delegate)
{
    id r = ((id (*)(id, SEL, id))orig_win_init)(self, cmd, delegate);
    if (r && toplevel_off >= 0) {
        char *proxy = *(char **)((char *)r + toplevel_off);
        if (proxy && *(void **)(proxy + 48) == (void *)r && *(void **)(proxy + 8) &&
            *(void **)(proxy + 8) != (void *)my_listener) {
            int i;
            for (i = 0; i < 4; i++)
                orig_listener[i] = ((void **)*(void **)(proxy + 8))[i];
            for (i = 0; i < 4; i++)
                my_listener[i] = orig_listener[i];
            my_listener[0] = (void *)my_toplevel_configure;
            *(void **)(proxy + 8) = (void *)my_listener;
        } else
            write(2, "WAYLAND-EVENTS: xdg_toplevel proxy layout unexpected, resize hook off\n", 70);
    }
    return r;
}

static IMP orig_deliver;
static int (*p_get_error)(void *);
static unsigned int (*p_get_protocol_error)(void *, const void **, unsigned int *);
static long display_off = -1;

/* START_WAYLAND_DISCONNECT
 * A connection error is final: every later read and dispatch fails at once and the socket stays readable, so waiting
 * on would only spin. An AppKit application ends when it loses the window server, and so does this one, without exit
 * handlers: they would talk to the display that is gone. Numbers are the host's (errno of the host libwayland). */
static void check_connection(void *d)
{
    char line[160];
    const struct { const char *name; } *iface = 0;
    unsigned int id = 0, code = 0;
    int err, n;
    if (!p_get_error || !(err = p_get_error(d)))
        return;
    if (p_get_protocol_error)
        code = p_get_protocol_error(d, (const void **)&iface, &id);
    if (iface)
        n = snprintf(line, sizeof(line), "WAYLAND-EVENTS: protocol error %u on %s@%u (errno %d), terminating\n", code,
                     iface->name, id, err);
    else
        n = snprintf(line, sizeof(line), "WAYLAND-EVENTS: connection to the compositor lost (errno %d), terminating\n", err);
    if (n > 0)
        write(2, line, n < (int)sizeof(line) ? (unsigned long)n : sizeof(line) - 1);
    _exit(1);
}
/* END_WAYLAND_DISCONNECT */

static signed char wayland_deliver_state(id self, SEL cmd)
{
    void *d = display_off >= 0 ? *(void **)((char *)self + display_off) : 0;
    int resized;
    if (d)
        check_connection(d);
    resized = apply_pending();
    return (signed char)(((signed char (*)(id, SEL))orig_deliver)(self, cmd) || resized);
}

static void *backend_handle(void)
{
    unsigned int i, n = _dyld_image_count();
    for (i = 0; i < n; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (nm && strstr(nm, "Wayland.backend/Contents/MacOS/Wayland"))
            return dlopen(nm, RTLD_NOLOAD | RTLD_LAZY);
    }
    return 0;
}

static int done;

static void note(const char *msg, unsigned long n)
{
    static unsigned int shown;
    unsigned int bit = 1u << (n & 15);
    if (shown & bit)
        return;
    shown |= bit;
    write(2, msg, n);
}
#define NOTE(m) note(m "\n", sizeof(m))

static void try_add(void)
{
    Class c;
    void *h;
    Ivar iv;
    if (done)
        return;
    c = objc_getClass("WaylandDisplay");
    if (!c) {
        NOTE("WAYLAND-EVENTS: class WaylandDisplay not registered yet");
        return;
    }
    h = backend_handle();
    if (!h) {
        NOTE("WAYLAND-EVENTS: backend image handle not found");
        return;
    }
    p_get_error = dlsym(h, "wl_display_get_error");
    p_get_protocol_error = dlsym(h, "wl_display_get_protocol_error");
    iv = class_getInstanceVariable(c, "_display");
    if (iv)
        display_off = ivar_getOffset(iv);
    /* class_replaceMethod would add a missing method and leave nothing to call */
    if (!class_getInstanceMethod(c, S("_deliverWindowState")) || display_off < 0) {
        NOTE("WAYLAND-EVENTS: -_deliverWindowState or _display ivar not found, nothing changed");
        done = 1;
        return;
    }
    orig_deliver = class_replaceMethod(c, S("_deliverWindowState"), (IMP)wayland_deliver_state, "c16@0:8");
    done = orig_deliver != 0;
    c = objc_getClass("WaylandWindow");
    if (done && c && !orig_win_init) {
        iv = class_getInstanceVariable(c, "_xdgToplevel");
        toplevel_off = iv ? ivar_getOffset(iv) : -1;
        iv = class_getInstanceVariable(c, "_delegate");
        wdelegate_off = iv ? ivar_getOffset(iv) : -1;
        if (toplevel_off >= 0 && wdelegate_off >= 0)
            orig_win_init = class_replaceMethod(c, S("initWithDelegate:"), (IMP)win_init, "@24@0:8@16");
    }
    if (done && !p_get_error)
        NOTE("WAYLAND-EVENTS: wl_display_get_error not found, a lost connection goes unnoticed");
    if (done)
        NOTE("WAYLAND-EVENTS installed: compositor resizes applied in -[WaylandDisplay _deliverWindowState]");
}

typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } Dl_info_x;
extern int dladdr(const void *, Dl_info_x *);
extern Class object_getClass(id obj);

/* The backend bundle is loaded by AppKit at run time and its class is registered after the image callbacks ran, so the
 * replacement cannot be installed from the image callback. +[NSDisplay currentDisplay] is asked for by AppKit every time it
 * needs the display, by which time the Wayland display exists: that is hooked to install the replacement (once). */
static IMP orig_current;
static int hooked;

static id current_display(id self, SEL cmd)
{
    id d = ((id (*)(id, SEL))orig_current)(self, cmd);
    if (!done)
        try_add();
    return d;
}

static void hook_current(void)
{
    Class c, meta;
    if (hooked)
        return;
    c = objc_getClass("NSDisplay");
    if (!c)
        return;
    meta = object_getClass(c);
    orig_current = class_replaceMethod(meta, S("currentDisplay"), (IMP)current_display, "@16@0:8");
    hooked = orig_current != 0;
}

/* The image add-callback fires for every dyld image including bundle-loaded ones like Wayland.backend.
 * Hook NSDisplay+currentDisplay once AppKit appears (that method retries try_add on each call), and after
 * AppKit is armed, also directly check for WaylandDisplay/WaylandWindow classes because CFBundle runtime
 * loads may not trigger ObjC registration at the right time for these probe functions to catch. */
static void on_image(const struct mach_header *mh, long slide)
{
    Dl_info_x di;
    static int armed; /* set once AppKit itself was seen: its classes may be registered a moment later, retry then */
    (void)slide;
    if (!armed) {
        if (!dladdr(mh, &di) || !di.dli_fname || !strstr(di.dli_fname, "AppKit.framework/Versions/C/AppKit"))
            return;
        armed = 1;
        hook_current();
    } else if (!done && !hooked) {
        /* Once armed but still not hooked, try again — NSDisplay might have appeared
         * via CFBundle load since we last checked. */
        hook_current();
    }
    /* After armed, try to patch the backend regardless of hooked state:
     * CFBundle runtime loads may register classes at unpredictable times,
     * so we check here as a safety net. */
    if (armed && !done)
        try_add();
}

__attribute__((constructor)) static void appkit_extras_wayland_events(void)
{
    hook_current();
    try_add();
    if (!hooked)
        _dyld_register_func_for_add_image(on_image);
}
