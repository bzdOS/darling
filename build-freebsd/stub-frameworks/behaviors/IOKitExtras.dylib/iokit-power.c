/* IOKitExtras behaviour: system power notifications on a machine without IOKit.
 *
 * Chromium's power monitor calls IORegisterForSystemPower and then adds
 * IONotificationPortGetRunLoopSource(port) to the run loop without a NULL test. The
 * plain stubs returned 0 for both, so CFRunLoopAddSource(rl, NULL, mode) faulted
 * (a read at address 8). Here the registration succeeds, the port is a dummy token,
 * and the run loop source is a real, never signalled CFRunLoopSource. */
typedef void *CFTypeRef;
extern void *dlsym(void *handle, const char *name);
/* CoreFoundation is reached by name at run time: a link time bind to it is attributed
 * by the linker to IOKit, which re-exports it only on paper (dyld: "Expected in IOKit"). */
#define RTLD_DEFAULT ((void *)-2)

static int dummy_port_token;
static CFTypeRef power_source;

void *IONotificationPortCreate(unsigned master)
{
    (void)master;
    return &dummy_port_token;
}

void IONotificationPortDestroy(void *port) { (void)port; }

CFTypeRef IONotificationPortGetRunLoopSource(void *port)
{
    (void)port;
    if (!power_source) {
        long ctx[16] = {0}; /* CFRunLoopSourceContext, version 0, no callbacks */
        CFTypeRef (*create)(CFTypeRef, long, void *) = dlsym(RTLD_DEFAULT, "CFRunLoopSourceCreate");
        power_source = create ? create(0, 0, ctx) : 0;
    }
    return power_source;
}

unsigned IORegisterForSystemPower(void *refcon, void **notifyPortRef, void *callback,
                                  unsigned *notifier)
{
    (void)refcon; (void)callback;
    if (notifyPortRef)
        *notifyPortRef = &dummy_port_token;
    if (notifier)
        *notifier = 1;
    return 1; /* a non-null io_connect_t */
}

int IODeregisterForSystemPower(unsigned *notifier)
{
    if (notifier)
        *notifier = 0;
    return 0;
}

int IOAllowPowerChange(unsigned kernelPort, long notificationID)
{
    (void)kernelPort; (void)notificationID;
    return 0;
}

/* IOPMCopyCPUPowerStatus(CFDictionaryRef *status): Chromium's power monitor tests only the
 * return value and then reads the dictionary without a NULL test. The plain stub returned
 * success and left *status NULL (CFDictionaryGetValue(NULL, key) faulted). A machine with
 * no power management answers kIOReturnNotFound-class errors and leaves *status alone,
 * which the caller handles. */
int IOPMCopyCPUPowerStatus(void **status)
{
    if (status)
        *status = 0;
    return (int)0xe00002c7; /* kIOReturnUnsupported */
}

/* START_IOPM_ASSERTIONS */
/* Contract: while video or a call plays Chromium holds an IOPMAssertion so the display is kept
 * awake; CreateWithName hands out a nonzero, distinct id and Release frees it. Only the display
 * assertion types at a nonzero level keep the screen awake; system/idle-sleep types are tracked
 * but do not. The 0<->1 edge of the display-hold count goes to AppKit through
 * _NSDisplaySleepPreventionChanged, resolved at run time; without AppKit the count is still kept.
 * A NULL type or id output pointer, a foreign/already-released id and a repeated Release return
 * kIOReturnBadArgument.
 *
 * The behaviour pass is built without SDK include paths, so the Darwin pthread ABI is declared
 * here with its real 64-byte layout and initializer signature instead of taking the host
 * <pthread.h>, whose mutex is an 8-byte zero-initialized object. Same pattern as null-audio.h. */
typedef struct { long sig; char opaque[56]; } iopm_mutex_t;
#define IOPM_MUTEX_INITIALIZER { 0x32AAABA7, { 0 } }
extern int pthread_mutex_lock(iopm_mutex_t *);
extern int pthread_mutex_unlock(iopm_mutex_t *);
extern int strcmp(const char *, const char *);

typedef unsigned IOPMAssertionID;
typedef unsigned IOPMAssertionLevel;
typedef int IOReturn;

#define IOPM_LEVEL_OFF 0u
#define IOPM_K_SUCCESS 0
#define IOPM_K_BADARG 0xe00002c2 /* kIOReturnBadArgument */

