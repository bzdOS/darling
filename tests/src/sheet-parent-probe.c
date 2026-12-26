/* sheet-parent-probe: sheetParent and keyViewSelectionDirection, the window methods Chromium missed.
 * Only libSystem is linked; AppKit and libobjc load at run time. This probe runs in the window gate
 * because beginSheet: creates windows. Cases: sheet-parent, selection-direction.
 * Prints "CHROME-WINDOW <case> ok|FAIL: <measurements>" and
 * "PROBE-OK sheet-parent: N cases" or "PROBE-FAIL sheet-parent: F of N cases failed"; exit 0 / 1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <setjmp.h>
#include <dlfcn.h>

typedef void *id;
typedef void *SEL;
typedef struct { double x, y; } Pt;
typedef struct { double w, h; } Sz;
typedef struct { Pt at; Sz size; } R;
typedef struct { id receiver; void *super; } Super;

static void *msg, *msg_super;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void (*exceptionThrow)(id);
static void (*setUncaught)(void (*)(id));
static char (*addMethod)(void *, SEL, void *, const char *);
static void *(*allocateClass)(void *, const char *, unsigned long);
static void (*registerClass)(void *);

#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int bad, total;
static int observed[12], observed_n;
static int throw_in_selection, nested_trigger;
static id nested_view, exception_parent;
static int exception_direction;
static jmp_buf recover;
/* START_SHEET_PROBE_MODAL_GLOBALS */
static id modal_app, modal_sheet, modal_during;
static int modal_timer_fired;
/* END_SHEET_PROBE_MODAL_GLOBALS */

