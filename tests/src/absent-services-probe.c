/* absent-services-probe: what a machine without authentication hardware, Handoff and capture devices answers.
 * LAContext refuses a policy with the LAError of what is missing and answers an evaluation NO once, off the calling
 * thread; NSUserActivity keeps what it is given; a capture device query gives a session with no devices, from both
 * images that define the class; NSAccessibilityRemoteUIElement takes setRemoteUIApp: and gives an empty token.
 * A missing method answers zero, as many right answers do, so those cases also ask the class for the method.
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * Prints "ABSENT <case> ok" / "PROBE-FAIL absent-services: <case>", then PROBE-OK/PROBE-FAIL; exit 0/1. */
#include <dlfcn.h>
#include <stdio.h>

typedef void *Class;
typedef void *SEL;
typedef void *id;
typedef signed char BOOL;

extern Class objc_getClass(const char *);
extern Class object_getClass(id);
extern SEL sel_registerName(const char *);
extern void objc_msgSend(void);
extern void *class_getInstanceMethod(Class, SEL);
extern void *class_getClassMethod(Class, SEL);
extern void *objc_autoreleasePoolPush(void);
extern void *dispatch_semaphore_create(long);
extern long dispatch_semaphore_signal(void *);
extern long dispatch_semaphore_wait(void *, unsigned long long);
extern unsigned long long dispatch_time(unsigned long long, long long);
extern void *pthread_self(void);

#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)
#define S(name) sel_registerName(name)
#define FRAMEWORK(name, version) "/System/Library/Frameworks/" name ".framework/Versions/" version "/" name

static int failed, total;

static int check(const char *name, int ok)
{
    total++;
    if (ok) {
        printf("ABSENT %s ok\n", name);
    } else {
        failed++;
        printf("PROBE-FAIL absent-services: %s\n", name);
    }
    fflush(stdout);
    return ok;
}

static void *load(const char *path)
{
    void *handle = dlopen(path, RTLD_NOW);
    if (!handle) {
        printf("ABSENT dlopen %s: %s\n", path, dlerror());
        fflush(stdout);
    }
    return handle;
}

static id str(const char *s)
{
    return SEND(id, const char *)(objc_getClass("NSString"), S("stringWithUTF8String:"), s);
}

static BOOL same(id a, id b)
{
    return a && b && SEND(BOOL, id)(a, S("isEqual:"), b);
}

static BOOL has_instance_method(Class c, const char *name)
{
    return class_getInstanceMethod(c, S(name)) != 0;
}

static BOOL is_la_error(id error, long code)
{
    return error && same(SEND(id)(error, S("domain")), str("com.apple.LocalAuthentication")) &&
        SEND(long)(error, S("code")) == code;
}

/* START_ABSENT_AUTHENTICATION */
static int replies;
static BOOL reply_refused, reply_off_caller;
static void *reply_done;

/* one refusal with this code, off the calling thread, and no second one within a second */
static int refused_once(long code, void (^ask)(void (^reply)(BOOL, id)))
{
    void *caller = pthread_self();
    long late;

    replies = 0;
    reply_refused = reply_off_caller = 0;
    reply_done = dispatch_semaphore_create(0);
    ask(^(BOOL success, id error) {
        replies++;
        reply_refused = !success && is_la_error(error, code);
        reply_off_caller = pthread_self() != caller;
        dispatch_semaphore_signal(reply_done);
    });
    late = dispatch_semaphore_wait(reply_done, dispatch_time(0, 10LL * 1000000000LL));
    if (late)
        return 0;
    late = dispatch_semaphore_wait(reply_done, dispatch_time(0, 1000000000LL));
    return late && replies == 1 && reply_refused && reply_off_caller;
}

static BOOL can(id context, long policy, long code)
{
    id error = 0;
    BOOL answer = SEND(BOOL, long, id *)(context, S("canEvaluatePolicy:error:"), policy, &error);
    return !answer && is_la_error(error, code);
}