struct iopm_entry {
    IOPMAssertionID id;
    int display_hold; /* this entry currently contributes to the display-hold count */
};

#define IOPM_MAX_ENTRIES 64
static struct iopm_entry iopm_table[IOPM_MAX_ENTRIES];
static IOPMAssertionID iopm_next_id = 1;
static int iopm_display_count;
static iopm_mutex_t iopm_lock = IOPM_MUTEX_INITIALIZER;
/* Orders the AppKit notifications: under this lock the current count is re-read and compared
 * with the last sent state, so a release and a create racing outside the table lock cannot
 * deliver a stale 0 after a newer 1. */
static iopm_mutex_t iopm_notify_lock = IOPM_MUTEX_INITIALIZER;
static int iopm_last_reported = 0;

static int iopm_is_display_type(CFTypeRef type)
{
    const char *(*cstr)(CFTypeRef, unsigned) = (void *)dlsym(RTLD_DEFAULT, "CFStringGetCStringPtr");
    const char *p = cstr ? cstr(type, 0x08000100u /* kCFStringEncodingUTF8 */) : 0;
    char buf[128];
    unsigned char (*get)(CFTypeRef, char *, long, unsigned);

    buf[0] = 0;
    if (!p) {
        get = (void *)dlsym(RTLD_DEFAULT, "CFStringGetCString");
        if (get && get(type, buf, (long)sizeof buf, 0x08000100u))
            p = buf;
    }
    if (!p)
        return 0;
    return strcmp(p, "PreventUserIdleDisplaySleep") == 0 ||
           strcmp(p, "NoDisplaySleepAssertion") == 0;
}

static void iopm_notify_appkit(int holding)
{
    void (*changed)(int) = (void *)dlsym(RTLD_DEFAULT, "_NSDisplaySleepPreventionChanged");
    if (changed)
        changed(holding);
}

/* Called after the table lock is released. The notify lock serializes read-compare-call so the
 * reported state follows the latest committed count and notifications never go backwards. */
static void iopm_sync_notify(void)
{
    int cur, holding;

    pthread_mutex_lock(&iopm_notify_lock);
    pthread_mutex_lock(&iopm_lock);
    cur = iopm_display_count;
    pthread_mutex_unlock(&iopm_lock);

    holding = cur > 0 ? 1 : 0;
    if (holding != iopm_last_reported) {
        iopm_last_reported = holding;
        iopm_notify_appkit(holding);
    }
    pthread_mutex_unlock(&iopm_notify_lock);
}

IOReturn IOPMAssertionCreateWithName(CFTypeRef type, IOPMAssertionLevel level, CFTypeRef name,
                                    IOPMAssertionID *out_id)
{
    struct iopm_entry *e = 0;
    int i;

    (void)name;
    if (!type || !out_id)
        return IOPM_K_BADARG;

    pthread_mutex_lock(&iopm_lock);
    for (i = 0; i < IOPM_MAX_ENTRIES; i++) {
        if (iopm_table[i].id == 0) {
            e = &iopm_table[i];
            break;
        }
    }
    if (!e) {
        pthread_mutex_unlock(&iopm_lock);
        return 0xe00002bc; /* kIOReturnError: table full */
    }
    e->id = iopm_next_id++;
    e->display_hold = (level != IOPM_LEVEL_OFF && iopm_is_display_type(type)) ? 1 : 0;
    if (e->display_hold)
        iopm_display_count++;
    *out_id = e->id;
    pthread_mutex_unlock(&iopm_lock);

    iopm_sync_notify();
    return IOPM_K_SUCCESS;
}

IOReturn IOPMAssertionRelease(IOPMAssertionID id)
{
    struct iopm_entry *e = 0;
    int i;

    if (id == 0)
        return IOPM_K_BADARG;

    pthread_mutex_lock(&iopm_lock);
    for (i = 0; i < IOPM_MAX_ENTRIES; i++) {
        if (iopm_table[i].id == id) {
            e = &iopm_table[i];
            break;
        }
    }
    if (!e) {
        pthread_mutex_unlock(&iopm_lock);
        return IOPM_K_BADARG; /* foreign id, or an id already released */
    }
    if (e->display_hold)
        iopm_display_count--;
    e->id = 0;
    e->display_hold = 0;
    pthread_mutex_unlock(&iopm_lock);

    iopm_sync_notify();
    return IOPM_K_SUCCESS;
}
/* END_IOPM_ASSERTIONS */
