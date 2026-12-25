/* IOKitExtras behaviour: the SystemConfiguration dynamic store and IOPowerSources entry points
 * that Chrome binds from THIS image (the Chrome framework imports _SCDynamicStoreCreate,
 * _SCDynamicStoreSetNotificationKeys, _SCDynamicStoreCreateRunLoopSource, _SCDynamicStoreCopyValue,
 * _SCError and the _IOPS* functions with lib ordinal IOKitExtras, not SystemConfigurationExtras or
 * suppl). The store has one implementation, in SystemConfigurationExtras.dylib, and the functions
 * here forward to it. Without powerd the machine has no battery (empty snapshot, empty list, empty
 * description) and its notification source never fires.
 * CoreFoundation and the store are reached by name at run time (see iokit-power.c). */
typedef void *CFTypeRef;
extern void *dlopen(const char *path, int mode);
extern void *dlsym(void *handle, const char *name);
#define RTLD_DEFAULT ((void *)-2)

/* START_SC_FORWARD */
static void *store_entry(const char *name)
{
    static void *image;
    if (!image)
        image = dlopen("/usr/lib/SystemConfigurationExtras.dylib", 2 /* RTLD_NOW */);
    return image ? dlsym(image, name) : 0;
}

CFTypeRef SCDynamicStoreCreate(CFTypeRef alloc, CFTypeRef name, void *callout, void *context)
{
    CFTypeRef (*f)(CFTypeRef, CFTypeRef, void *, void *) = store_entry("SCDynamicStoreCreate");
    return f ? f(alloc, name, callout, context) : 0;
}

unsigned char SCDynamicStoreSetNotificationKeys(CFTypeRef store, CFTypeRef keys, CFTypeRef patterns)
{
    unsigned char (*f)(CFTypeRef, CFTypeRef, CFTypeRef) = store_entry("SCDynamicStoreSetNotificationKeys");
    return f ? f(store, keys, patterns) : 0;
}

CFTypeRef SCDynamicStoreCreateRunLoopSource(CFTypeRef alloc, CFTypeRef store, long order)
{
    CFTypeRef (*f)(CFTypeRef, CFTypeRef, long) = store_entry("SCDynamicStoreCreateRunLoopSource");
    return f ? f(alloc, store, order) : 0;
}

CFTypeRef SCDynamicStoreCopyValue(CFTypeRef store, CFTypeRef key)
{
    CFTypeRef (*f)(CFTypeRef, CFTypeRef) = store_entry("SCDynamicStoreCopyValue");
    return f ? f(store, key) : 0;
}

int SCError(void)
{
    int (*f)(void) = store_entry("SCError");
    return f ? f() : 1001; /* kSCStatusFailed */
}
/* END_SC_FORWARD */

static CFTypeRef empty_dict(void)
{
    CFTypeRef (*create)(CFTypeRef, const void **, const void **, long, const void *, const void *) =
        dlsym(RTLD_DEFAULT, "CFDictionaryCreate");
    const void *kcb = dlsym(RTLD_DEFAULT, "kCFTypeDictionaryKeyCallBacks");
    const void *vcb = dlsym(RTLD_DEFAULT, "kCFTypeDictionaryValueCallBacks");
    return create ? create(0, 0, 0, 0, kcb, vcb) : 0;
}

static CFTypeRef inert_source(long order)
{
    long ctx[16] = {0}; /* CFRunLoopSourceContext, version 0, no callbacks */
    CFTypeRef (*create)(CFTypeRef, long, void *) = dlsym(RTLD_DEFAULT, "CFRunLoopSourceCreate");
    return create ? create(0, order, ctx) : 0;
}

CFTypeRef IOPSCopyPowerSourcesInfo(void) { return empty_dict(); }

CFTypeRef IOPSCopyPowerSourcesList(CFTypeRef blob)
{
    CFTypeRef (*create)(CFTypeRef, const void **, long, const void *) = dlsym(RTLD_DEFAULT, "CFArrayCreate");
    const void *cb = dlsym(RTLD_DEFAULT, "kCFTypeArrayCallBacks");
    (void)blob;
    return create ? create(0, 0, 0, cb) : 0;
}

/* Get rule: no source is ever listed, so any ps is unknown; an unretained empty description is returned. */
CFTypeRef IOPSGetPowerSourceDescription(CFTypeRef blob, CFTypeRef ps)
{
    static CFTypeRef empty;
    (void)blob; (void)ps;
    if (!empty)
        empty = empty_dict();
    return empty;
}

CFTypeRef IOPSNotificationCreateRunLoopSource(void (*callback)(void *), void *context)
{
    (void)callback; (void)context;
    return inert_source(0);
}