/* what a caller sets before asking is kept, whether or not anything can be asked */
static void la_settings(Class cls, id context)
{
    static const char *const texts[] = {"localizedReason", "localizedFallbackTitle", "localizedCancelTitle"};
    static const char *const setters[] = {"setLocalizedReason:", "setLocalizedFallbackTitle:",
        "setLocalizedCancelTitle:"};
    id text;
    unsigned i;
    int kept = 1;

    for (i = 0; kept && i < 3; i++) {
        if (!(kept = has_instance_method(cls, setters[i]) && has_instance_method(cls, texts[i])))
            break;
        text = SEND(id, id)(objc_getClass("NSMutableString"), S("stringWithString:"), str("why"));
        SEND(void, id)(context, S(setters[i]), text);
        SEND(void, id)(text, S("appendString:"), str(" changed"));
        kept = same(SEND(id)(context, S(texts[i])), str("why"));
    }
    check("la-keeps-the-texts", kept);
    if (!check("la-settings-methods", has_instance_method(cls, "setInteractionNotAllowed:") &&
            has_instance_method(cls, "interactionNotAllowed") &&
            has_instance_method(cls, "setTouchIDAuthenticationAllowableReuseDuration:") &&
            has_instance_method(cls, "touchIDAuthenticationAllowableReuseDuration") &&
            has_instance_method(cls, "evaluatedPolicyDomainState")))
        return;
    SEND(void, BOOL)(context, S("setInteractionNotAllowed:"), 1);
    SEND(void, double)(context, S("setTouchIDAuthenticationAllowableReuseDuration:"), 10.0);
    check("la-keeps-the-settings", SEND(BOOL)(context, S("interactionNotAllowed")) &&
        SEND(double)(context, S("touchIDAuthenticationAllowableReuseDuration")) == 10.0);
    check("la-no-domain-state", SEND(id)(context, S("evaluatedPolicyDomainState")) == 0);
}

static void authentication(void)
{
    void *image = load(FRAMEWORK("LocalAuthentication", "A"));
    Class cls = image ? dlsym(image, "OBJC_CLASS_$_LAContext") : 0;
    id *domain = image ? (id *)dlsym(image, "LAErrorDomain") : 0;
    id context;

    if (!check("la-class", cls != 0))
        return;
    check("la-error-domain", domain && same(*domain, str("com.apple.LocalAuthentication")));
    context = SEND(id)(SEND(id)(cls, S("alloc")), S("init"));
    if (!check("la-methods", context && has_instance_method(cls, "canEvaluatePolicy:error:") &&
            has_instance_method(cls, "evaluatePolicy:localizedReason:reply:") &&
            has_instance_method(cls, "evaluateAccessControl:operation:localizedReason:reply:") &&
            has_instance_method(cls, "biometryType") && has_instance_method(cls, "invalidate")))
        return;
    check("la-owner-has-no-passcode", can(context, 2, -5));
    check("la-no-biometry", can(context, 1, -6) && can(context, 4, -6));
    check("la-no-companion", can(context, 3, -11));
    check("la-biometry-type-none", SEND(long)(context, S("biometryType")) == 0);
    la_settings(cls, context);
    check("la-evaluate-refused-once", refused_once(-5, ^(void (^reply)(BOOL, id)) {
        SEND(void, long, id, void (^)(BOOL, id))(context, S("evaluatePolicy:localizedReason:reply:"), 2,
            str("probe"), reply);
    }));
    check("la-access-control-refused-once", refused_once(-5, ^(void (^reply)(BOOL, id)) {
        SEND(void, void *, long, id, void (^)(BOOL, id))(context,
            S("evaluateAccessControl:operation:localizedReason:reply:"), 0, 3, str("probe"), reply);
    }));
    SEND(void)(context, S("invalidate"));
    check("la-invalidated-refuses", can(context, 2, -10));
    SEND(void)(context, S("release"));
}
/* END_ABSENT_AUTHENTICATION */

