/* darling-extras behaviour: class level key value coding of CATransaction.
 * Chromium calls +[CATransaction setValue:forKey:] (kCATransactionDisableActions) and reads it back. A QuartzCore whose
 * CATransaction has only +begin, +commit and +setDisableActions: lets the call fall through to NSObject's KVC, which raises
 * NSUnknownKeyException (through +setValue:forUndefinedKey:). The real framework has these methods; only the commit
 * handler below is then added.
 *
 * Added to the CATransaction metaclass once QuartzCore is mapped (add-image retry as in AppKitExtras screen.c):
 *   +setValue:forKey:, +valueForKey:, +disableActions, +animationDuration (0.25 when unset), +setAnimationDuration:
 * and, where +disableActions was missing, +setDisableActions: replaced, so that the flag is kept. One process wide dictionary, no transaction stack:
 * begin/commit do not scope the values. A nil value removes the key. */
#include "../objc-proto.h"
extern Class object_getClass(id obj);
extern unsigned char class_addMethod(Class cls, SEL name, IMP imp, const char *types);
extern IMP class_replaceMethod(Class cls, SEL name, IMP imp, const char *types);
extern unsigned char class_respondsToSelector(Class cls, SEL sel);
extern void *dlsym(void *handle, const char *symbol);
extern void *realloc(void *ptr, unsigned long size);
extern void free(void *ptr);
extern void abort(void);
struct mach_header;
extern void _dyld_register_func_for_add_image(void (*func)(const struct mach_header *, long));

#define RTLD_DEFAULT ((void *)-2)

static volatile int lock;
static id store;

static void lock_take(void) { while (__sync_lock_test_and_set(&lock, 1)) { } }
static void lock_drop(void) { __sync_lock_release(&lock); }

static id key_disable(void)
{
    id *p = (id *)dlsym(RTLD_DEFAULT, "kCATransactionDisableActions");
    if (p && *p)
        return *p;
    return MSG(id, id, SEL, const char *)(objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), "disableActions");
}
static id key_duration(void)
{
    id *p = (id *)dlsym(RTLD_DEFAULT, "kCATransactionAnimationDuration");
    if (p && *p)
        return *p;
    return MSG(id, id, SEL, const char *)(objc_getClass("NSString"), sel_registerName("stringWithUTF8String:"), "animationDuration");
}

static void set_value(id self, SEL cmd, id value, id key)
{
    (void)self; (void)cmd;
    if (!key)
        return;
    lock_take();
    if (!store)
        store = MSG(id, id, SEL)(MSG(id, id, SEL)(objc_getClass("NSMutableDictionary"), sel_registerName("alloc")), sel_registerName("init"));
    if (value)
        MSG(void, id, SEL, id, id)(store, sel_registerName("setObject:forKey:"), value, key);
    else
        MSG(void, id, SEL, id)(store, sel_registerName("removeObjectForKey:"), key);
    lock_drop();
}
static id get_value(id self, SEL cmd, id key)
{
    id v = 0;
    (void)self; (void)cmd;
    if (!key)
        return 0;
    lock_take();
    if (store)
        v = MSG(id, id, SEL, id)(store, sel_registerName("objectForKey:"), key);
    lock_drop();
    return v;
}
static signed char get_disable(id self, SEL cmd)
{
    id v = get_value(self, cmd, key_disable());
    return v ? (signed char)MSG(signed char, id, SEL)(v, sel_registerName("boolValue")) : 0;
}
static void put_disable(id self, SEL cmd, signed char flag)
{
    id n = MSG(id, id, SEL, signed char)(objc_getClass("NSNumber"), sel_registerName("numberWithBool:"), flag);
    set_value(self, cmd, n, key_disable());
}
static double get_duration(id self, SEL cmd)
{
    id v = get_value(self, cmd, key_duration());
    return v ? MSG(double, id, SEL)(v, sel_registerName("doubleValue")) : 0.25;
}
static void put_duration(id self, SEL cmd, double d)
{
    id n = MSG(id, id, SEL, double)(objc_getClass("NSNumber"), sel_registerName("numberWithDouble:"), d);
    set_value(self, cmd, n, key_duration());
}

