/* forward-invocation-probe: an object with no forwarded methods passes messages through
 * methodSignatureForSelector: and forwardInvocation: with real arguments and returns.
 * Prints "FWD <case> ok|FAIL" and "PROBE-OK forward-invocation: N cases" (or PROBE-FAIL).
 * A proxy whose signature is nil keeps the old nil/0 answer and one OBJC-FWD-MISS line;
 * a released weak target returns nil without a crash.
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * PROBE-LINK: System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
 * PROBE-LINK: System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
 * PROBE-LINK: usr/lib/FoundationExtras.dylib */
typedef void *id;
typedef void *SEL;
typedef void *Class;
typedef signed char BOOL;
typedef struct { double x, y, w, h; } NSRect;
typedef struct { double x, y; } NSPoint;
typedef struct { unsigned long location, length; } NSRange;

extern int printf(const char *, ...);
extern int fflush(void *);
extern id objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern const char *sel_getName(SEL);
extern Class object_getClass(id);
extern unsigned char class_respondsToSelector(Class, SEL);
extern id objc_msgSend(id, SEL, ...);
extern void objc_msgSend_stret(void *, id, SEL, ...);
extern Class objc_allocateClassPair(Class, const char *, unsigned long);
extern int class_addIvar(Class, const char *, unsigned long, unsigned char, const char *);
extern int class_addMethod(Class, SEL, void *, const char *);
extern int objc_registerClassPair(Class);
extern id class_createInstance(Class, unsigned long);
extern id objc_retain(id);
extern void objc_release(id);
extern void objc_initWeak(id *, id);
extern id objc_loadWeakRetained(id *);
extern void objc_destroyWeak(id *);

#define S(n) sel_registerName(n)
#define MSG(r) ((r (*)(id, SEL, ...))objc_msgSend)

static int bad, total;
static void res(const char *n, int ok)
{
	printf("FWD %s %s\n", n, ok ? "ok" : "FAIL");
	fflush(0);
	total++;
	if (!ok) bad++;
}

static id sig_class, inv_class;
static id got_object;
static long got_eights[8];

static id signature(const char *types)
{
	return MSG(id)(sig_class, S("signatureWithObjCTypes:"), types);
}

static void fit_note(id self, SEL sel, id obj) { got_object = obj; }
static long fit_sum8(id self, SEL sel, long a, long b, long c, long d, long e, long f, long g, long h)
{
	got_eights[0] = a; got_eights[1] = b; got_eights[2] = c; got_eights[3] = d;
	got_eights[4] = e; got_eights[5] = f; got_eights[6] = g; got_eights[7] = h;
	return a + b + c + d + e + f + g + h;
}
static double fit_scale(id self, SEL sel, double x, double y) { return x * 10.0 + y; }
static NSRect fit_inset(id self, SEL sel, NSRect r, double d)
{
	NSRect o = { r.x + d, r.y + d, r.w - 2.0 * d, r.h - 2.0 * d };
	return o;
}
static id fit_echo(id self, SEL sel, id obj) { return obj; }
static BOOL fit_flag(id self, SEL sel, int v) { return v == 42 ? 1 : 0; }
static NSRange fit_range(id self, SEL sel, unsigned long loc, unsigned long len)
{
	NSRange r = { loc + 1, len + 2 };
	return r;
}
static NSPoint fit_point(id self, SEL sel, NSPoint p, double k)
{
	NSPoint o = { p.x + k, p.y - k };
	return o;
}
static float fit_float(id self, SEL sel, float v) { return v * 2.0f; }

static struct { const char *name, *types; } table[] = {
	{ "noteObject:", "v@:@" },
	{ "sum8::::::::", "q@:qqqqqqqq" },
	{ "scale:with:", "d@:dd" },
	{ "inset:by:", "{NSRect={NSPoint=dd}{NSSize=dd}}@:{NSRect={NSPoint=dd}{NSSize=dd}}d" },
	{ "echo:", "@@:@" },
	{ "flag:", "c@:i" },
	{ "range:length:", "{NSRange=QQ}@:QQ" },
	{ "shift:by:", "{NSPoint=dd}@:{NSPoint=dd}d" },
	{ "twice:", "f@:f" },
};

static id fip_signature(id self, SEL _cmd, SEL sel)
{
	(void)_cmd;
	const char *name = sel_getName(sel);
	unsigned i;
	for (i = 0; i < sizeof table / sizeof table[0]; i++)
		if (name && !__builtin_strcmp(name, table[i].name))
			return signature(table[i].types);
	return 0;
}

static id fip_forward(id self, SEL sel, id inv)
{
	id target = objc_loadWeakRetained((id *)((char *)self + sizeof(Class)));
	if (!target)
		return 0;
	MSG(void)(inv, S("invokeWithTarget:"), target);
	objc_release(target);
	return 0;
}

