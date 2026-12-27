/* pm-assertion-probe: while video or a call plays Chromium asks the machine not to dim the
 * display with IOPMAssertionCreateWithName and releases it with IOPMAssertionRelease. The guest
 * behaviour keeps the assertions in a mutex-protected table, counts only display-sleep assertion
 * types at a nonzero level, and reports the 0<->1 edge of that count to AppKit through
 * _NSDisplaySleepPreventionChanged. This probe supplies that AppKit sink itself and checks:
 * ids are nonzero and differ; two display holds keep the screen until the second is released;
 * level 0 holds nothing; PreventUserIdleSystemSleep / NoIdleSleepAssertion are tracked but do
 * not hold the display; releasing twice, an unknown id, a NULL type and a NULL id output pointer
 * are an error; and under a two-thread take/release stress the notifications stay ordered and
 * end at off.
 * Prints PMASSERT <case> ok|FAIL and then PROBE-OK/PROBE-FAIL pm-assertion-probe: N cases.
 * PROBE-LINK: System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
 * PROBE-LINK: usr/lib/IOKitExtras.dylib
 */
#include <stdio.h>
#include <pthread.h>

typedef const void *R;
typedef unsigned IOPMAssertionID;
typedef unsigned IOPMAssertionLevel;
typedef int IOReturn;

extern IOReturn IOPMAssertionCreateWithName(R type, IOPMAssertionLevel level, R name,
                                           IOPMAssertionID *id);
extern IOReturn IOPMAssertionRelease(IOPMAssertionID id);
extern R CFStringCreateWithCString(R alloc, const char *s, unsigned encoding);

#define UTF8 0x08000100u /* kCFStringEncodingUTF8 */
#define LEVEL_ON 255u    /* kIOPMAssertionLevelOn */
#define LEVEL_OFF 0u     /* kIOPMAssertionLevelOff */
#define K_SUCCESS 0
#define K_BADARG 0xe00002c2 /* kIOReturnBadArgument */

/* AppKit-side sink the behaviour resolves with dlsym(RTLD_DEFAULT, "_NSDisplaySleepPreventionChanged").
 * The behaviour serializes notifications, but the sink also locks so the red case (callbacks fired
 * outside the table lock) records the true delivery order without racing. */
static int cb_on, cb_off, cb_held;
static pthread_mutex_t sink_lock = PTHREAD_MUTEX_INITIALIZER;
#define SEQ_MAX 8192
static int seq[SEQ_MAX];
static int seq_n, seq_overflow;

void _NSDisplaySleepPreventionChanged(int holding)
{
    pthread_mutex_lock(&sink_lock);
    if (holding) {
        cb_on++;
        cb_held = 1;
    } else {
        cb_off++;
        cb_held = 0;
    }
    if (seq_n < SEQ_MAX)
        seq[seq_n++] = holding ? 1 : 0;
    else
        seq_overflow = 1;
    pthread_mutex_unlock(&sink_lock);
}

static R cf(const char *s) { return CFStringCreateWithCString(0, s, UTF8); }

static int bad, cases;
static void check(const char *name, int ok, const char *detail)
{
    cases++;
    if (ok) {
        printf("PMASSERT %s ok\n", name);
    } else {
        bad++;
        printf("PMASSERT %s FAIL (%s)\n", name, detail ? detail : "assertion failed");
    }
    fflush(stdout);
}

struct worker_arg { R type; R reason; int iters; int bad_rc; };
static void *worker_main(void *p)
{
    struct worker_arg *a = (struct worker_arg *)p;
    int i;
    for (i = 0; i < a->iters; i++) {
        IOPMAssertionID id = 0;
        IOReturn rc = IOPMAssertionCreateWithName(a->type, LEVEL_ON, a->reason, &id);
        if (rc != K_SUCCESS || id == 0) {
            a->bad_rc++;
            if (id)
                IOPMAssertionRelease(id);
            continue;
        }
        rc = IOPMAssertionRelease(id);
        if (rc != K_SUCCESS)
            a->bad_rc++;
    }
    return 0;
}

