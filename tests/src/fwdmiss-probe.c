/* fwdmiss-probe: API that Chrome's startup uses and that was missing or empty here, each checked outside Chrome.
 * Prints FWDM <name> ok|FAIL. Linked against Foundation and the extras images (they carry the behaviours).
 *   dock          -[NSUserDefaults persistentDomainForName:@"com.apple.dock"] is an NSDictionary (chrome/browser/mac/dock.mm)
 *   ubiquity      -[NSFileManager ubiquityIdentityToken] is implemented and answers nil
 *   utype         +[UTType typeWithMIMEType:] is implemented
 *   constdict-*   a constant dictionary record is a dictionary: its description is a string of its own, with real
 *                 characters, and not the record that CFString code would then be handed
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * PROBE-LINK: System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation
 * PROBE-LINK: System/Library/Frameworks/Foundation.framework/Versions/C/Foundation
 * PROBE-LINK: usr/lib/CoreFoundationExtras.dylib
 * PROBE-LINK: usr/lib/FoundationExtras.dylib
 * PROBE-LINK: usr/lib/UniformTypeIdentifiersExtras.dylib */
typedef void *id; typedef void *SEL; typedef void *Class;
extern int printf(const char *, ...);
extern int fflush(void *);
extern id objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern id objc_msgSend(id, SEL, ...);
extern Class object_getClass(id);
extern unsigned char class_respondsToSelector(Class, SEL);
extern id CFStringCreateWithCString(void *, const char *, unsigned);
static int bad;
static void res(const char *n, int ok) { printf("FWDM %s %s\n", n, ok ? "ok" : "FAIL"); fflush(0); if (!ok) bad++; }
#define S(x) sel_registerName(x)
#define MSG(r, ...) ((r (*)(id, SEL, ...))objc_msgSend)
int main(void)
{
	id str = CFStringCreateWithCString(0, "com.apple.dock", 0x08000100);
	id ud = objc_msgSend(objc_getClass("NSUserDefaults"), S("standardUserDefaults"));
	id dom = ud ? objc_msgSend(ud, S("persistentDomainForName:"), str) : 0;
	printf("FWDM info ud=%p responds=%d dom=%p\n", ud, ud ? class_respondsToSelector(object_getClass(ud), S("persistentDomainForName:")) : -1, dom);
	res("dock", dom && (unsigned char)(long)objc_msgSend(dom, S("isKindOfClass:"), objc_getClass("NSDictionary")));

	{
		id k = CFStringCreateWithCString(0, "persistent-apps", 0x08000100), k2 = CFStringCreateWithCString(0, "persistent-others", 0x08000100);
		id a = dom ? objc_msgSend(dom, S("objectForKey:"), k) : 0, b = dom ? objc_msgSend(dom, S("objectForKey:"), k2) : 0;
		res("dock-arrays", a && b && (unsigned char)(long)objc_msgSend(a, S("isKindOfClass:"), objc_getClass("NSArray")) &&
			(unsigned char)(long)objc_msgSend(b, S("isKindOfClass:"), objc_getClass("NSArray")));
	}
	id fm = objc_msgSend(objc_getClass("NSFileManager"), S("defaultManager"));
	res("ubiquity", fm && class_respondsToSelector(object_getClass(fm), S("ubiquityIdentityToken")) && !objc_msgSend(fm, S("ubiquityIdentityToken")));

	id ut = objc_getClass("UTType");
	id mime = CFStringCreateWithCString(0, "text/plain", 0x08000100);
	res("utype", ut && class_respondsToSelector(object_getClass(ut), S("typeWithMIMEType:")));
	if (ut) objc_msgSend(ut, S("typeWithMIMEType:"), mime);

	/* a record as the compiler writes it: isa, options, count, keys, values */
	id cd = objc_getClass("NSConstantDictionary");
	id keys[1] = { CFStringCreateWithCString(0, "key", 0x08000100) };
	id values[1] = { CFStringCreateWithCString(0, "value", 0x08000100) };
	void *rec[5] = { cd, (void *)1, (void *)1, keys, values };
	id dict = cd ? (id)rec : 0;
	id text = objc_msgSend(dict, S("description"));
	res("constdict-enc", text && text != dict && (unsigned char)(long)objc_msgSend(text, S("isKindOfClass:"), objc_getClass("NSString")));
	res("constdict-enc-answer", dict && MSG(long)(dict, S("count")) == 1 && objc_msgSend(dict, S("objectForKey:"), keys[0]) == values[0]);
	unsigned short buf[4] = { 0x5a5a, 0x5a5a, 0x5a5a, 0x5a5a };
	long length = text && text != dict ? MSG(long)(text, S("length")) : 0;
	res("constdict-chr", length > 8);
	if (length > 8) ((void (*)(id, SEL, unsigned short *, long, long))objc_msgSend)(text, S("getCharacters:range:"), buf, 0, 3);
	res("constdict-chr-filled", buf[0] == '{' && buf[2] != 0x5a5a && buf[3] == 0x5a5a);
	printf("PROBE-%s fwdmiss-probe: fail=%d\n", bad ? "FAIL" : "OK", bad);
	printf("FWDM DONE fail=%d\n", bad); fflush(0);
	return bad != 0;
}