int main(void)
{
	Class objc_object = objc_getClass("NSObject");
	Class target_cls = objc_allocateClassPair(objc_object, "FITarget", 0);
	class_addMethod(target_cls, S("noteObject:"), (void *)fit_note, "v@:@");
	class_addMethod(target_cls, S("sum8::::::::"), (void *)fit_sum8, "q@:qqqqqqqq");
	class_addMethod(target_cls, S("scale:with:"), (void *)fit_scale, "d@:dd");
	class_addMethod(target_cls, S("inset:by:"), (void *)fit_inset,
		"{NSRect={NSPoint=dd}{NSSize=dd}}@:{NSRect={NSPoint=dd}{NSSize=dd}}d");
	class_addMethod(target_cls, S("echo:"), (void *)fit_echo, "@@:@");
	class_addMethod(target_cls, S("flag:"), (void *)fit_flag, "c@:i");
	class_addMethod(target_cls, S("range:length:"), (void *)fit_range, "{NSRange=QQ}@:QQ");
	class_addMethod(target_cls, S("shift:by:"), (void *)fit_point, "{NSPoint=dd}@:{NSPoint=dd}d");
	class_addMethod(target_cls, S("twice:"), (void *)fit_float, "f@:f");
	objc_registerClassPair(target_cls);

	Class proxy_cls = objc_allocateClassPair(objc_object, "FIProxy", 0);
	class_addIvar(proxy_cls, "weakTarget", sizeof(id), 3, "@");
	class_addMethod(proxy_cls, S("methodSignatureForSelector:"), (void *)fip_signature, "@@::");
	class_addMethod(proxy_cls, S("forwardInvocation:"), (void *)fip_forward, "v@:@");
	objc_registerClassPair(proxy_cls);

	Class nosig_cls = objc_allocateClassPair(objc_object, "FINoSig", 0);
	objc_registerClassPair(nosig_cls);

	sig_class = objc_getClass("NSMethodSignature");
	inv_class = objc_getClass("NSInvocation");
	id pool = MSG(id)(objc_getClass("NSAutoreleasePool"), S("alloc"));
	pool = MSG(id)(pool, S("init"));

	id target = class_createInstance(target_cls, 0);
	id proxy = class_createInstance(proxy_cls, 0);
	objc_initWeak((id *)((char *)proxy + sizeof(Class)), target);

	id token = MSG(id)(objc_getClass("NSObject"), S("new"));
	MSG(void)(proxy, S("noteObject:"), token);
	res("void-object", got_object == token);

	long sum = MSG(long)(proxy, S("sum8::::::::"),
		1L, 2L, 3L, 4L, 5L, 6L, 7L, 8L);
	res("int-six-regs-two-stack", sum == 36 && got_eights[5] == 6 && got_eights[6] == 7 && got_eights[7] == 8);

	double scaled = MSG(double)(proxy, S("scale:with:"), 3.5, 1.25);
	res("double", scaled == 36.25);

	NSRect r = { 10.0, 20.0, 30.0, 40.0 }, out = { -1, -1, -1, -1 };
	((void (*)(NSRect *, id, SEL, NSRect, double))objc_msgSend_stret)(&out, proxy, S("inset:by:"), r, 2.0);
	res("nsrect-arg-and-stret-return", out.x == 12.0 && out.y == 22.0 && out.w == 26.0 && out.h == 36.0);

	res("return-object", MSG(id)(proxy, S("echo:"), token) == token);
	res("return-bool", MSG(BOOL)(proxy, S("flag:"), 42) == 1 && MSG(BOOL)(proxy, S("flag:"), 7) == 0);

	NSRange rng = MSG(NSRange)(proxy, S("range:length:"), 7UL, 9UL);
	res("return-NSRange", rng.location == 8UL && rng.length == 11UL);

	NSPoint pt = { 3.5, -1.25 }, shifted = MSG(NSPoint)(proxy, S("shift:by:"), pt, 2.0);
	res("NSPoint-arg-and-return", shifted.x == 5.5 && shifted.y == -3.25);

	float fl = ((float (*)(id, SEL, float))objc_msgSend)(proxy, S("twice:"), 18.125f);
	res("return-float", fl == 36.25f);

	objc_release(target);
	objc_release(token);
	res("weak-target-freed", MSG(id)(proxy, S("echo:"), proxy) == 0 && MSG(BOOL)(proxy, S("flag:"), 42) == 0);

	id nosig = class_createInstance(nosig_cls, 0);
	res("no-signature-nil", MSG(id)(nosig, S("echo:"), proxy) == 0);
	objc_release(nosig);
	objc_destroyWeak((id *)((char *)proxy + sizeof(Class)));
	objc_release(proxy);
	MSG(void)(pool, S("release"));

	printf("PROBE-%s forward-invocation: %d of %d failed\n", bad ? "FAIL" : "OK", bad, total);
	fflush(0);
	return bad != 0;
}