int main(void)
{
    R display = cf("PreventUserIdleDisplaySleep");
    R no_display_sleep = cf("NoDisplaySleepAssertion");
    R system_sleep = cf("PreventUserIdleSystemSleep");
    R no_idle_sleep = cf("NoIdleSleepAssertion");
    R reason = cf("video-playback");
    IOPMAssertionID a = 0, b = 0, z = 0, s = 0, i = 0, c = 0;
    int on0, off0;
    IOReturn rc;

    /* first: before any display assertion, a system-sleep assertion must not report an edge:
     * the last-reported state starts at 0 (not holding), matching the initial display count. */
    cb_on = cb_off = cb_held = 0;
    rc = IOPMAssertionCreateWithName(system_sleep, LEVEL_ON, reason, &s);
    check("first-system-sleep-create", rc == K_SUCCESS && s != 0,
          "PreventUserIdleSystemSleep create before any display assertion failed");
    check("first-system-sleep-no-callback", cb_on == 0 && cb_off == 0 && cb_held == 0,
          "system sleep before the first display hold reported an edge");
    rc = IOPMAssertionRelease(s);
    check("first-system-sleep-release-quiet", rc == K_SUCCESS && cb_on == 0 && cb_off == 0,
          "release of the first system-sleep assertion reported an edge");

    /* two display holds: the screen stays held until the second one is released */
    cb_on = cb_off = cb_held = 0;
    rc = IOPMAssertionCreateWithName(display, LEVEL_ON, reason, &a);
    check("create-display-a", rc == K_SUCCESS && a != 0, "CreateWithName did not give an id");
    check("first-hold-reports-on", cb_on == 1 && cb_off == 0 && cb_held == 1, "0->1 edge missing");

    rc = IOPMAssertionCreateWithName(display, LEVEL_ON, reason, &b);
    check("create-display-b", rc == K_SUCCESS && b != 0 && b != a, "second id not distinct");
    check("second-hold-no-new-edge", cb_on == 1 && cb_held == 1, "count 1->2 must not re-report on");

    rc = IOPMAssertionRelease(a);
    check("release-first-still-held", rc == K_SUCCESS && cb_off == 0 && cb_held == 1,
          "screen must stay held with one assertion left");

    rc = IOPMAssertionRelease(b);
    check("release-second-dims", rc == K_SUCCESS && cb_off == 1 && cb_held == 0,
          "1->0 edge missing after the last release");

    /* level Off (0) creates an assertion but holds nothing */
    on0 = cb_on; off0 = cb_off;
    rc = IOPMAssertionCreateWithName(display, LEVEL_OFF, reason, &z);
    check("level-off-creates-id", rc == K_SUCCESS && z != 0, "level 0 create failed");
    check("level-off-no-hold", cb_on == on0 && cb_held == 0, "level 0 must not hold the display");
    rc = IOPMAssertionRelease(z);
    check("level-off-release-quiet", rc == K_SUCCESS && cb_off == off0, "level 0 release reported an edge");

    /* system/idle sleep assertions are tracked but do not keep the display awake */
    on0 = cb_on; off0 = cb_off;
    rc = IOPMAssertionCreateWithName(system_sleep, LEVEL_ON, reason, &s);
    check("system-sleep-tracked", rc == K_SUCCESS && s != 0, "PreventUserIdleSystemSleep create failed");
    check("system-sleep-no-display-hold", cb_on == on0 && cb_held == 0, "system sleep held the display");
    rc = IOPMAssertionRelease(s);
    check("system-sleep-release-quiet", rc == K_SUCCESS && cb_off == off0, "system sleep release reported an edge");

    on0 = cb_on; off0 = cb_off;
    rc = IOPMAssertionCreateWithName(no_idle_sleep, LEVEL_ON, reason, &i);
    check("no-idle-sleep-tracked", rc == K_SUCCESS && i != 0, "NoIdleSleepAssertion create failed");
    check("no-idle-sleep-no-display-hold", cb_on == on0 && cb_held == 0, "idle sleep held the display");
    rc = IOPMAssertionRelease(i);
    check("no-idle-sleep-release-quiet", rc == K_SUCCESS && cb_off == off0, "idle sleep release reported an edge");

    /* the other display type still holds, and the accounting is independent of the system types */
    on0 = cb_on; off0 = cb_off;
    rc = IOPMAssertionCreateWithName(no_display_sleep, LEVEL_ON, reason, &a);
    check("no-display-sleep-type-holds", rc == K_SUCCESS && a != 0 && cb_on == on0 + 1 && cb_held == 1,
          "NoDisplaySleepAssertion must hold the display");
    rc = IOPMAssertionRelease(a);
    check("no-display-sleep-release", rc == K_SUCCESS && cb_off == off0 + 1 && cb_held == 0,
          "release of the display type must report off");

    /* error contract: NULL type/id pointer, foreign/unknown id, repeated release */
    rc = IOPMAssertionCreateWithName(display, LEVEL_ON, reason, 0);
    check("null-id-pointer-badarg", rc == K_BADARG, "NULL output pointer must be kIOReturnBadArgument");

    rc = IOPMAssertionCreateWithName(0, LEVEL_ON, reason, &z);
    check("null-type-badarg", rc == K_BADARG, "NULL assertion type must be kIOReturnBadArgument");

    rc = IOPMAssertionRelease(0x9999u);
    check("foreign-id-badarg", rc == K_BADARG, "unknown id must be kIOReturnBadArgument");

    rc = IOPMAssertionCreateWithName(display, LEVEL_ON, reason, &c);
    if (rc == K_SUCCESS) {
        IOPMAssertionRelease(c);
        rc = IOPMAssertionRelease(c);
    } else {
        rc = -1;
    }
    check("double-release-errors", rc != K_SUCCESS, "releasing the same id twice must fail");

    /* two threads, 1000 take/release pairs each: at the end all holders are gone, the last
     * notification is off, and the edges alternate (a stale off must not follow a newer on). */
    {
        pthread_t t1, t2;
        struct worker_arg w1 = { display, reason, 1000, 0 };
        struct worker_arg w2 = { display, reason, 1000, 0 };
        int k, alt_ok, ones, zeros;

        seq_n = 0;
        seq_overflow = 0;
        pthread_create(&t1, 0, worker_main, &w1);
        pthread_create(&t2, 0, worker_main, &w2);
        pthread_join(t1, 0);
        pthread_join(t2, 0);

        alt_ok = !seq_overflow && seq_n > 0;
        ones = zeros = 0;
        for (k = 0; k < seq_n; k++) {
            if (seq[k])
                ones++;
            else
                zeros++;
            if (k > 0 && seq[k] == seq[k - 1])
                alt_ok = 0;
        }
        check("threads-no-rc-errors", w1.bad_rc == 0 && w2.bad_rc == 0,
              "create/release returned an error under contention");
        check("threads-notifications-alternate", alt_ok,
              "edges reordered or repeated (stale off after a newer on)");
        check("threads-balanced-and-off",
              seq_n > 0 && seq[seq_n - 1] == 0 && ones == zeros && cb_held == 0,
              "holders did not return to 0 or the last edge was not off");
    }

    if (bad)
        printf("PROBE-FAIL pm-assertion-probe: %d of %d cases failed\n", bad, cases);
    else
        printf("PROBE-OK pm-assertion-probe: %d cases\n", cases);
    fflush(stdout);
    return bad != 0;
}