/* START_ABSENT_ACTIVITY */
/* the rest of what an application hands an activity, the delegate without a reference of its own */
static void activity_stores(Class cls, id ua, id url)
{
    static const char *const names[] = {"referrerURL", "expirationDate", "keywords", "persistentIdentifier",
        "targetContentIdentifier"};
    static const char *const setters[] = {"setReferrerURL:", "setExpirationDate:", "setKeywords:",
        "setPersistentIdentifier:", "setTargetContentIdentifier:"};
    id values[5], delegate;
    unsigned i;
    int kept = 1;

    values[0] = url;
    values[1] = SEND(id, double)(objc_getClass("NSDate"), S("dateWithTimeIntervalSince1970:"), 1000.0);
    values[2] = SEND(id, id)(objc_getClass("NSSet"), S("setWithObject:"), str("word"));
    values[3] = str("page-1");
    values[4] = str("window-1");
    for (i = 0; kept && i < 5; i++) {
        if (!(kept = has_instance_method(cls, setters[i]) && has_instance_method(cls, names[i])))
            break;
        SEND(void, id)(ua, S(setters[i]), values[i]);
        kept = same(SEND(id)(ua, S(names[i])), values[i]);
    }
    check("activity-keeps-its-values", kept);
    if (!check("activity-delegate-methods", has_instance_method(cls, "setDelegate:") &&
            has_instance_method(cls, "delegate") && has_instance_method(cls, "setSupportsContinuationStreams:") &&
            has_instance_method(cls, "setEligibleForPrediction:")))
        return;
    delegate = SEND(id)(SEND(id)(objc_getClass("NSObject"), S("alloc")), S("init"));
    SEND(void, id)(ua, S("setDelegate:"), delegate);
    check("activity-keeps-the-delegate", SEND(id)(ua, S("delegate")) == delegate &&
        SEND(unsigned long)(delegate, S("retainCount")) == 1);
    SEND(void, id)(ua, S("setDelegate:"), 0);
    SEND(void)(delegate, S("release"));
    SEND(void, BOOL)(ua, S("setSupportsContinuationStreams:"), 1);
    SEND(void, BOOL)(ua, S("setEligibleForPrediction:"), 1);
    check("activity-keeps-the-flags", SEND(BOOL)(ua, S("supportsContinuationStreams")) &&
        SEND(BOOL)(ua, S("isEligibleForPrediction")));
}

static void activity(void)
{
    static const char *const methods[] = {
        "initWithActivityType:", "activityType", "title", "setTitle:", "userInfo", "setUserInfo:",
        "addUserInfoEntriesFromDictionary:", "webpageURL", "setWebpageURL:", "isEligibleForHandoff",
        "setEligibleForHandoff:", "isEligibleForSearch", "setEligibleForSearch:", "isEligibleForPublicIndexing",
        "setEligibleForPublicIndexing:", "becomeCurrent", "resignCurrent", "invalidate",
    };
    Class cls = objc_getClass("NSUserActivity");
    id type, ua, title, url, dictionary = objc_getClass("NSDictionary");
    unsigned i;
    int present = cls != 0;

    for (i = 0; present && i < sizeof methods / sizeof methods[0]; i++)
        present = has_instance_method(cls, methods[i]);
    if (!check("activity-methods", present))
        return;
    type = str("com.example.browsing");
    ua = SEND(id, id)(SEND(id)(cls, S("alloc")), S("initWithActivityType:"), type);
    if (!check("activity-keeps-its-type", ua && same(SEND(id)(ua, S("activityType")), type)))
        return;
    check("activity-handoff-on-by-default", SEND(BOOL)(ua, S("isEligibleForHandoff")) &&
        !SEND(BOOL)(ua, S("isEligibleForSearch")) && !SEND(BOOL)(ua, S("isEligibleForPublicIndexing")));
    SEND(void, BOOL)(ua, S("setEligibleForHandoff:"), 0);
    SEND(void, BOOL)(ua, S("setEligibleForSearch:"), 1);
    SEND(void, BOOL)(ua, S("setEligibleForPublicIndexing:"), 1);
    check("activity-keeps-eligibility", !SEND(BOOL)(ua, S("isEligibleForHandoff")) &&
        SEND(BOOL)(ua, S("isEligibleForSearch")) && SEND(BOOL)(ua, S("isEligibleForPublicIndexing")));

    title = SEND(id, id)(objc_getClass("NSMutableString"), S("stringWithString:"), str("page"));
    SEND(void, id)(ua, S("setTitle:"), title);
    SEND(void, id)(title, S("appendString:"), str(" changed"));
    check("activity-copies-the-title", same(SEND(id)(ua, S("title")), str("page")));

    url = SEND(id, id)(objc_getClass("NSURL"), S("URLWithString:"), str("https://example.com/page"));
    SEND(void, id)(ua, S("setWebpageURL:"), url);
    check("activity-keeps-the-url", same(SEND(id)(ua, S("webpageURL")), url));
    activity_stores(cls, ua, url);

    SEND(void, id)(ua, S("setUserInfo:"),
        SEND(id, id, id)(dictionary, S("dictionaryWithObject:forKey:"), str("1"), str("a")));
    SEND(void, id)(ua, S("addUserInfoEntriesFromDictionary:"),
        SEND(id, id, id)(dictionary, S("dictionaryWithObject:forKey:"), str("2"), str("b")));
    check("activity-merges-user-info",
        SEND(unsigned long)(SEND(id)(ua, S("userInfo")), S("count")) == 2 &&
        same(SEND(id, id)(SEND(id)(ua, S("userInfo")), S("objectForKey:"), str("a")), str("1")));

    SEND(void)(ua, S("becomeCurrent"));
    SEND(void)(ua, S("resignCurrent"));
    SEND(void)(ua, S("invalidate"));
    check("activity-outlives-invalidate", same(SEND(id)(ua, S("webpageURL")), url));
    SEND(void)(ua, S("release"));
}
/* END_ABSENT_ACTIVITY */

