/* AppKitExtras behaviour: the NSWindow / NSEvent / NSApplication / NSImage selectors the Chrome framework sends and this AppKit
 * does not implement (each came back through the forward handler as OBJC-FWD-MISS and a zero).
 *
 * Added once AppKit is mapped (add-image retry as in screen.c and calayer.c); an existing method of the same name is left alone
 * (class_addMethod does not replace). The classes carry no room for new ivars, so every stored value is an associated object
 * on the receiver.
 *   -[NSWindow setAnimationBehavior:] (stored)
 *   +[NSEvent pressedMouseButtons] = 0 (no button held)
 *   -[NSApplication isFullKeyboardAccessEnabled] = NO (on the class, so the Chrome subclass inherits it)
 *   +[NSImage imageWithSystemSymbolName:accessibilityDescription:] = nil (no SF Symbols)
 *   +[NSAccessibilityRemoteUIElement remoteTokenForLocalUIElement:] = empty NSData (skipped when AppKit has no such class)
 *   +[NSAccessibilityRemoteUIElement setRemoteUIApp:] accepted: there is no remote UI service to switch on
 */
/* START_APPKIT_WINDOW_FILL */
#include "../objc-proto.h"
extern Class object_getClass(id obj);
extern unsigned char class_addMethod(Class cls, SEL name, IMP imp, const char *types);
extern void objc_setAssociatedObject(id object, const void *key, id value, unsigned long policy);
extern id objc_getAssociatedObject(id object, const void *key);
struct mach_header;
extern void _dyld_register_func_for_add_image(void (*func)(const struct mach_header *, long));

#define ASSOC_RETAIN 01401

static char key_animation, key_touchtypes;

static void keep_long(id self, const void *key, long v)
{
    id n = MSG(id, id, SEL, long)(objc_getClass("NSNumber"), sel_registerName("numberWithInteger:"), v);
    objc_setAssociatedObject(self, key, n, ASSOC_RETAIN);
}

static void win_set_animation(id self, SEL cmd, long v) { (void)cmd; keep_long(self, &key_animation, v); }

/* START_NSVIEW_TOUCH_TYPES
 * Contract: -[NSView allowedTouchTypes] / -setAllowedTouchTypes: round-trip the touch type mask
 * (NSTouchTypeMask, NSUInteger) in an associated object; unset reads 0 (no touch). Measured as
 * OBJC-FWD-MISS -[RenderWidgetHostViewCocoa allowedTouchTypes] and -setAllowedTouchTypes: in the
 * r46g22 canon (the Chrome view inherits NSView, which had neither). */
static unsigned long view_touch_types(id self, SEL cmd)
{
    id v = objc_getAssociatedObject(self, &key_touchtypes);
    (void)cmd;
    return v ? MSG(unsigned long, id, SEL)(v, sel_registerName("unsignedLongValue")) : 0;
}
static void view_set_touch_types(id self, SEL cmd, unsigned long mask)
{
    id n = MSG(id, id, SEL, unsigned long)(objc_getClass("NSNumber"), sel_registerName("numberWithUnsignedLong:"), mask);
    (void)cmd;
    objc_setAssociatedObject(self, &key_touchtypes, n, ASSOC_RETAIN);
}
/* END_NSVIEW_TOUCH_TYPES */

/* START_NSWINDOW_TITLEBAR_LAYOUT_DIRECTION
 * Contract: -[NSWindow windowTitlebarLayoutDirection] answers left-to-right (0), the layout of
 * the only interface this guest builds; read-only, no storage. Measured as
 * OBJC-FWD-MISS -[BrowserNativeWidgetWindow windowTitlebarLayoutDirection] in r46g22. */
static long win_titlebar_layout(id self, SEL cmd) { (void)self; (void)cmd; return 0; }
/* END_NSWINDOW_TITLEBAR_LAYOUT_DIRECTION */

static unsigned long ev_pressed_buttons(id self, SEL cmd) { (void)self; (void)cmd; return 0; }
static signed char app_full_keyboard(id self, SEL cmd) { (void)self; (void)cmd; return 0; }
static id img_symbol(id self, SEL cmd, id name, id desc) { (void)self; (void)cmd; (void)name; (void)desc; return 0; }
static id ax_remote_token(id self, SEL cmd, id elem)
{
    (void)self; (void)cmd; (void)elem;
    return MSG(id, id, SEL)(objc_getClass("NSData"), sel_registerName("data"));
}

static void ax_set_remote_ui_app(id self, SEL cmd, signed char app) { (void)self; (void)cmd; (void)app; }

static int done;

static void try_add(void)
{
    Class win, view, ev, app, img, ax;
    if (done)
        return;
    win = objc_getClass("NSWindow");
    view = objc_getClass("NSView");
    ev = objc_getClass("NSEvent");
    app = objc_getClass("NSApplication");
    img = objc_getClass("NSImage");
    ax = objc_getClass("NSAccessibilityRemoteUIElement");   /* absent: skipped, never created here */
    if (!win || !view || !ev || !app || !img)
        return;
    class_addMethod(win, sel_registerName("setAnimationBehavior:"), (IMP)win_set_animation, "v24@0:8q16");
    class_addMethod(object_getClass((id)ev), sel_registerName("pressedMouseButtons"), (IMP)ev_pressed_buttons, "Q16@0:8");
    class_addMethod(app, sel_registerName("isFullKeyboardAccessEnabled"), (IMP)app_full_keyboard, "c16@0:8");
    class_addMethod(object_getClass((id)img), sel_registerName("imageWithSystemSymbolName:accessibilityDescription:"), (IMP)img_symbol, "@32@0:8@16@24");
    if (ax) {
        class_addMethod(object_getClass((id)ax), sel_registerName("remoteTokenForLocalUIElement:"), (IMP)ax_remote_token, "@24@0:8@16");
        class_addMethod(object_getClass((id)ax), sel_registerName("setRemoteUIApp:"), (IMP)ax_set_remote_ui_app, "v20@0:8c16");
    }
    /* START_APPKIT_EXTRA_METHOD_WIRING */
    class_addMethod(view, sel_registerName("allowedTouchTypes"), (IMP)view_touch_types, "Q16@0:8");
    class_addMethod(view, sel_registerName("setAllowedTouchTypes:"), (IMP)view_set_touch_types, "v24@0:8Q16");
    class_addMethod(win, sel_registerName("windowTitlebarLayoutDirection"), (IMP)win_titlebar_layout, "q16@0:8");
    /* END_APPKIT_EXTRA_METHOD_WIRING */
    done = 1;
}

static void on_image(const struct mach_header *mh, long slide) { (void)mh; (void)slide; try_add(); }

__attribute__((constructor)) static void appkit_extras_window(void)
{
    try_add();
    if (!done)
        _dyld_register_func_for_add_image(on_image);
}
/* END_APPKIT_WINDOW_FILL */