/* START_CATRANSACTION_COMMIT_HANDLERS
 * Contract: +[CATransaction addCommitHandler:forPhase:] keeps the block (copied) for its phase, and +commit runs the kept
 * handlers once the outermost transaction of the thread commits, phase ascending, in the order of registration within a
 * phase. +begin/+commit are wrapped because QuartzCore's nesting level is private to it.
 * A transaction belongs to a thread, so the pending list and the nesting level are per thread.
 * The list grows as needed: a handler is never dropped, whoever registered it waits for the call.
 * Running takes the whole list away first: a handler may register another one or commit a transaction of its own, and
 * that must go to a new list, not into the one being walked.
 * This file is built without -fblocks, so a block is called through the layout below. The word after invoke is the
 * descriptor, which is data: calling it faults. */
struct block_literal { void *isa; int flags, reserved; void (*invoke)(void *); };
struct commit_handler { long phase; id block; };
static __thread struct commit_handler *handlers;
static __thread int nhandlers, handlers_cap;
static __thread long nesting;
static IMP orig_begin, orig_commit;

static void add_commit_handler(id self, SEL cmd, id block, long phase)
{
    int i;
    (void)self; (void)cmd;
    if (!block)
        return;
    if (nhandlers == handlers_cap) {
        struct commit_handler *grown = realloc(handlers, (handlers_cap + 8) * sizeof(*handlers));
        if (!grown)
            abort();
        handlers = grown;
        handlers_cap += 8;
    }
    /* kept sorted by phase */
    for (i = nhandlers; i > 0 && handlers[i - 1].phase > phase; i--)
        handlers[i] = handlers[i - 1];
    handlers[i].phase = phase;
    handlers[i].block = MSG(id, id, SEL)(block, sel_registerName("copy"));
    nhandlers++;
}
static void run_handlers(void)
{
    struct commit_handler *run = handlers;
    int n = nhandlers, i;
    handlers = 0;
    nhandlers = handlers_cap = 0;
    for (i = 0; i < n; i++) {
        ((struct block_literal *)run[i].block)->invoke(run[i].block);
        MSG(id, id, SEL)(run[i].block, sel_registerName("release"));
    }
    free(run);
}
static void cat_begin(id self, SEL cmd)
{
    nesting++;
    ((void (*)(id, SEL))orig_begin)(self, cmd);
}
static void cat_commit(id self, SEL cmd)
{
    ((void (*)(id, SEL))orig_commit)(self, cmd);
    if (--nesting <= 0) {
        nesting = 0;
        run_handlers();
    }
}
/* END_CATRANSACTION_COMMIT_HANDLERS */

static int done;

static void try_add(void)
{
    Class c, meta;
    if (done)
        return;
    c = objc_getClass("CATransaction");
    if (!c)
        return;
    meta = object_getClass((id)c);
    class_addMethod(meta, sel_registerName("setValue:forKey:"), (IMP)set_value, "v32@0:8@16@24");
    class_addMethod(meta, sel_registerName("valueForKey:"), (IMP)get_value, "@24@0:8@16");
    /* START_CATRANSACTION_DISABLE_PAIR
     * The flag is replaced only together with its reader: a QuartzCore that has +disableActions of its own keeps the
     * flag per transaction, and a setter that writes to the store above would never be read back by it. */
    if (class_addMethod(meta, sel_registerName("disableActions"), (IMP)get_disable, "c16@0:8"))
        class_replaceMethod(meta, sel_registerName("setDisableActions:"), (IMP)put_disable, "v20@0:8c16");
    /* END_CATRANSACTION_DISABLE_PAIR */
    class_addMethod(meta, sel_registerName("animationDuration"), (IMP)get_duration, "d16@0:8");
    class_addMethod(meta, sel_registerName("setAnimationDuration:"), (IMP)put_duration, "v24@0:8d16");
    /* START_CATRANSACTION_COMMIT_HANDLER_WIRING */
    class_addMethod(meta, sel_registerName("addCommitHandler:forPhase:"), (IMP)add_commit_handler, "v32@0:8@16q24");
    if (class_respondsToSelector(meta, sel_registerName("begin")) && class_respondsToSelector(meta, sel_registerName("commit"))) {
        orig_begin = class_replaceMethod(meta, sel_registerName("begin"), (IMP)cat_begin, "v16@0:8");
        orig_commit = class_replaceMethod(meta, sel_registerName("commit"), (IMP)cat_commit, "v16@0:8");
    }
    /* END_CATRANSACTION_COMMIT_HANDLER_WIRING */
    done = 1;
}

static void on_image(const struct mach_header *mh, long slide) { (void)mh; (void)slide; try_add(); }

__attribute__((constructor)) static void darling_extras_catransaction(void)
{
    try_add();
    if (!done)
        _dyld_register_func_for_add_image(on_image);
}