/* START_ABSENT_CAPTURE */
static void capture(const char *label_session, const char *label_empty, const char *path)
{
    void *image = load(path);
    Class cls = image ? dlsym(image, "OBJC_CLASS_$_AVCaptureDeviceDiscoverySession") : 0;
    id session = 0, devices = 0;

    if (cls && class_getClassMethod(cls, S("discoverySessionWithDeviceTypes:mediaType:position:")))
        session = SEND(id, id, id, long)(cls, S("discoverySessionWithDeviceTypes:mediaType:position:"), 0, 0, 0);
    if (!check(label_session, session && object_getClass(session) == cls && has_instance_method(cls, "devices")))
        return;
    devices = SEND(id)(session, S("devices"));
    check(label_empty, devices && SEND(BOOL, Class)(devices, S("isKindOfClass:"), objc_getClass("NSArray")) &&
        SEND(unsigned long)(devices, S("count")) == 0);
}
/* END_ABSENT_CAPTURE */

/* START_ABSENT_REMOTE_UI */
static void remote_ui(void)
{
    Class cls;
    id token;

    /* the wrapper adds the methods the browser sends to AppKit's class */
    load(FRAMEWORK("AppKit", "C"));
    load("/usr/lib/AppKitExtras.dylib");
    cls = objc_getClass("NSAccessibilityRemoteUIElement");
    if (!check("remote-ui-methods", cls && class_getClassMethod(cls, S("setRemoteUIApp:")) &&
            class_getClassMethod(cls, S("remoteTokenForLocalUIElement:"))))
        return;
    SEND(void, BOOL)(cls, S("setRemoteUIApp:"), 1);
    token = SEND(id, id)(cls, S("remoteTokenForLocalUIElement:"), 0);
    check("remote-ui-token-empty", token && SEND(unsigned long)(token, S("length")) == 0);
}
/* END_ABSENT_REMOTE_UI */

int main(void)
{
    if (!load(FRAMEWORK("Foundation", "C"))) {
        printf("PROBE-FAIL absent-services: Foundation\n");
        return 1;
    }
    load("/usr/lib/FoundationExtras.dylib"); /* a missed message answers zero and is named */
    objc_autoreleasePoolPush();

    authentication();
    activity();
    capture("capture-session", "capture-no-devices", FRAMEWORK("AVFoundation", "A"));
    capture("capture-wrapper-session", "capture-wrapper-no-devices", "/usr/lib/AVFoundationExtras.dylib");
    remote_ui();

    if (failed) {
        printf("PROBE-FAIL absent-services: %d of %d cases\n", failed, total);
        return 1;
    }
    printf("PROBE-OK absent-services: %d cases\n", total);
    return 0;
}
