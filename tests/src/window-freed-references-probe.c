/* window-freed-references-probe: a window with a first responder, a tracking area, a sheet and a child
 * window is closed and released from a timer inside the event loop, then the loop runs for two seconds.
 * The probe checks that the window and its attachments are really freed once, that no message reaches a
 * freed responder or tracking-area owner, and that keyWindow/mainWindow do not point to freed memory.
 * Needs a wlroots compositor with a virtual keyboard (virtual-input.h); the only link dependency is
 * libSystem, everything else is loaded at run time. Prints "WINDOW-FREED-REFERENCES <case> ok|FAIL
 * (...)" and then "PROBE-OK window-freed-references-probe: N cases" or
 * "PROBE-FAIL window-freed-references-probe: F of N cases failed"; exit code 0 / 1.
 * It also checks that a window leaves the application list on its last release without an event loop
 * turn, and that closing/releasing a window from a delegate callback during enumeration is safe.
 * Set PROBE_RETAINS=1 (PROBE_ENV) to trace retain/release/autorelease of the three windows with the
 * caller address resolved by dladdr; off by default. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>

#define FW "/System/Library/Frameworks/"
#define PUMP_SECS 2
#define FREED_MAX 64

typedef void *id;
typedef void *SEL;
typedef struct { double x, y, w, h; } Rect;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL window-freed-references-probe: %s%s%s\n",
	    what, why ? ": " : "", why ? why : "");
	fflush(stdout);
	exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

#include "virtual-input.h"

static void res(const char *name, int ok, const char *detail)
{
	printf("WINDOW-FREED-REFERENCES %s %s (%s)\n", name, ok ? "ok" : "FAIL", detail);
	fflush(stdout);
	total++;
	failed += !ok;
}

static id app, run_mode;
static id window_obj, sheet_obj, child_obj, owner_obj, sheet_delegate, trigger_obj;
static id window_addr, child_addr, sheet_addr;
static id key_before, main_before;
static int first_responder_ok, tracking_added, sheet_begun, child_attached;
static int window_deallocs, child_deallocs, sheet_deallocs;
static int responder_deallocs, owner_deallocs;
static int first_responder_calls, owner_events;
static int bad_first_responder_calls, bad_owner_calls;
static int did_end_calls;
static int trace_retains;
static id extra_addr, enum_a_addr, enum_b_addr, enum_c_addr;
static id wayland_addr;
static id enum_b_obj, enum_c_obj;
static int enum_will_close_calls, enum_did_hide_calls;
static int delegate_notes, outline_deallocs;
static id freed[FREED_MAX];
static int freed_n;
static void *(*runtime_object_getClass)(void *);
static void *(*runtime_class_getInstanceVariable)(void *, const char *);
static long (*runtime_ivar_getOffset)(void *);

static void forget_freed(id addr)
{
	for (int i = 0; i < freed_n; i++) {
		if (freed[i] == addr) {
			for (int j = i; j + 1 < freed_n; j++)
				freed[j] = freed[j + 1];
			freed_n--;
			return;
		}
	}
}

static void remember_freed(id addr)
{
	if (addr && freed_n < FREED_MAX)
		freed[freed_n++] = addr;
}

static int was_freed(id addr)
{
	for (int i = 0; i < freed_n; i++)
		if (freed[i] == addr)
			return 1;
	return 0;
}

static void **slot_in(void *cls, id obj, const char *name)
{
	void *ivar;
	if (!cls || !obj || !runtime_class_getInstanceVariable || !runtime_ivar_getOffset)
		return 0;
	ivar = runtime_class_getInstanceVariable(cls, name);
	if (!ivar)
		return 0;
	return (void **)((char *)obj + runtime_ivar_getOffset(ivar));
}

static id observer_record_for(id nc, id object_addr)
{
	void **observers_slot = slot_in(C("NSNotificationCenter"), nc, "_observers");
	id observers = observers_slot ? *observers_slot : 0;
	if (!observers)
		return 0;
	unsigned long count = (unsigned long)SEND(unsigned long)(observers, S("count"));
	for (unsigned long i = 0; i < count; i++) {
		id record = SEND(id, unsigned long)(observers, S("objectAtIndex:"), i);
		if (!record)
			continue;
		void *cls = runtime_object_getClass ? runtime_object_getClass(record) : 0;
		void **object_slot = slot_in(cls, record, "_object");
		if (object_slot && *object_slot == object_addr)
			return record;
	}
	return 0;
}

static int observer_records_for(id nc, id object_addr)
{
	void **observers_slot = slot_in(C("NSNotificationCenter"), nc, "_observers");
	id observers = observers_slot ? *observers_slot : 0;
	if (!observers)
		return -1;
	unsigned long count = (unsigned long)SEND(unsigned long)(observers, S("count"));
	int found = 0;
	for (unsigned long i = 0; i < count; i++) {
		id record = SEND(id, unsigned long)(observers, S("objectAtIndex:"), i);
		if (!record)
			continue;
		void *cls = runtime_object_getClass ? runtime_object_getClass(record) : 0;
		void **object_slot = slot_in(cls, record, "_object");
		if (object_slot && *object_slot == object_addr)
			found++;
	}
	return found;
}

static int observer_delegate_dead(id nc, id object_addr)
{
	id record = observer_record_for(nc, object_addr);
	if (!record)
		return 0;
	void *cls = runtime_object_getClass ? runtime_object_getClass(record) : 0;
	void **weak_slot = slot_in(cls, record, "_weakObserver");
	void **uses_slot = slot_in(cls, record, "_usesWeakReference");
	return uses_slot && *(signed char *)uses_slot != 0 &&
	    weak_slot && *weak_slot == 0;
}

static int window_list_contains(id addr)
{
	id windows = SEND(id)(app, S("windows"));
	unsigned long count = (unsigned long)SEND(unsigned long)(windows, S("count"));

	for (unsigned long i = 0; i < count; i++)
		if (SEND(id, unsigned long)(windows, S("objectAtIndex:"), i) == addr)
			return 1;
	return 0;
}

static const char *window_tag(id obj)
{
	if (obj == window_addr)
		return "window";
	if (obj == child_addr)
		return "child";
	if (obj == sheet_addr)
		return "sheet";
	return "other";
}

static void trace_call(const char *op, id self, unsigned long count, void *caller)
{
	if (!trace_retains)
		return;
	Dl_info info;
	memset(&info, 0, sizeof info);
	int found = dladdr(caller, &info);
	const char *image = found && info.dli_fname ? info.dli_fname : "?";
	const char *symbol = found && info.dli_sname ? info.dli_sname : "?";
	void *base = found && info.dli_saddr ? info.dli_saddr : info.dli_fbase;
	unsigned long offset = base ? (unsigned long)((char *)caller - (char *)base) : 0;
	char line[512];
	int n = snprintf(line, sizeof line,
	    "RETAINS %-11s %-6s count=%lu caller=%p %s %s+0x%lx\n",
	    op, window_tag(self), count, caller, image, symbol, offset);
	if (n > 0) {
		fwrite(line, 1, (size_t)n, stdout);
		fflush(stdout);
	}
}

static void (*orig_window_dealloc)(id, SEL);
static void (*orig_responder_dealloc)(id, SEL);
static void (*orig_owner_dealloc)(id, SEL);
static void (*orig_outline_dealloc)(id, SEL);
static id (*orig_retain)(id, SEL);
static void (*orig_release)(id, SEL);
static id (*orig_autorelease)(id, SEL);

static void on_window_dealloc(id self, SEL cmd)
{
	if (self == window_addr)
		window_deallocs++;
	else if (self == child_addr)
		child_deallocs++;
	else if (self == sheet_addr)
		sheet_deallocs++;
	forget_freed(self);
	remember_freed(self);
	orig_window_dealloc(self, cmd);
}

static void on_responder_dealloc(id self, SEL cmd)
{
	responder_deallocs++;
	forget_freed(self);
	remember_freed(self);
	orig_responder_dealloc(self, cmd);
}

static void on_owner_dealloc(id self, SEL cmd)
{
	owner_deallocs++;
	forget_freed(self);
	remember_freed(self);
	orig_owner_dealloc(self, cmd);
}

static void on_outline_dealloc(id self, SEL cmd)
{
	outline_deallocs++;
	orig_outline_dealloc(self, cmd);
}

static id on_retain(id self, SEL cmd)
{
	void *caller = __builtin_return_address(0);
	id result = orig_retain(self, cmd);
	trace_call("retain", self, (unsigned long)SEND(unsigned long)(self, S("retainCount")), caller);
	return result;
}

static void on_release(id self, SEL cmd)
{
	void *caller = __builtin_return_address(0);
	unsigned long count = (unsigned long)SEND(unsigned long)(self, S("retainCount"));
	trace_call("release", self, count, caller);
	orig_release(self, cmd);
}

static id on_autorelease(id self, SEL cmd)
{
	void *caller = __builtin_return_address(0);
	unsigned long count = (unsigned long)SEND(unsigned long)(self, S("retainCount"));
	trace_call("autorelease", self, count, caller);
	return orig_autorelease(self, cmd);
}

static signed char on_accepts_first_responder(id self, SEL cmd)
{
	(void)self; (void)cmd;
	return 1;
}

static signed char on_become_first_responder(id self, SEL cmd)
{
	first_responder_calls++;
	if (was_freed(self))
		bad_first_responder_calls++;
	return 1;
}

static void on_owner_event(id self, SEL cmd, id event)
{
	(void)cmd; (void)event;
	owner_events++;
	if (was_freed(self))
		bad_owner_calls++;
}

static void on_delegate_note(id self, SEL cmd, id note)
{
	(void)self; (void)cmd; (void)note;
	delegate_notes++;
}

static void on_sheet_did_end(id self, SEL cmd, id sheet, long code, void *ctx)
{
	(void)self; (void)cmd; (void)sheet; (void)code; (void)ctx;
	did_end_calls++;
}

static void on_enum_will_close(id self, SEL cmd, id note)
{
	(void)self; (void)cmd;
	enum_will_close_calls++;
	if (SEND(id)(note, S("object")) == enum_a_addr && enum_b_obj) {
		id other = enum_b_obj;
		enum_b_obj = 0;
		SEND(void, id)(other, S("orderOut:"), 0);
		SEND(void)(other, S("close"));
		SEND(void)(other, S("release"));
	}
}

static void on_app_did_hide(id self, SEL cmd, id note)
{
	(void)self; (void)cmd; (void)note;
	enum_did_hide_calls++;
	if (enum_c_obj) {
		id other = enum_c_obj;
		enum_c_obj = 0;
		SEND(void, id)(other, S("orderOut:"), 0);
		SEND(void)(other, S("close"));
		SEND(void)(other, S("release"));
	}
}

static void on_fire(id self, SEL cmd, id timer)
{
	(void)self; (void)cmd;
	SEND(void)(timer, S("invalidate"));
	if (sheet_obj)
		SEND(void, id, long)(app, S("endSheet:returnCode:"), sheet_obj, 0L);
	if (child_obj) {
		SEND(void, id)(child_obj, S("orderOut:"), 0);
		SEND(void)(child_obj, S("close"));
	}
	if (window_obj) {
		SEND(void, id)(window_obj, S("orderOut:"), 0);
		SEND(void)(window_obj, S("close"));
	}
	if (child_obj) {
		SEND(void)(child_obj, S("release"));
		child_obj = 0;
	}
	if (sheet_obj) {
		SEND(void)(sheet_obj, S("release"));
		sheet_obj = 0;
	}
	if (window_obj) {
		SEND(void)(window_obj, S("release"));
		window_obj = 0;
	}
}

static void turn(void)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), 0.05);
	id event = SEND(id, unsigned long, id, id, signed char)(app,
	    S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
	if (event)
		SEND(void, id)(app, S("sendEvent:"), event);
}

static void pump(int seconds)
{
	for (int i = 0; i < seconds * 20; i++)
		turn();
}

static id new_window(id cls, double x, unsigned long mask, id *remember)
{
	Rect frame = { x, 100, 220, 160 };
	id raw = SEND(id)(cls, S("alloc"));
	forget_freed(raw);
	if (remember)
		*remember = raw;
	id made = SEND(id, Rect, unsigned long, unsigned long, signed char)(raw,
	    S("initWithContentRect:styleMask:backing:defer:"), frame, mask, 2UL, 0);
	if (!made)
		die("no window");
	SEND(void, signed char)(made, S("setReleasedWhenClosed:"), 0);
	return made;
}

static void report_live(void)
{
	const char *names[] = { "window", "child", "sheet", "extra", "enum-a", "enum-b", "enum-c" };
	id addrs[] = { window_addr, child_addr, sheet_addr,
	    extra_addr, enum_a_addr, enum_b_addr, enum_c_addr };
	int counts[] = { window_deallocs, child_deallocs, sheet_deallocs, 0, 0, 0, 0 };
	for (int i = 0; i < 7; i++) {
		if (!counts[i] && addrs[i] && !was_freed(addrs[i])) {
			unsigned long rc = (unsigned long)SEND(unsigned long)(addrs[i], S("retainCount"));
			printf("WINDOW-FREED-REFERENCES live=%s retain-count=%lu addr=%p\n",
			    names[i], rc, (void *)addrs[i]);
		}
	}
	fflush(stdout);
}

int main(void)
{
	char detail[160];
	const char *retains_env = getenv("PROBE_RETAINS");
	const char *probe_env = getenv("PROBE_ENV");
	trace_retains = (retains_env && strcmp(retains_env, "1") == 0) ||
	    (probe_env && strstr(probe_env, "PROBE_RETAINS=1") != NULL);
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	void *appkit = dlopen(FW "AppKit.framework/Versions/C/AppKit", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation || !appkit)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	void *(*allocate_class)(id, const char *, size_t) = need(objc, "objc_allocateClassPair");
	signed char (*add_method)(id, SEL, void *, const char *) = need(objc, "class_addMethod");
	void (*register_class)(id) = need(objc, "objc_registerClassPair");
	void *(*method_impl)(id, SEL) = need(objc, "class_getMethodImplementation");
	void *(*pool_push)(void) = need(objc, "objc_autoreleasePoolPush");
	void (*pool_pop)(void *) = need(objc, "objc_autoreleasePoolPop");
	runtime_object_getClass = need(objc, "object_getClass");
	runtime_class_getInstanceVariable = need(objc, "class_getInstanceVariable");
	runtime_ivar_getOffset = need(objc, "ivar_getOffset");
	void *pool = pool_push();

	make_input_devices();
	app = SEND(id)(C("NSApplication"), S("sharedApplication"));
	run_mode = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), "kCFRunLoopDefaultMode");
	app = SEND(id)(app, S("retain"));
	run_mode = SEND(id)(run_mode, S("retain"));

	id window_class = allocate_class(C("NSWindow"), "FreedReferencesWindow", 0);
	id responder_class = allocate_class(C("NSView"), "FreedReferencesResponder", 0);
	id owner_class = allocate_class(C("NSObject"), "FreedReferencesOwner", 0);
	id sheet_delegate_class = allocate_class(C("NSObject"), "FreedReferencesSheetDelegate", 0);
	id trigger_class = allocate_class(C("NSObject"), "FreedReferencesTrigger", 0);
	id enum_delegate_class = allocate_class(C("NSObject"), "FreedReferencesEnumDelegate", 0);
	id hide_delegate_class = allocate_class(C("NSObject"), "FreedReferencesHideDelegate", 0);
	id delegate_class = allocate_class(C("NSObject"), "FreedReferencesDelegate", 0);
	id outline_class = allocate_class(C("NSOutlineView"), "FreedReferencesOutlineView", 0);
	orig_window_dealloc = (void (*)(id, SEL))method_impl(C("NSWindow"), S("dealloc"));
	orig_responder_dealloc = (void (*)(id, SEL))method_impl(C("NSView"), S("dealloc"));
	orig_owner_dealloc = (void (*)(id, SEL))method_impl(C("NSObject"), S("dealloc"));
	orig_outline_dealloc = (void (*)(id, SEL))method_impl(C("NSOutlineView"), S("dealloc"));
	orig_retain = (id (*)(id, SEL))method_impl(C("NSWindow"), S("retain"));
	orig_release = (void (*)(id, SEL))method_impl(C("NSWindow"), S("release"));
	orig_autorelease = (id (*)(id, SEL))method_impl(C("NSWindow"), S("autorelease"));
	if (!window_class || !responder_class || !owner_class ||
	    !sheet_delegate_class || !trigger_class ||
	    !enum_delegate_class || !hide_delegate_class || !delegate_class || !outline_class ||
	    !orig_window_dealloc || !orig_responder_dealloc || !orig_owner_dealloc ||
	    !orig_outline_dealloc ||
	    (trace_retains && (!orig_retain || !orig_release || !orig_autorelease)))
		die("no runtime classes");

	add_method(window_class, S("dealloc"), (void *)on_window_dealloc, "v16@0:8");
	if (trace_retains) {
		add_method(window_class, S("retain"), (void *)on_retain, "@16@0:8");
		add_method(window_class, S("release"), (void *)on_release, "v16@0:8");
		add_method(window_class, S("autorelease"), (void *)on_autorelease, "@16@0:8");
	}
	add_method(responder_class, S("dealloc"), (void *)on_responder_dealloc, "v16@0:8");
	add_method(responder_class, S("acceptsFirstResponder"), (void *)on_accepts_first_responder, "c16@0:8");
	add_method(responder_class, S("becomeFirstResponder"), (void *)on_become_first_responder, "c16@0:8");
	add_method(owner_class, S("dealloc"), (void *)on_owner_dealloc, "v16@0:8");
	add_method(owner_class, S("mouseEntered:"), (void *)on_owner_event, "v24@0:8@16");
	add_method(owner_class, S("mouseExited:"), (void *)on_owner_event, "v24@0:8@16");
	add_method(owner_class, S("mouseMoved:"), (void *)on_owner_event, "v24@0:8@16");
	add_method(sheet_delegate_class, S("sheetDidEnd:returnCode:contextInfo:"),
	    (void *)on_sheet_did_end, "v@:@l^v");
	add_method(trigger_class, S("fire:"), (void *)on_fire, "v24@0:8@16");
	add_method(delegate_class, S("outlineViewSelectionDidChange:"), (void *)on_delegate_note, "v24@0:8@16");
	add_method(outline_class, S("dealloc"), (void *)on_outline_dealloc, "v16@0:8");
	add_method(enum_delegate_class, S("windowWillClose:"),
	    (void *)on_enum_will_close, "v24@0:8@16");
	add_method(hide_delegate_class, S("applicationDidHide:"),
	    (void *)on_app_did_hide, "v24@0:8@16");
	register_class(window_class);
	register_class(responder_class);
	register_class(owner_class);
	register_class(sheet_delegate_class);
	register_class(trigger_class);
	register_class(delegate_class);
	register_class(outline_class);
	register_class(enum_delegate_class);
	register_class(hide_delegate_class);

	window_obj = new_window((id)window_class, 100, 15UL, &window_addr);
	child_obj = new_window((id)window_class, 400, 15UL, &child_addr);
	sheet_obj = new_window((id)window_class, 140, 1UL, &sheet_addr);
	owner_obj = SEND(id)(SEND(id)(C("FreedReferencesOwner"), S("alloc")), S("init"));
	sheet_delegate = SEND(id)(SEND(id)(C("FreedReferencesSheetDelegate"), S("alloc")), S("init"));
	trigger_obj = SEND(id)(SEND(id)(C("FreedReferencesTrigger"), S("alloc")), S("init"));

	Rect view_frame = { 0, 0, 200, 140 };
	id view = SEND(id, Rect)(SEND(id)(C("FreedReferencesResponder"), S("alloc")),
	    S("initWithFrame:"), view_frame);
	if (!view || !owner_obj || !sheet_delegate || !trigger_obj)
		die("no view or helper");
	SEND(void, id)(window_obj, S("setContentView:"), view);
	SEND(void)(view, S("release"));
	first_responder_ok = SEND(signed char, id)(window_obj, S("makeFirstResponder:"), view) &&
	    SEND(id)(window_obj, S("firstResponder")) == view;

	Rect area_rect = { 0, 0, 180, 120 };
	unsigned long area_options = (1UL << 0) | (1UL << 1) | (1UL << 7);
	id area = SEND(id, Rect, unsigned long, id, id)(SEND(id)(C("NSTrackingArea"), S("alloc")),
	    S("initWithRect:options:owner:userInfo:"), area_rect, area_options, owner_obj, 0);
	if (area) {
		SEND(void, id)(view, S("addTrackingArea:"), area);
		SEND(void)(area, S("release"));
		SEND(void)(owner_obj, S("release"));
		owner_obj = 0;
		tracking_added = 1;
	}

	SEND(void, id)(window_obj, S("makeKeyAndOrderFront:"), 0);
	SEND(void)(window_obj, S("makeMainWindow"));
	pump(1);
	SEND(void, id, long)(window_obj, S("addChildWindow:ordered:"), child_obj, 1);
	child_attached = SEND(id)(child_obj, S("parentWindow")) == window_obj;
	SEND(void, id, id, id, SEL, void *)(app,
	    S("beginSheet:modalForWindow:modalDelegate:didEndSelector:contextInfo:"),
	    sheet_obj, window_obj, sheet_delegate,
	    S("sheetDidEnd:returnCode:contextInfo:"), 0);
	sheet_begun = SEND(signed char)(sheet_obj, S("isVisible"));
	key_before = SEND(id)(app, S("keyWindow"));
	main_before = SEND(id)(app, S("mainWindow"));

	snprintf(detail, sizeof detail, "responder=%d area=%d sheet=%d child=%d key=%d main=%d",
	    first_responder_ok, tracking_added, sheet_begun, child_attached,
	    key_before != 0, main_before != 0);
	res("attachments-before-close",
	    first_responder_ok && tracking_added && sheet_begun && child_attached &&
	    key_before != 0 && main_before != 0, detail);

	SEND(id, double, id, SEL, id, signed char)(C("NSTimer"),
	    S("scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:"),
	    0.25, trigger_obj, S("fire:"), 0, 0);
	pump(PUMP_SECS);

	pool_pop(pool);
	pool = pool_push();

	report_live();

	id key_after = SEND(id)(app, S("keyWindow"));
	id main_after = SEND(id)(app, S("mainWindow"));
	id key_responder = key_after ? SEND(id)(key_after, S("firstResponder")) : 0;
	int clean = !was_freed(key_after) && !was_freed(main_after) &&
	    key_after != key_before && main_after != main_before && !was_freed(key_responder);
	snprintf(detail, sizeof detail, "key=%p main=%p main-before=%p freed=%d",
	    (void *)key_after, (void *)main_after, (void *)main_before, freed_n);
	res("key-main-clean", clean, detail);

	snprintf(detail, sizeof detail,
	    "window=%d child=%d sheet=%d responders=%d owners=%d sheet-end=%d",
	    window_deallocs, child_deallocs, sheet_deallocs,
	    responder_deallocs, owner_deallocs, did_end_calls);
	res("attachments-freed-once",
	    window_deallocs == 1 && child_deallocs == 1 && sheet_deallocs == 1 &&
	    was_freed(key_before) && was_freed(main_before) &&
	    responder_deallocs == 1 && owner_deallocs == 1 && did_end_calls == 1, detail);

	snprintf(detail, sizeof detail, "owner-events=%d responder-calls=%d bad-owner=%d bad-responder=%d",
	    owner_events, first_responder_calls, bad_owner_calls, bad_first_responder_calls);
	res("no-freed-calls", bad_owner_calls == 0 && bad_first_responder_calls == 0, detail);

	id extra = new_window((id)window_class, 700, 15UL, &extra_addr);
	SEND(void)(extra, S("release"));
	int extra_freed = was_freed(extra_addr);
	int extra_listed = window_list_contains(extra_addr);
	snprintf(detail, sizeof detail, "dealloc=%d listed=%d", extra_freed, extra_listed);
	res("unlisted-after-release", extra_freed && !extra_listed, detail);

	void *epool = pool_push();
	id enum_delegate = SEND(id)(SEND(id)(C("FreedReferencesEnumDelegate"), S("alloc")), S("init"));
	id hide_delegate = SEND(id)(SEND(id)(C("FreedReferencesHideDelegate"), S("alloc")), S("init"));
	id enum_a = new_window((id)window_class, 800, 15UL, &enum_a_addr);
	enum_b_obj = new_window((id)window_class, 900, 15UL, &enum_b_addr);
	enum_c_obj = new_window((id)window_class, 1000, 15UL, &enum_c_addr);
	if (!enum_delegate || !hide_delegate || !enum_a || !enum_b_obj || !enum_c_obj)
		die("no enumeration helpers");
	SEND(void, id)(enum_a, S("setDelegate:"), enum_delegate);

	id windows = SEND(id)(app, S("windows"));
	unsigned long window_count = (unsigned long)SEND(unsigned long)(windows, S("count"));
	for (unsigned long i = 0; i < window_count; i++) {
		id check = SEND(id, unsigned long)(windows, S("objectAtIndex:"), i);
		if (check == enum_a)
			SEND(void)(check, S("close"));
	}
	SEND(void)(enum_a, S("release"));

	id nc = SEND(id)(C("NSNotificationCenter"), S("defaultCenter"));
	id did_hide_name = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"),
	    "NSApplicationDidHideNotification");
	SEND(void, id, SEL, id, id)(nc, S("addObserver:selector:name:object:"),
	    hide_delegate, S("applicationDidHide:"), did_hide_name, app);
	SEND(void, id)(app, S("hide:"), 0);
	SEND(void, id)(app, S("unhide:"), 0);
	pool_pop(epool);

	id key_enum = SEND(id)(app, S("keyWindow"));
	id main_enum = SEND(id)(app, S("mainWindow"));
	int enum_clean = was_freed(enum_a_addr) && was_freed(enum_b_addr) &&
	    was_freed(enum_c_addr) && !window_list_contains(enum_a_addr) &&
	    !window_list_contains(enum_b_addr) && !window_list_contains(enum_c_addr) &&
	    !was_freed(key_enum) && !was_freed(main_enum);
	snprintf(detail, sizeof detail,
	    "will-close=%d did-hide=%d freed=%d/%d/%d listed=%d/%d/%d key=%p main=%p",
	    enum_will_close_calls, enum_did_hide_calls,
	    was_freed(enum_a_addr), was_freed(enum_b_addr), was_freed(enum_c_addr),
	    window_list_contains(enum_a_addr), window_list_contains(enum_b_addr),
	    window_list_contains(enum_c_addr), (void *)key_enum, (void *)main_enum);
	res("close-from-enumeration", enum_clean, detail);

	/* wayland-targets-forgotten: the surface-destroy -> waylandForgetWindow forget path
	 * (WaylandWindow.m:457-461, WaylandDisplay.m:929-945, WaylandInput.m:713-722) already clears
	 * the target; this case guards that path. We set the input/focus targets on the window, close
	 * and release it, and check that _currentPointerTarget, _lastMotionTarget, _trackedWindow,
	 * _repeatTarget and _keyboardFocusSurface are cleared. Key/main window handling is not
	 * duplicated here. */
	id wayland_obj = new_window((id)window_class, 1100, 15UL, &wayland_addr);
	SEND(void, id)(wayland_obj, S("makeKeyAndOrderFront:"), 0);
	void **pw_slot = slot_in(C("NSWindow"), wayland_obj, "_platformWindow");
	for (int i = 0; i < 20 && (!pw_slot || !*pw_slot); i++)
		turn();
	id wl_display = SEND(id)(C("NSDisplay"), S("currentDisplay"));
	id pw = pw_slot ? *pw_slot : 0;
	void **surface_slot = slot_in(C("WaylandWindow"), pw, "_surface");
	void *surface = surface_slot ? *surface_slot : 0;
	void **input_slot = slot_in(C("WaylandDisplay"), wl_display, "_input");
	id wl_input = input_slot ? *input_slot : 0;
	void **ptr_slot = slot_in(C("WaylandInput"), wl_input, "_currentPointerTarget");
	void **repeat_slot = slot_in(C("WaylandInput"), wl_input, "_repeatTarget");
	void **last_slot = slot_in(C("WaylandInput"), wl_input, "_lastMotionTarget");
	void **tracked_slot = slot_in(C("WaylandInput"), wl_input, "_trackedWindow");
	void **focus_slot = slot_in(C("WaylandDisplay"), wl_display, "_keyboardFocusSurface");
	int wl_primed = pw && wl_input && surface && ptr_slot && repeat_slot &&
	    last_slot && tracked_slot && focus_slot;
	if (wl_primed) {
		*ptr_slot = pw;
		*last_slot = pw;
		*tracked_slot = pw;
		*repeat_slot = pw;
		*focus_slot = surface;
	}
	SEND(void)(wayland_obj, S("close"));
	SEND(void)(wayland_obj, S("release"));
	wayland_obj = 0;
	for (int i = 0; i < 40 && !was_freed(wayland_addr); i++)
		turn();
	int wl_clean = wl_primed &&
	    ptr_slot && *ptr_slot == 0 && repeat_slot && *repeat_slot == 0 &&
	    focus_slot && *focus_slot == 0 &&
	    last_slot && *last_slot == 0 && tracked_slot && *tracked_slot == 0 &&
	    was_freed(wayland_addr);
	snprintf(detail, sizeof detail,
	    "primed=%d ptr=%d repeat=%d focus=%d last=%d tracked=%d freed=%d",
	    wl_primed, ptr_slot && *ptr_slot == 0, repeat_slot && *repeat_slot == 0,
	    focus_slot && *focus_slot == 0, last_slot && *last_slot == 0,
	    tracked_slot && *tracked_slot == 0, was_freed(wayland_addr));
	res("wayland-targets-forgotten", wl_clean, detail);

	/* delegate-observer-dangling: an ordinary NSObject delegate with no release/dealloc hook and
	 * without allowsWeakReference is really deallocated; the NSOutlineView site is released before
	 * the post, and its dealloc must remove the observer registration from the center. On the
	 * unfixed tree the observer record stays (a raw, dangling pointer); on the fixed tree it is
	 * gone. The post happens after both the delegate and the site are dead. */
	id outline_addr = SEND(id, Rect)(SEND(id)(C("FreedReferencesOutlineView"), S("alloc")),
	    S("initWithFrame:"), (Rect){ 0, 0, 200, 120 });
	id outline = outline_addr;
	id delegate_obj = SEND(id)(SEND(id)(delegate_class, S("alloc")), S("init"));
	nc = SEND(id)(C("NSNotificationCenter"), S("defaultCenter"));
	int records_before = observer_records_for(nc, outline_addr);
	SEND(void, id)(outline, S("setDelegate:"), delegate_obj);
	int records_registered = observer_records_for(nc, outline_addr);
	SEND(void)(delegate_obj, S("release"));
	delegate_obj = 0;
	int delegate_dead = observer_delegate_dead(nc, outline_addr);
	SEND(void)(outline, S("release"));
	outline = 0;
	int records_after_site = observer_records_for(nc, outline_addr);
	id note_name = SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"),
	    "NSOutlineViewSelectionDidChangeNotification");
	SEND(void, id, id)(nc, S("postNotificationName:object:"), note_name, 0);
	int records_after_post = observer_records_for(nc, outline_addr);
	int del_clean = records_before == 0 && records_registered == 1 &&
	    delegate_dead && outline_deallocs == 1 &&
	    records_after_site == 0 && delegate_notes == 0 && records_after_post == 0;
	snprintf(detail, sizeof detail,
	    "site=NSOutlineView registered=%d dead=%d site-dealloc=%d left=%d notes=%d post=%d",
	    records_registered, delegate_dead, outline_deallocs,
	    records_after_site, delegate_notes, records_after_post);
	res("delegate-observer-dangling", del_clean, detail);

	report_live();

	SEND(void, id)(nc, S("removeObserver:"), hide_delegate);
	SEND(void)(hide_delegate, S("release"));
	SEND(void)(enum_delegate, S("release"));
	SEND(void)(trigger_obj, S("release"));
	SEND(void)(sheet_delegate, S("release"));
	pool_pop(pool);
	if (failed)
		printf("PROBE-FAIL window-freed-references-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK window-freed-references-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