static void res(const char *name, int ok, const char *fmt, ...)
{
    va_list ap;
    printf("CHROME-WINDOW %s %s: ", name, ok ? "ok" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    total++;
    if (!ok)
        bad++;
}

static id str(const char *s)
{
    return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

static R rect(double x, double y, double w, double h)
{
    R r;
    r.at.x = x; r.at.y = y; r.size.w = w; r.size.h = h;
    return r;
}

static id make_window(void *cls, R frame)
{
    return SEND(id, R, unsigned long, unsigned long, char)(
        SEND(id)(cls, S("alloc")),
        S("initWithContentRect:styleMask:backing:defer:"),
        frame, 0, 2, 1);
}

static void *need(void *lib, const char *name)
{
    void *p = dlsym(lib, name);
    if (!p) {
        printf("PROBE-FAIL sheet-parent: %s: %s\n", name, dlerror());
        exit(1);
    }
    return p;
}

static char accepts_first(id self, SEL _cmd)
{
    (void) self; (void) _cmd;
    return 1;
}

static void uncaught(id exception)
{
    (void) exception;
    if (exception_parent != NULL)
        exception_direction = (int) SEND(int)(exception_parent, S("keyViewSelectionDirection"));
    /* The exception has already unwound through @try/@finally of _selectKeyViews:,
       so the window's direction is restored before this callback; longjmp skips
       no pending restoration. */
    longjmp(recover, 1);
}

/* START_SHEET_PROBE_MODAL_TIMER */
static void on_modal_timer(id self, SEL _cmd, id timer)
{
    (void) self;
    (void) _cmd;
    (void) timer;
    modal_timer_fired = 1;
    modal_during = SEND(id)(modal_sheet, S("sheetParent"));
    SEND(void, id, long)(modal_app, S("endSheet:returnCode:"), modal_sheet, 0L);
}
/* END_SHEET_PROBE_MODAL_TIMER */

static id probe_make_first_responder(id self, SEL _cmd, id responder)
{
    int d = (int) SEND(int)(self, S("keyViewSelectionDirection"));
    if (observed_n < 12)
        observed[observed_n++] = d;
    if (nested_trigger && responder == nested_view) {
        nested_trigger = 0;
        SEND(void, id)(self, S("selectPreviousKeyView:"), self);
    }
    if (throw_in_selection && responder != NULL) {
        id exc = SEND(id, id, id, id)(C("NSException"), S("exceptionWithName:reason:userInfo:"),
                                      str("ChromeMethodsProbe"), str("selection failure"), NULL);
        exceptionThrow(exc);
    }
    Super up = { self, C("NSWindow") };
    return ((id (*)(Super *, SEL, id))msg_super)(&up, _cmd, responder);
}

int main(void)
{
    void *appkit = dlopen("/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit", 2);
    void *lib = dlopen(NULL, 2);
    if (!appkit || !lib) {
        printf("PROBE-FAIL sheet-parent: dlopen\n");
        return 1;
    }
    msg = need(lib, "objc_msgSend");
    msg_super = need(lib, "objc_msgSendSuper");
    exceptionThrow = (void (*)(id))need(lib, "objc_exception_throw");
    setUncaught = (void (*)(void (*)(id)))need(lib, "objc_setUncaughtExceptionHandler");
    getClass = (id (*)(const char *))need(lib, "objc_getClass");
    selector = (SEL (*)(const char *))need(lib, "sel_registerName");
    allocateClass = (void *(*)(void *, const char *, unsigned long))need(lib, "objc_allocateClassPair");
    addMethod = (char (*)(void *, SEL, void *, const char *))need(lib, "class_addMethod");
    registerClass = (void (*)(void *))need(lib, "objc_registerClassPair");

    id pool = SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));
    id app = SEND(id)(C("NSApplication"), S("sharedApplication"));

    SEND(id)(C("NSWindow"), S("class"));
    void *window_class = allocateClass(C("NSWindow"), "SheetParentWindow", 0);
    addMethod(window_class, S("makeFirstResponder:"), (void *)probe_make_first_responder, "@@:@");
    registerClass(window_class);

    void *view_class = allocateClass(C("NSView"), "SelectionResponderView", 0);
    addMethod(view_class, S("acceptsFirstResponder"), (void *)accepts_first, "c@:");
    registerClass(view_class);

    void *modal_timer_class = allocateClass(C("NSObject"), "SheetModalTimer", 0);
    addMethod(modal_timer_class, S("fire:"), (void *)on_modal_timer, "v24@0:8@16");
    registerClass(modal_timer_class);

    id parent = make_window(window_class, rect(0, 0, 120, 80));
    id sheet = make_window(window_class, rect(0, 0, 80, 40));
    id plain = make_window(window_class, rect(0, 0, 80, 40));
    char responds = (char) SEND(char, SEL)(parent, S("respondsToSelector:"), S("sheetParent"));
    id plain_parent = SEND(id)(plain, S("sheetParent"));
    SEND(void, id, id, id, SEL, void *)(app, S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
                                       sheet, parent, NULL, NULL, NULL);
    id during = SEND(id)(sheet, S("sheetParent"));
    SEND(void, id)(app, S("endSheet:"), sheet);
    id after = SEND(id)(sheet, S("sheetParent"));
    res("sheet-parent", responds != 0 && plain_parent == NULL && during == parent && after == NULL,
        "responds=%d plain=%p during=%p parent=%p after=%p",
        responds != 0, plain_parent, during, parent, after);

    /* START_SHEET_PROBE_MODAL_CASE */
    id defaults = SEND(id)(C("NSUserDefaults"), S("standardUserDefaults"));
    SEND(void, signed char, id)(defaults, S("setBool:forKey:"), 1, str("NSRunAllSheetsAsModalPanel"));
    id modal_parent = make_window(window_class, rect(40, 40, 140, 90));
    id modal_window = make_window(window_class, rect(50, 50, 80, 40));
    modal_app = app;
    modal_sheet = modal_window;
    modal_during = NULL;
    modal_timer_fired = 0;
    void *mode_sym = dlsym(appkit, "NSModalPanelRunLoopMode");
    id modal_mode = mode_sym ? *(id *)mode_sym : str("NSModalPanelRunLoopMode");
    id timer_target = SEND(id)(SEND(id)((id)modal_timer_class, S("alloc")), S("init"));
    id timer = SEND(id, double, id, SEL, id, signed char)(C("NSTimer"),
        S("timerWithTimeInterval:target:selector:userInfo:repeats:"),
        0.05, timer_target, S("fire:"), NULL, 0);
    SEND(void, id, id)(SEND(id)(C("NSRunLoop"), S("currentRunLoop")),
        S("addTimer:forMode:"), timer, modal_mode);
    SEND(void, id, id, id, SEL, void *)(app,
        S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
        modal_window, modal_parent, NULL, NULL, NULL);
    id modal_after = SEND(id)(modal_window, S("sheetParent"));
    SEND(void, signed char, id)(defaults, S("setBool:forKey:"), 0, str("NSRunAllSheetsAsModalPanel"));
    res("sheet-parent-modal-panel",
        modal_timer_fired && modal_during != modal_window &&
        (modal_during == NULL || modal_during == modal_parent) && modal_after == NULL,
        "fired=%d during=%p parent=%p sheet=%p after=%p",
        modal_timer_fired, modal_during, modal_parent, modal_window, modal_after);
    /* END_SHEET_PROBE_MODAL_CASE */

    id content = SEND(id, R)(SEND(id)(C("NSView"), S("alloc")), S("initWithFrame:"), rect(0, 0, 120, 80));
    id v1 = SEND(id, R)(SEND(id)((id)view_class, S("alloc")), S("initWithFrame:"), rect(4, 4, 40, 16));
    id v2 = SEND(id, R)(SEND(id)((id)view_class, S("alloc")), S("initWithFrame:"), rect(52, 4, 40, 16));
    SEND(void, id)(parent, S("setContentView:"), content);
    SEND(void, id)(content, S("addSubview:"), v1);
    SEND(void, id)(content, S("addSubview:"), v2);
    SEND(void, id)(v1, S("setNextKeyView:"), v2);
    SEND(void, id)(v2, S("setNextKeyView:"), v1);
    SEND(id, id)(parent, S("makeFirstResponder:"), v1);

    observed_n = 0;
    int before_dir = (int) SEND(int)(parent, S("keyViewSelectionDirection"));
    SEND(void, id)(parent, S("selectNextKeyView:"), parent);
    int after_next = (int) SEND(int)(parent, S("keyViewSelectionDirection"));
    SEND(void, id)(parent, S("selectPreviousKeyView:"), parent);
    int after_prev = (int) SEND(int)(parent, S("keyViewSelectionDirection"));
    int n1 = observed_n > 0 ? observed[0] : -1, n2 = observed_n > 1 ? observed[1] : -1;

    observed_n = 0;
    nested_view = v2;
    nested_trigger = 1;
    SEND(void, id)(parent, S("selectNextKeyView:"), parent);
    nested_trigger = 0;
    int nested = observed_n > 1 ? observed[1] : -1;
    int after_nested = (int) SEND(int)(parent, S("keyViewSelectionDirection"));

    observed_n = 0;
    exception_parent = parent;
    setUncaught(uncaught);
    throw_in_selection = 1;
    if (setjmp(recover) == 0)
        SEND(void, id)(parent, S("selectNextKeyView:"), parent);
    throw_in_selection = 0;
    exception_parent = NULL;
    int after_throw = (int) SEND(int)(parent, S("keyViewSelectionDirection"));
    observed_n = 0;
    SEND(void, id)(parent, S("selectNextKeyView:"), parent);
    int after_recover = observed_n > 0 ? observed[0] : -1;
    int sel_ok = before_dir == 0 && n1 == 1 && n2 == 2 && after_next == 0 && after_prev == 0 &&
                 nested == 2 && after_nested == 0 && exception_direction == 0 &&
                 after_throw == 0 && after_recover == 1;
    res("selection-direction", sel_ok,
        "before=%d next=%d prev=%d after_next=%d after_prev=%d nested=%d after_nested=%d exception=%d after_throw=%d recover=%d",
        before_dir, n1, n2, after_next, after_prev, nested, after_nested,
        exception_direction, after_throw, after_recover);

    SEND(void)(pool, S("drain"));
    if (bad)
        printf("PROBE-FAIL sheet-parent: %d of %d cases failed\n", bad, total);
    else
        printf("PROBE-OK sheet-parent: %d cases\n", total);
    return bad != 0;
}
