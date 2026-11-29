/* font-convert-trait-probe: the guest calls -convertFont:toHaveTrait: on the shared NSFontManager, not on NSFont.
 * With darling-extras.dylib injected (the way Chrome runs) the AppKitExtras font shim must answer that selector on an
 * NSFontManager instance with a real font (never nil), and print its one-shot '[appkit-font]' progress marker to stderr.
 * Output: "FONTCVT-R mgr=<nonnil|NIL> ret=<nonnil|NIL> retnil=<nonnil|NIL>"; "FONTCVT-DONE". The shell wrapper greps the
 * log for the [appkit-font] marker and turns it plus this verdict into FONT-CONVERT-VERDICT pass|fail. */
#include <stdio.h>

typedef void *R;
extern void *objc_getClass(const char *);
extern void *sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);
extern R CFStringCreateWithCString(R, const char *, unsigned);

int main(void)
{
	void *mgrcls = objc_getClass("NSFontManager");
	void *mgr = 0, *font = 0, *ret = 0, *retnil = 0;
	R nm;
	if (mgrcls) mgr = ((R (*)(void *, void *))objc_msgSend)(mgrcls, sel_registerName("sharedFontManager"));
	if (!mgr && mgrcls) {
		mgr = ((R (*)(void *, void *))objc_msgSend)(mgrcls, sel_registerName("alloc"));
		if (mgr) mgr = ((R (*)(void *, void *))objc_msgSend)(mgr, sel_registerName("init"));
	}
	nm = CFStringCreateWithCString(0, "Helvetica", 0x08000100);
	if (mgr) font = ((R (*)(void *, void *, R, double))objc_msgSend)((void *)objc_getClass("NSFont"), sel_registerName("fontWithName:size:"), nm, 13.0);
	if (mgr && font) ret = ((R (*)(void *, void *, R, unsigned))objc_msgSend)(mgr, sel_registerName("convertFont:toHaveTrait:"), font, 0);
	if (mgr) retnil = ((R (*)(void *, void *, R, unsigned))objc_msgSend)(mgr, sel_registerName("convertFont:toHaveTrait:"), (R)0, 0);
	printf("FONTCVT-R mgr=%s ret=%s retnil=%s\n",
		mgr ? "nonnil" : "NIL", ret ? "nonnil" : "NIL", retnil ? "nonnil" : "NIL");
	printf("FONTCVT-DONE\n");
	fflush(stdout);
	return 0;
}