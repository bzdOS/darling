/* appkit-census-probe: -[NSWindow isOnActiveSpace], -[NSWindow collectionBehavior]/setCollectionBehavior:,
 * +[NSScroller preferredScrollerStyle] and -[NSView sortSubviewsUsingFunction:context:] must work (they were
 * NSUnimplementedMethod stubs). Prints AKC <step> ok|FAIL.
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * PROBE-LINK: System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
 * PROBE-LINK: System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
 * PROBE-LINK: System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
 * PROBE-LINK: usr/lib/AppKitExtras.dylib
 * PROBE-LINK: usr/lib/CoreFoundationExtras.dylib
 * PROBE-LINK: usr/lib/FoundationExtras.dylib
 * PROBE-LINK: usr/lib/UniformTypeIdentifiersExtras.dylib */
typedef void *id; typedef void *SEL; typedef void *Class;
extern int printf(const char *, ...);
extern int fflush(void *);
extern id objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern id objc_msgSend(id, SEL, ...);
#define S(x) sel_registerName(x)
static int bad;
static void res(const char *n, int ok) { printf("AKC %s %s\n", n, ok ? "ok" : "FAIL"); fflush(0); if (!ok) bad++; }
static long desc(id a, id b, void *c) { (void)c; return (long)a < (long)b ? 1 : ((long)a > (long)b ? -1 : 0); }
int main(void)
{
	id win = objc_msgSend(objc_msgSend(objc_getClass("NSWindow"), S("alloc")), S("self"));
	res("isOnActiveSpace", (unsigned char)(long)objc_msgSend(win, S("isOnActiveSpace")) == 1);
	((void (*)(id, SEL, unsigned long))objc_msgSend)(win, S("setCollectionBehavior:"), 0x41);
	res("collectionBehavior", (unsigned long)objc_msgSend(win, S("collectionBehavior")) == 0x41);
	res("preferredScrollerStyle", (long)objc_msgSend(objc_getClass("NSScroller"), S("preferredScrollerStyle")) == 0);
	id v = objc_msgSend(objc_msgSend(objc_getClass("NSView"), S("alloc")), S("init"));
	id a = objc_msgSend(objc_msgSend(objc_getClass("NSView"), S("alloc")), S("init"));
	id b = objc_msgSend(objc_msgSend(objc_getClass("NSView"), S("alloc")), S("init"));
	id c = objc_msgSend(objc_msgSend(objc_getClass("NSView"), S("alloc")), S("init"));
	objc_msgSend(v, S("addSubview:"), a); objc_msgSend(v, S("addSubview:"), b); objc_msgSend(v, S("addSubview:"), c);
	((void (*)(id, SEL, void *, void *))objc_msgSend)(v, S("sortSubviewsUsingFunction:context:"), (void *)desc, 0);
	id subs = objc_msgSend(v, S("subviews"));
	int ok = 1; long prev = 0x7fffffffffffffffL, n = (long)objc_msgSend(subs, S("count"));
	for (long i = 0; i < n; i++) { long p = (long)objc_msgSend(subs, S("objectAtIndex:"), i); if (p > prev) ok = 0; prev = p; }
	res("sortSubviews", ok && n == 3);

	/* alphaValue/setAlphaValue: stored on the view and mirrored to a hosted layer;
	 * animator falls back to self so animator setters apply immediately. */
	double alpha0 = ((double (*)(id, SEL))objc_msgSend)(v, S("alphaValue"));
	((void (*)(id, SEL, double))objc_msgSend)(v, S("setAlphaValue:"), 0.5);
	double alpha1 = ((double (*)(id, SEL))objc_msgSend)(v, S("alphaValue"));
	res("view-alpha-value", alpha0 == 1.0 && alpha1 == 0.5);

	id animator = objc_msgSend(v, S("animator"));
	((void (*)(id, SEL, double))objc_msgSend)(animator, S("setAlphaValue:"), 0.7);
	double alpha2 = ((double (*)(id, SEL))objc_msgSend)(v, S("alphaValue"));
	res("view-animator-sets-alpha", animator != 0 && alpha2 == 0.7);

	/* A view restored from an archive goes through -initWithCoder: and must
	 * still start opaque, like one made by -initWithFrame:. */
	id plain = objc_msgSend(objc_msgSend(objc_getClass("NSView"), S("alloc")), S("init"));
	id archived = plain ? objc_msgSend(objc_getClass("NSKeyedArchiver"),
	    S("archivedDataWithRootObject:"), plain) : 0;
	id decoded = archived ? objc_msgSend(objc_getClass("NSKeyedUnarchiver"),
	    S("unarchiveObjectWithData:"), archived) : 0;
	double decoded_alpha = decoded ? ((double (*)(id, SEL))objc_msgSend)(
	    decoded, S("alphaValue")) : -1.0;
	res("view-alpha-init-with-coder", decoded != 0 && decoded_alpha == 1.0);

	/* Alpha set before a layer exists is carried onto the backing layer when
	 * setWantsLayer: creates it, and onto a replacement layer passed to setLayer:. */
	id late = objc_msgSend(objc_msgSend(objc_getClass("NSView"), S("alloc")), S("init"));
	((void (*)(id, SEL, double))objc_msgSend)(late, S("setAlphaValue:"), 0.5);
	((void (*)(id, SEL, signed char))objc_msgSend)(late, S("setWantsLayer:"), 1);
	id late_layer = objc_msgSend(late, S("layer"));
	double late_opacity = late_layer ? ((double (*)(id, SEL))objc_msgSend)(
	    late_layer, S("opacity")) : -1.0;
	res("view-alpha-layer-created-later", late_layer != 0 && late_opacity == 0.5);

	id hosted = objc_msgSend(objc_msgSend(objc_getClass("NSView"), S("alloc")), S("init"));
	id donor = objc_msgSend(objc_msgSend(objc_getClass("NSView"), S("alloc")), S("init"));
	((void (*)(id, SEL, signed char))objc_msgSend)(donor, S("setWantsLayer:"), 1);
	id replacement = objc_msgSend(donor, S("layer"));
	((void (*)(id, SEL, double))objc_msgSend)(hosted, S("setAlphaValue:"), 0.25);
	((void (*)(id, SEL, signed char))objc_msgSend)(hosted, S("setWantsLayer:"), 1);
	((void (*)(id, SEL, id))objc_msgSend)(hosted, S("setLayer:"), replacement);
	id new_layer = objc_msgSend(hosted, S("layer"));
	double replace_opacity = new_layer ? ((double (*)(id, SEL))objc_msgSend)(
	    new_layer, S("opacity")) : -1.0;
	res("view-alpha-layer-replaced",
	    replacement != 0 && new_layer == replacement && replace_opacity == 0.25);

	/* NSAnimationNonblockingThreaded runs its run-loop timer on a worker thread
	 * instead of leaving startAnimation unimplemented. */
	id alloced = ((id (*)(id, SEL))objc_msgSend)(objc_getClass("NSAnimation"), S("alloc"));
	id anim = ((id (*)(id, SEL, double, unsigned long))objc_msgSend)(alloced,
	    S("initWithDuration:animationCurve:"), 2.0, 0UL);
	((void (*)(id, SEL, unsigned long))objc_msgSend)(anim, S("setAnimationBlockingMode:"), 2UL);
	((void (*)(id, SEL))objc_msgSend)(anim, S("startAnimation"));
	unsigned char animating = ((unsigned char (*)(id, SEL))objc_msgSend)(anim, S("isAnimating"));
	id key_timer = ((id (*)(id, SEL, const char *))objc_msgSend)(objc_getClass("NSString"),
	    S("stringWithUTF8String:"), "timer");
	id timer = 0;
	for (int i = 0; i < 100 && timer == 0; i++) {
		timer = ((id (*)(id, SEL, id))objc_msgSend)(anim, S("valueForKey:"), key_timer);
		if (timer == 0)
			((void (*)(id, SEL, double))objc_msgSend)(objc_getClass("NSThread"),
			    S("sleepForTimeInterval:"), 0.01);
	}
	unsigned char still_animating = ((unsigned char (*)(id, SEL))objc_msgSend)(anim, S("isAnimating"));
	int timer_scheduled = timer != 0;
	((void (*)(id, SEL))objc_msgSend)(anim, S("stopAnimation"));
	res("start-animation-threaded", animating == 1 && still_animating == 1 && timer_scheduled);

	printf("PROBE-%s appkit-census-probe: fail=%d\n", bad ? "FAIL" : "OK", bad);
	printf("AKC DONE fail=%d\n", bad); fflush(0);
	return bad != 0;
}
