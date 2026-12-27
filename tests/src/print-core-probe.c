/* print-core-probe: PrintCore objects behind ApplicationServices.
 *
 * Exercises the entry points Chrome uses: session/settings/page-format
 * objects, printers, paper list, scale-adjusted and unadjusted rectangles,
 * page range, destination, and a one-page PDF document. Every entry point
 * is checked before use: an entry the guest image does not export is a
 * separate FAIL, and every case that depends on it is FAIL too.
 *
 * START_PRINT_CORE_PROBE
 * MODULE: tests/src/print-core-probe.c
 * INTERFACE: sh build-freebsd/guest-probe.sh print-core-probe 60
 * PRINTS: PRINT-CORE <case> ok|FAIL, then PROBE-OK print-core-probe: N cases or
 *   PROBE-FAIL print-core-probe: F of N cases failed; exit 0 / 1.
 * END_PRINT_CORE_PROBE
 * PROBE-LINK: System/Library/Frameworks/ApplicationServices.framework/Versions/A/ApplicationServices
 * PROBE-LINK: System/Library/Frameworks/AppKit.framework/Versions/C/AppKit
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AS_PATH "/System/Library/Frameworks/ApplicationServices.framework/Versions/A/ApplicationServices"
#define CF_PATH "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"
#define AK_PATH "/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit"
#define OBJC_PATH "/usr/lib/libobjc.A.dylib"

#define UTF8 0x08000100
#define NOERR 0
#define DEST_PRINTER 1
#define DEST_FILE 2
#define ORIENT_PORTRAIT 1
#define ORIENT_LANDSCAPE 2

typedef void *Ref;
typedef unsigned int U32;
typedef unsigned char Bool;
typedef int OS;
typedef unsigned short PMDest;
typedef struct { double top, left, bottom, right; } Rect;

static int g_failed, g_total;
static void check(const char *name, int ok)
{
	printf("PRINT-CORE %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	g_total++;
	g_failed += !ok;
}

/* ---- entry-point presence (dlsym) ---- */
static int have[256];
#define E(n) have[(unsigned char)n[0] + (unsigned char)n[1] * 37]

static Ref (*pPMCreateSession)(Ref *);
static OS (*pPMCreatePrintSettings)(Ref *);
static OS (*pPMCreatePageFormat)(Ref *);
static OS (*pPMSessionDefaultPrintSettings)(Ref, Ref);
static OS (*pPMSessionDefaultPageFormat)(Ref, Ref);
static OS (*pPMRelease)(Ref);
static OS (*pPMSetOrientation)(Ref, U32, Bool);
static OS (*pPMGetOrientation)(Ref, U32 *);
static OS (*pPMSetAdjustedPaperRect)(Ref, const Rect *);
static OS (*pPMSetAdjustedPageRect)(Ref, const Rect *);
static OS (*pPMGetAdjustedPaperRect)(Ref, Rect *);
static OS (*pPMGetAdjustedPageRect)(Ref, Rect *);
static OS (*pPMGetUnadjustedPaperRect)(Ref, Rect *);
static OS (*pPMGetUnadjustedPageRect)(Ref, Rect *);
static OS (*pPMSetScale)(Ref, double);
static OS (*pPMGetScale)(Ref, double *);
static OS (*pPMGetPageFormatPaper)(Ref, Ref *);
static OS (*pPMPaperGetWidth)(Ref, double *);
static OS (*pPMPaperGetHeight)(Ref, double *);
static OS (*pPMPaperGetID)(Ref, Ref *);
static OS (*pPMPaperCreateCustom)(Ref, Ref, Ref, double, double, const Rect *, Ref *);
static OS (*pPMCreatePageFormatWithPMPaper)(Ref *, Ref);
static Ref (*pPMPrinterCreateFromPrinterID)(Ref);
static OS (*pPMPrinterGetPaperList)(Ref, Ref *);
static OS (*pPMPaperGetName)(Ref, Ref *);
static Ref (*pPMPrinterGetID)(Ref);
static Ref (*pPMPrinterGetName)(Ref);
static OS (*pPMSessionSetCurrentPMPrinter)(Ref, Ref);
static OS (*pPMSessionGetCurrentPrinter)(Ref, Ref *);
static OS (*pPMSessionSetDestination)(Ref, Ref, PMDest, Ref, Ref);
static OS (*pPMSessionBeginCGDocumentNoDialog)(Ref, Ref, Ref);
static OS (*pPMSessionBeginPageNoDialog)(Ref, Ref, const Rect *);
static OS (*pPMSessionGetCGGraphicsContext)(Ref, Ref *);
static OS (*pPMSessionEndPageNoDialog)(Ref);
static OS (*pPMSessionEndDocumentNoDialog)(Ref);
static OS (*pPMSetPageRange)(Ref, U32, U32);
static OS (*pPMGetPageRange)(Ref, U32 *, U32 *);
static OS (*pPMSetCopies)(Ref, U32, Bool);
static OS (*pPMGetCopies)(Ref, U32 *);
static OS (*pPMGetFirstPage)(Ref, U32 *);
static OS (*pPMGetLastPage)(Ref, U32 *);
static OS (*pPMSessionCopyDestinationLocation)(Ref, Ref, Ref *);
/* CoreFoundation */
static Ref (*pCFStringCreate)(Ref, const char *, U32);
static void (*pCFRelease)(Ref);
static long (*pCFStringCompare)(Ref, Ref, unsigned long);
static Ref (*pCFURLCreateFile)(Ref, const unsigned char *, long, Bool);
static long (*pCFArrayGetCount)(Ref);
static Ref (*pCFArrayGetValueAtIndex)(Ref, long);
/* CoreGraphics */
static void (*pCGSetRGBFillColor)(Ref, double, double, double, double);
static void (*pCGFillRect)(Ref, Rect);
/* AppKit via objc_msgSend */
static void *(*p_objc_msgSend)(void *, void *, ...);
static void *(*p_objc_getClass)(const char *);
static void *(*p_sel_registerName)(const char *);
static void *(*p_sharedPrintInfo)(void);
static void *(*p_PMPrintSession)(void *);
static void *(*p_PMPrintSettings)(void *);
static void *(*p_PMPageFormat)(void *);
static int (*p_respondsToSelector)(void *, void *);
static void *(*p_updateFromPMPageFormat)(void *);

static int load_entry(Ref *slot, void *h, const char *name)
{
	*(void **)slot = dlsym(h, name);
	return *slot != 0;
}

static void load_all(void *as, void *cf, void *ak, void *objc)
{
	load_entry((Ref *)&pPMCreateSession, as, "PMCreateSession");
	load_entry((Ref *)&pPMCreatePrintSettings, as, "PMCreatePrintSettings");
	load_entry((Ref *)&pPMCreatePageFormat, as, "PMCreatePageFormat");
	load_entry((Ref *)&pPMSessionDefaultPrintSettings, as, "PMSessionDefaultPrintSettings");
	load_entry((Ref *)&pPMSessionDefaultPageFormat, as, "PMSessionDefaultPageFormat");
	load_entry((Ref *)&pPMRelease, as, "PMRelease");
	load_entry((Ref *)&pPMSetOrientation, as, "PMSetOrientation");
	load_entry((Ref *)&pPMGetOrientation, as, "PMGetOrientation");
	load_entry((Ref *)&pPMSetAdjustedPaperRect, as, "PMSetAdjustedPaperRect");
	load_entry((Ref *)&pPMSetAdjustedPageRect, as, "PMSetAdjustedPageRect");
	load_entry((Ref *)&pPMGetAdjustedPaperRect, as, "PMGetAdjustedPaperRect");
	load_entry((Ref *)&pPMGetAdjustedPageRect, as, "PMGetAdjustedPageRect");
	load_entry((Ref *)&pPMGetUnadjustedPaperRect, as, "PMGetUnadjustedPaperRect");
	load_entry((Ref *)&pPMGetUnadjustedPageRect, as, "PMGetUnadjustedPageRect");
	load_entry((Ref *)&pPMSetScale, as, "PMSetScale");
	load_entry((Ref *)&pPMGetScale, as, "PMGetScale");
	load_entry((Ref *)&pPMGetPageFormatPaper, as, "PMGetPageFormatPaper");
	load_entry((Ref *)&pPMPaperGetWidth, as, "PMPaperGetWidth");
	load_entry((Ref *)&pPMPaperGetHeight, as, "PMPaperGetHeight");
	load_entry((Ref *)&pPMPaperGetID, as, "PMPaperGetID");
	load_entry((Ref *)&pPMPaperCreateCustom, as, "PMPaperCreateCustom");
	load_entry((Ref *)&pPMCreatePageFormatWithPMPaper, as, "PMCreatePageFormatWithPMPaper");
	load_entry((Ref *)&pPMPrinterCreateFromPrinterID, as, "PMPrinterCreateFromPrinterID");
	load_entry((Ref *)&pPMPrinterGetPaperList, as, "PMPrinterGetPaperList");
	load_entry((Ref *)&pPMPaperGetName, as, "PMPaperGetName");
	load_entry((Ref *)&pPMPrinterGetID, as, "PMPrinterGetID");
	load_entry((Ref *)&pPMPrinterGetName, as, "PMPrinterGetName");
	load_entry((Ref *)&pPMSessionSetCurrentPMPrinter, as, "PMSessionSetCurrentPMPrinter");
	load_entry((Ref *)&pPMSessionGetCurrentPrinter, as, "PMSessionGetCurrentPrinter");
	load_entry((Ref *)&pPMSessionSetDestination, as, "PMSessionSetDestination");
	load_entry((Ref *)&pPMSessionBeginCGDocumentNoDialog, as, "PMSessionBeginCGDocumentNoDialog");
	load_entry((Ref *)&pPMSessionBeginPageNoDialog, as, "PMSessionBeginPageNoDialog");
	load_entry((Ref *)&pPMSessionGetCGGraphicsContext, as, "PMSessionGetCGGraphicsContext");
	load_entry((Ref *)&pPMSessionEndPageNoDialog, as, "PMSessionEndPageNoDialog");
	load_entry((Ref *)&pPMSessionEndDocumentNoDialog, as, "PMSessionEndDocumentNoDialog");
	load_entry((Ref *)&pPMSetPageRange, as, "PMSetPageRange");
	load_entry((Ref *)&pPMGetPageRange, as, "PMGetPageRange");
	load_entry((Ref *)&pPMSetCopies, as, "PMSetCopies");
	load_entry((Ref *)&pPMGetCopies, as, "PMGetCopies");
	load_entry((Ref *)&pPMGetFirstPage, as, "PMGetFirstPage");
	load_entry((Ref *)&pPMGetLastPage, as, "PMGetLastPage");
	load_entry((Ref *)&pPMSessionCopyDestinationLocation, as, "PMSessionCopyDestinationLocation");

	load_entry((Ref *)&pCFStringCreate, cf, "CFStringCreateWithCString");
	load_entry((Ref *)&pCFRelease, cf, "CFRelease");
	load_entry((Ref *)&pCFStringCompare, cf, "CFStringCompare");
	load_entry((Ref *)&pCFURLCreateFile, cf, "CFURLCreateFromFileSystemRepresentation");
	load_entry((Ref *)&pCFArrayGetCount, cf, "CFArrayGetCount");
	load_entry((Ref *)&pCFArrayGetValueAtIndex, cf, "CFArrayGetValueAtIndex");

	if (ak) {
		*(void **)&pCGSetRGBFillColor = dlsym(ak, "CGContextSetRGBFillColor");
		*(void **)&pCGFillRect = dlsym(ak, "CGContextFillRect");
	}

	if (objc) {
		p_objc_msgSend = (void *(*)(void *, void *, ...))dlsym(objc, "objc_msgSend");
		p_objc_getClass = (void *(*)(const char *))dlsym(objc, "objc_getClass");
		p_sel_registerName = (void *(*)(const char *))dlsym(objc, "sel_registerName");
	}
}

static Ref cfstr(const char *s) { return pCFStringCreate ? pCFStringCreate(0, s, UTF8) : 0; }

static void case_entry(void)
{
	check("entry-PMCreateSession", pPMCreateSession != 0);
	check("entry-PMCreatePrintSettings", pPMCreatePrintSettings != 0);
	check("entry-PMCreatePageFormat", pPMCreatePageFormat != 0);
	check("entry-PMSessionDefaultPrintSettings", pPMSessionDefaultPrintSettings != 0);
	check("entry-PMSessionDefaultPageFormat", pPMSessionDefaultPageFormat != 0);
	check("entry-PMRelease", pPMRelease != 0);
	check("entry-PMSetOrientation", pPMSetOrientation != 0);
	check("entry-PMGetOrientation", pPMGetOrientation != 0);
	check("entry-PMSetAdjustedPaperRect", pPMSetAdjustedPaperRect != 0);
	check("entry-PMSetAdjustedPageRect", pPMSetAdjustedPageRect != 0);
	check("entry-PMGetAdjustedPaperRect", pPMGetAdjustedPaperRect != 0);
	check("entry-PMGetAdjustedPageRect", pPMGetAdjustedPageRect != 0);
	check("entry-PMGetUnadjustedPaperRect", pPMGetUnadjustedPaperRect != 0);
	check("entry-PMGetUnadjustedPageRect", pPMGetUnadjustedPageRect != 0);
	check("entry-PMSetScale", pPMSetScale != 0);
	check("entry-PMGetScale", pPMGetScale != 0);
	check("entry-PMGetPageFormatPaper", pPMGetPageFormatPaper != 0);
	check("entry-PMPaperGetWidth", pPMPaperGetWidth != 0);
	check("entry-PMPaperGetHeight", pPMPaperGetHeight != 0);
	check("entry-PMPaperGetID", pPMPaperGetID != 0);
	check("entry-PMPaperCreateCustom", pPMPaperCreateCustom != 0);
	check("entry-PMCreatePageFormatWithPMPaper", pPMCreatePageFormatWithPMPaper != 0);
	check("entry-PMPrinterCreateFromPrinterID", pPMPrinterCreateFromPrinterID != 0);
	check("entry-PMPrinterGetPaperList", pPMPrinterGetPaperList != 0);
	check("entry-PMPaperGetName", pPMPaperGetName != 0);
	check("entry-PMPrinterGetID", pPMPrinterGetID != 0);
	check("entry-PMPrinterGetName", pPMPrinterGetName != 0);
	check("entry-PMSessionSetCurrentPMPrinter", pPMSessionSetCurrentPMPrinter != 0);
	check("entry-PMSessionGetCurrentPrinter", pPMSessionGetCurrentPrinter != 0);
	check("entry-PMSessionSetDestination", pPMSessionSetDestination != 0);
	check("entry-PMSessionBeginCGDocumentNoDialog", pPMSessionBeginCGDocumentNoDialog != 0);
	check("entry-PMSessionBeginPageNoDialog", pPMSessionBeginPageNoDialog != 0);
	check("entry-PMSessionGetCGGraphicsContext", pPMSessionGetCGGraphicsContext != 0);
	check("entry-PMSessionEndPageNoDialog", pPMSessionEndPageNoDialog != 0);
	check("entry-PMSessionEndDocumentNoDialog", pPMSessionEndDocumentNoDialog != 0);
	check("entry-PMSetPageRange", pPMSetPageRange != 0);
	check("entry-PMGetPageRange", pPMGetPageRange != 0);
	check("entry-PMSetCopies", pPMSetCopies != 0);
	check("entry-PMGetCopies", pPMGetCopies != 0);
	check("entry-PMGetFirstPage", pPMGetFirstPage != 0);
	check("entry-PMGetLastPage", pPMGetLastPage != 0);
	check("entry-PMSessionCopyDestinationLocation", pPMSessionCopyDestinationLocation != 0);
	check("entry-CFStringCreateWithCString", pCFStringCreate != 0);
	check("entry-CFRelease", pCFRelease != 0);
	check("entry-CFStringCompare", pCFStringCompare != 0);
	check("entry-CFURLCreateFromFileSystemRepresentation", pCFURLCreateFile != 0);
	check("entry-CFArrayGetCount", pCFArrayGetCount != 0);
	check("entry-CFArrayGetValueAtIndex", pCFArrayGetValueAtIndex != 0);
	check("entry-objc_msgSend", p_objc_msgSend != 0);
	check("entry-objc_getClass", p_objc_getClass != 0);
	check("entry-sel_registerName", p_sel_registerName != 0);
}

/* One sheet of the list, read through its own getters: a list whose callbacks lose the sheets fails here. */
static int sheet_is(Ref list, long index, const char *id, double width, double height)
{
	Ref paper = pCFArrayGetValueAtIndex(list, index), got = 0, want = cfstr(id);
	double w = 0, h = 0;
	int same = paper && want && pPMPaperGetID(paper, &got) == NOERR && got &&
	    pCFStringCompare(got, want, 0) == 0;
	same = same && pPMPaperGetWidth(paper, &w) == NOERR && pPMPaperGetHeight(paper, &h) == NOERR;
	if (want) pCFRelease(want);
	printf("PRINT-CORE sheet %ld paper=%p size=%gx%g (want %s %gx%g)\n", index, paper, w, h, id, width, height);
	return same && w > width - 0.01 && w < width + 0.01 && h > height - 0.01 && h < height + 0.01;
}

static void case_paper_list(void)
{
	if (!pPMPrinterCreateFromPrinterID || !pPMPrinterGetPaperList || !pPMPaperGetID || !pPMPaperGetWidth ||
	    !pPMPaperGetHeight || !pPMRelease || !pCFArrayGetCount || !pCFArrayGetValueAtIndex ||
	    !pCFStringCompare || !pCFRelease) {
		check("paper-list-alive", 0);
		return;
	}
	Ref pid = cfstr("TestPrinter");
	Ref pr = pPMPrinterCreateFromPrinterID(pid);
	int alive = pr != 0;

	/* The printer owns the list, so reading it twice gives the same sheets. */
	for (int pass = 0; alive && pass < 2; pass++) {
		Ref list = 0;
		alive = pPMPrinterGetPaperList(pr, &list) == NOERR && list && pCFArrayGetCount(list) == 2 &&
		    sheet_is(list, 0, "na-letter", 612.0, 792.0) && sheet_is(list, 1, "iso-a4", 595.276, 841.89);
	}
	if (pr) pPMRelease(pr);
	pCFRelease(pid);
	check("paper-list-alive", alive);
}

static void case_setter_keeps_paper(void)
{
	if (!pPMPaperCreateCustom || !pPMCreatePageFormatWithPMPaper ||
	    !pPMSetAdjustedPaperRect || !pPMGetUnadjustedPaperRect ||
	    !pPMRelease || !pCFRelease) {
		check("setter-keeps-paper", 0);
		return;
	}
	Rect m = {36, 36, 36, 36};
	Ref pidS = cfstr("iso-a4"), nmS = cfstr("A4");
	Ref paper = 0, fmt1 = 0, fmt2 = 0;
	Rect r1, r2;
	int ok = 1;

	if (pPMPaperCreateCustom(0, pidS, nmS, 595.276, 841.89, &m, &paper) != NOERR || !paper) ok = 0;
	if (ok && pPMCreatePageFormatWithPMPaper(&fmt1, paper) != NOERR || !fmt1) ok = 0;
	if (ok && pPMCreatePageFormatWithPMPaper(&fmt2, paper) != NOERR || !fmt2) ok = 0;

	if (ok) {
		Rect adj = {0, 0, 595.276, 841.89};
		if (pPMSetAdjustedPaperRect(fmt1, &adj) != NOERR) ok = 0;
		memset(&r1, 0, sizeof(r1));
		if (pPMGetUnadjustedPaperRect(fmt1, &r1) != NOERR) ok = 0;
		memset(&r2, 0, sizeof(r2));
		if (pPMGetUnadjustedPaperRect(fmt2, &r2) != NOERR) ok = 0;
		if (ok && (r2.right - r2.left <= 594.0 || r2.right - r2.left >= 596.0 ||
			   r2.bottom - r2.top <= 841.0 || r2.bottom - r2.top >= 843.0)) ok = 0;
	}

	if (fmt1) pPMRelease(fmt1);
	if (fmt2) pPMRelease(fmt2);
	if (paper) pPMRelease(paper);
	pCFRelease(pidS);
	pCFRelease(nmS);
	check("setter-keeps-paper", ok);
}

static void case_adjusted_landscape(void)
{
	if (!pPMCreatePageFormat || !pPMSetOrientation || !pPMGetOrientation ||
	    !pPMGetAdjustedPaperRect || !pPMGetUnadjustedPaperRect || !pPMRelease) {
		check("adjusted-landscape", 0);
		return;
	}
	Ref fmt = 0;
	Rect adjBefore, adjAfter, unBefore, unAfter;
	int ok = 1;
	if (pPMCreatePageFormat(&fmt) != NOERR || !fmt) ok = 0;
	if (ok && pPMGetAdjustedPaperRect(fmt, &adjBefore) != NOERR) ok = 0;
	if (ok && pPMGetUnadjustedPaperRect(fmt, &unBefore) != NOERR) ok = 0;
	if (ok && pPMSetOrientation(fmt, ORIENT_LANDSCAPE, 0) != NOERR) ok = 0;
	if (ok && pPMGetAdjustedPaperRect(fmt, &adjAfter) != NOERR) ok = 0;
	if (ok && pPMGetUnadjustedPaperRect(fmt, &unAfter) != NOERR) ok = 0;
	if (ok) {
		double aw = adjBefore.right - adjBefore.left;
		double ah = adjBefore.bottom - adjBefore.top;
		double aw2 = adjAfter.right - adjAfter.left;
		double ah2 = adjAfter.bottom - adjAfter.top;
		if (!(aw2 > ah * 0.9 && aw2 < ah * 1.1 && ah2 > aw * 0.9 && ah2 < aw * 1.1)) ok = 0;
		double uw = unBefore.right - unBefore.left;
		double uh = unBefore.bottom - unBefore.top;
		double uw2 = unAfter.right - unAfter.left;
		double uh2 = unAfter.bottom - unAfter.top;
		if (!(uw2 > uw * 0.99 && uw2 < uw * 1.01 && uh2 > uh * 0.99 && uh2 < uh * 1.01)) ok = 0;
	}
	if (fmt) pPMRelease(fmt);
	check("adjusted-landscape", ok);
}

static void case_all_pages(void)
{
	if (!pPMCreatePrintSettings || !pPMSetPageRange || !pPMGetPageRange || !pPMRelease) {
		check("all-pages", 0);
		return;
	}
	Ref s = 0;
	U32 min = 0, max = 0;
	int ok = 1;
	if (pPMCreatePrintSettings(&s) != NOERR || !s) ok = 0;
	if (ok && pPMSetPageRange(s, 1, 0xFFFFFFFFu) != NOERR) ok = 0;
	if (ok && pPMGetPageRange(s, &min, &max) != NOERR) ok = 0;
	if (ok && (min != 1 || max != 0xFFFFFFFFu)) ok = 0;
	if (s) pPMRelease(s);
	check("all-pages", ok);
}

static void case_no_location(void)
{
	if (!pPMCreateSession || !pPMCreatePrintSettings || !pPMRelease ||
	    !pPMSessionCopyDestinationLocation) {
		check("no-location", 0);
		return;
	}
	Ref session = 0, settings = 0, loc = 0;
	int ok = 1;
	if (pPMCreateSession(&session) != NOERR || !session) ok = 0;
	if (ok && pPMCreatePrintSettings(&settings) != NOERR || !settings) ok = 0;
	if (ok) {
		OS e = pPMSessionCopyDestinationLocation(session, settings, &loc);
		if (e != NOERR || loc != 0) ok = 0;
	}
	if (settings) pPMRelease(settings);
	if (session) pPMRelease(session);
	check("no-location", ok);
}

static void case_no_printer(void)
{
	if (!pPMCreateSession || !pPMCreatePrintSettings || !pPMCreatePageFormat ||
	    !pPMSessionSetDestination || !pPMSessionBeginCGDocumentNoDialog || !pPMRelease) {
		check("no-printer", 0);
		return;
	}
	Ref session = 0, settings = 0, fmt = 0;
	int ok = 1;
	if (pPMCreateSession(&session) != NOERR || !session) ok = 0;
	if (ok && pPMCreatePrintSettings(&settings) != NOERR || !settings) ok = 0;
	if (ok && pPMCreatePageFormat(&fmt) != NOERR || !fmt) ok = 0;
	if (ok) {
		if (pPMSessionSetDestination(session, settings, DEST_PRINTER, 0, 0) != NOERR) ok = 0;
		OS e = pPMSessionBeginCGDocumentNoDialog(session, settings, fmt);
		if (e != -30872) ok = 0;
	}
	if (fmt) pPMRelease(fmt);
	if (settings) pPMRelease(settings);
	if (session) pPMRelease(session);
	check("no-printer", ok);
}

static void case_file_document(void)
{
	const char *path = "/tmp/print-core-probe.pdf";
	Ref session = 0, settings = 0, fmt = 0, url = 0, ctx = 0;
	Rect media = {0, 0, 612, 792};
	int ok = 1;
	remove(path);

	if (!pPMCreateSession || !pPMCreatePrintSettings || !pPMCreatePageFormat ||
	    !pPMSessionDefaultPrintSettings || !pPMSessionDefaultPageFormat ||
	    !pPMSessionSetDestination || !pCFURLCreateFile ||
	    !pPMSessionBeginCGDocumentNoDialog || !pPMSessionBeginPageNoDialog ||
	    !pPMSessionGetCGGraphicsContext || !pPMSessionEndPageNoDialog ||
	    !pPMSessionEndDocumentNoDialog || !pPMRelease || !pCFRelease) {
		check("file-document", 0);
		return;
	}

	if (pPMCreateSession(&session) != NOERR || !session) ok = 0;
	if (ok && pPMCreatePrintSettings(&settings) != NOERR || !settings) ok = 0;
	if (ok && pPMCreatePageFormat(&fmt) != NOERR || !fmt) ok = 0;
	if (ok) {
		pPMSessionDefaultPrintSettings(session, settings);
		pPMSessionDefaultPageFormat(session, fmt);
	}
	if (ok) {
		url = pCFURLCreateFile(0, (const unsigned char *)path, (long)strlen(path), 0);
		if (pPMSessionSetDestination(session, settings, DEST_FILE, 0, url) != NOERR) ok = 0;
	}
	if (ok && pPMSessionBeginCGDocumentNoDialog(session, settings, fmt) != NOERR) ok = 0;
	if (ok && pPMSessionBeginPageNoDialog(session, fmt, &media) != NOERR) ok = 0;
	if (ok && pPMSessionGetCGGraphicsContext(session, &ctx) == NOERR && ctx &&
	    pCGSetRGBFillColor && pCGFillRect) {
		pCGSetRGBFillColor(ctx, 0, 0, 0, 1);
		pCGFillRect(ctx, (Rect){72, 72, 100, 100});
	}
	if (ok && pPMSessionEndPageNoDialog(session) != NOERR) ok = 0;
	if (ok && pPMSessionEndDocumentNoDialog(session) != NOERR) ok = 0;

	FILE *f = fopen(path, "rb");
	char buf[5] = {0};
	size_t n = 0;
	if (f) { n = fread(buf, 1, 5, f); fclose(f); }
	if (ok && !(n == 5 && memcmp(buf, "%PDF-", 5) == 0)) ok = 0;

	remove(path);
	if (url) pCFRelease(url);
	if (fmt) pPMRelease(fmt);
	if (settings) pPMRelease(settings);
	if (session) pPMRelease(session);
	check("file-document", ok);
}

static void case_scale_keeps_paper(void)
{
	if (!p_objc_msgSend || !p_objc_getClass || !p_sel_registerName ||
	    !pPMSetScale || !pPMRelease) {
		check("scale-keeps-paper", 0);
		return;
	}
#define S(x) p_sel_registerName(x)
#define C(x) p_objc_getClass(x)
#define M(ret, ...) ((ret (*)(void *, void *, ...))p_objc_msgSend)(__VA_ARGS__)
	void *pi = M(void *, M(void *, C("NSPrintInfo"), S("sharedPrintInfo")), S("retain"));
	if (!pi) { check("scale-keeps-paper", 0); return; }
	if (!M(int, pi, S("respondsToSelector:"), S("PMPageFormat"))) {
		M(void, pi, S("release"));
		check("scale-keeps-paper", 0);
		return;
	}
	if (!M(int, pi, S("respondsToSelector:"), S("updateFromPMPageFormat"))) {
		M(void, pi, S("release"));
		check("scale-keeps-paper", 0);
		return;
	}
	void *fmt = M(void *, pi, S("PMPageFormat"));
	if (!fmt) { M(void, pi, S("release")); check("scale-keeps-paper", 0); return; }
	typedef struct { double w, h; } Size2;
	typedef Size2 (*SizeFn)(void *, void *);
	SizeFn sizeFn = (SizeFn)p_objc_msgSend;
	Size2 before = {0, 0}, after = {0, 0};
	int ok = 1;
	if (ok) {
		Size2 s = sizeFn(pi, S("paperSize"));
		before.w = s.w; before.h = s.h;
	}
	if (ok && pPMSetScale(fmt, 50.0) != NOERR) ok = 0;
	void *selUF = S("updateFromPMPageFormat");
	M(void, pi, selUF);
	if (ok) {
		Size2 s = sizeFn(pi, S("paperSize"));
		after.w = s.w; after.h = s.h;
	}
	if (ok) {
		if (!(after.w > before.w - 1.0 && after.w < before.w + 1.0 &&
		      after.h > before.h - 1.0 && after.h < before.h + 1.0)) ok = 0;
	}
	M(void, pi, S("release"));
	check("scale-keeps-paper", ok);
#undef S
#undef C
#undef M
}

static void case_printinfo(void)
{
	if (!p_objc_msgSend || !p_objc_getClass || !p_sel_registerName) {
		check("printinfo", 0);
		return;
	}
#define S(x) p_sel_registerName(x)
#define C(x) p_objc_getClass(x)
#define M(ret, ...) ((ret (*)(void *, void *, ...))p_objc_msgSend)(__VA_ARGS__)

	void *pi = M(void *, M(void *, C("NSPrintInfo"), S("sharedPrintInfo")), S("retain"));
	int haveSession = 0, haveSettings = 0, haveFormat = 0, haveUpdate = 0;

	if (pi) {
		void *selSession = S("PMPrintSession");
		void *selSettings = S("PMPrintSettings");
		void *selFormat = S("PMPageFormat");
		void *selUpdate = S("updateFromPMPageFormat");

		if (M(int, pi, S("respondsToSelector:"), selSession)) {
			void *s = M(void *, pi, selSession);
			haveSession = (s != 0);
		}
		if (M(int, pi, S("respondsToSelector:"), selSettings)) {
			void *s = M(void *, pi, selSettings);
			haveSettings = (s != 0);
		}
		if (M(int, pi, S("respondsToSelector:"), selFormat)) {
			void *f = M(void *, pi, selFormat);
			haveFormat = (f != 0);
		}
		if (M(int, pi, S("respondsToSelector:"), selUpdate)) {
			M(void, pi, selUpdate);
			haveUpdate = 1;
		}
		M(void, pi, S("release"));
	}
	check("printinfo", pi != 0 && haveSession && haveSettings && haveFormat && haveUpdate);
#undef S
#undef C
#undef M
}

static void case_margins_turn(void)
{
	if (!pPMCreatePageFormat || !pPMSetOrientation || !pPMSetAdjustedPaperRect ||
	    !pPMSetAdjustedPageRect || !pPMGetAdjustedPageRect || !pPMGetUnadjustedPageRect ||
	    !pPMRelease) {
		check("margins-turn", 0);
		return;
	}
	Ref fmt = 0;
	Rect adjPage, unAdjPage;
	int ok = 1;
	if (pPMCreatePageFormat(&fmt) != NOERR || !fmt) ok = 0;
	if (ok && pPMSetOrientation(fmt, ORIENT_LANDSCAPE, 0) != NOERR) ok = 0;
	if (ok) {
		Rect adjSheet = {0, 0, 595.276, 841.89};
		if (pPMSetAdjustedPaperRect(fmt, &adjSheet) != NOERR) ok = 0;
	}
	if (ok) {
		Rect adjPageRect = {10, 20, 565.276, 801.89};
		if (pPMSetAdjustedPageRect(fmt, &adjPageRect) != NOERR) ok = 0;
	}
	if (ok && pPMGetAdjustedPageRect(fmt, &adjPage) != NOERR) ok = 0;
	if (ok && pPMGetUnadjustedPageRect(fmt, &unAdjPage) != NOERR) ok = 0;
	if (ok) {
		if (!(adjPage.top >= 9.99 && adjPage.top <= 10.01 &&
		      adjPage.left >= 19.99 && adjPage.left <= 20.01 &&
		      adjPage.bottom >= 565.26 && adjPage.bottom <= 565.28 &&
		      adjPage.right >= 801.88 && adjPage.right <= 801.90)) ok = 0;
		if (!(unAdjPage.top >= 39.99 && unAdjPage.top <= 40.01 &&
		      unAdjPage.left >= 9.99 && unAdjPage.left <= 10.01 &&
		      unAdjPage.bottom >= 821.88 && unAdjPage.bottom <= 821.90 &&
		      unAdjPage.right >= 565.26 && unAdjPage.right <= 565.28)) ok = 0;
	}
	if (fmt) pPMRelease(fmt);
	check("margins-turn", ok);
}

static int is_size(const Rect *r, double width, double height)
{
	double w = r->right - r->left, h = r->bottom - r->top;
	return w > width - 0.02 && w < width + 0.02 && h > height - 0.02 && h < height + 0.02;
}

/* The adjusted rectangle is written in the space of the scale that is set: at 50% two A4 widths are one A4 sheet.
 * A later scale changes what the adjusted rectangle reads, and never the sheet. */
static void case_scale_round_trip(void)
{
	if (!pPMCreatePageFormat || !pPMSetOrientation || !pPMSetAdjustedPaperRect || !pPMSetAdjustedPageRect ||
	    !pPMSetScale || !pPMGetUnadjustedPaperRect || !pPMGetAdjustedPaperRect || !pPMRelease) {
		check("scale-round-trip", 0);
		return;
	}
	static const double scales[3] = { 50.0, 100.0, 50.0 };
	Rect sheet = { 0, 0, 1190.552, 1683.78 }, page = { 20, 40, 1130.552, 1603.78 };
	Ref fmt = 0;
	int ok = pPMCreatePageFormat(&fmt) == NOERR && fmt && pPMSetOrientation(fmt, ORIENT_LANDSCAPE, 0) == NOERR &&
	    pPMSetScale(fmt, scales[0]) == NOERR && pPMSetAdjustedPaperRect(fmt, &sheet) == NOERR &&
	    pPMSetAdjustedPageRect(fmt, &page) == NOERR;

	for (int i = 0; ok && i < 3; i++) {
		double grow = 100.0 / scales[i];
		Rect physical = { 0, 0, 0, 0 }, turned = { 0, 0, 0, 0 };
		ok = pPMSetScale(fmt, scales[i]) == NOERR && pPMGetUnadjustedPaperRect(fmt, &physical) == NOERR &&
		    pPMGetAdjustedPaperRect(fmt, &turned) == NOERR && is_size(&physical, 595.276, 841.89) &&
		    is_size(&turned, 841.89 * grow, 595.276 * grow);
		printf("PRINT-CORE scale %g%% sheet=%gx%g turned=%gx%g\n", scales[i], physical.right, physical.bottom,
		       turned.right, turned.bottom);
	}
	if (fmt) pPMRelease(fmt);
	check("scale-round-trip", ok);
}

static void case_printinfo_writes(void)
{
	if (!p_objc_msgSend || !p_objc_getClass || !p_sel_registerName ||
	    !pPMGetOrientation || !pPMGetAdjustedPageRect || !pPMRelease) {
		check("printinfo-writes", 0);
		return;
	}
#define S(x) p_sel_registerName(x)
#define C(x) p_objc_getClass(x)
#define M(ret, ...) ((ret (*)(void *, void *, ...))p_objc_msgSend)(__VA_ARGS__)
	typedef struct { double w, h; } Size2;
	typedef Size2 (*SizeFn)(void *, void *);
	SizeFn sizeFn = (SizeFn)p_objc_msgSend;

	void *pi = M(void *, M(void *, C("NSPrintInfo"), S("alloc")), S("init"));
	if (!pi) { check("printinfo-writes", 0); return; }
	if (!M(int, pi, S("respondsToSelector:"), S("setOrientation:"))) {
		M(void, pi, S("release"));
		check("printinfo-writes", 0);
		return;
	}
	if (!M(int, pi, S("respondsToSelector:"), S("setTopMargin:"))) {
		M(void, pi, S("release"));
		check("printinfo-writes", 0);
		return;
	}
	M(void, pi, S("setOrientation:"), (void *)(long)1);
	M(void, pi, S("setTopMargin:"), 50.0);

	if (!M(int, pi, S("respondsToSelector:"), S("PMPageFormat"))) {
		M(void, pi, S("release"));
		check("printinfo-writes", 0);
		return;
	}
	if (!M(int, pi, S("respondsToSelector:"), S("updateFromPMPageFormat"))) {
		M(void, pi, S("release"));
		check("printinfo-writes", 0);
		return;
	}
	void *fmt = M(void *, pi, S("PMPageFormat"));
	int ok = 1;
	if (!fmt) { M(void, pi, S("release")); check("printinfo-writes", 0); return; }
	M(void, pi, S("updateFromPMPageFormat"));

	U32 orient = 0;
	if (pPMGetOrientation(fmt, &orient) != NOERR || orient != 2) ok = 0;
	Rect pageRect = {0, 0, 0, 0};
	if (ok && pPMGetAdjustedPageRect(fmt, &pageRect) != NOERR) ok = 0;
	if (ok && !(pageRect.top >= 49.99 && pageRect.top <= 50.01)) ok = 0;
	Size2 ps = sizeFn(pi, S("paperSize"));
	if (ok && !(ps.w >= 791.99 && ps.w <= 792.01 && ps.h >= 611.99 && ps.h <= 612.01)) ok = 0;
	M(void, pi, S("release"));
	check("printinfo-writes", ok);
#undef S
#undef C
#undef M
}

static void case_printinfo_reads(void)
{
	if (!p_objc_msgSend || !p_objc_getClass || !p_sel_registerName ||
	    !pPMSetPageRange || !pPMSetCopies || !pPMSessionDefaultPrintSettings ||
	    !pPMGetCopies || !pPMGetFirstPage || !pPMGetLastPage || !pPMRelease) {
		check("printinfo-reads", 0);
		return;
	}
#define S(x) p_sel_registerName(x)
#define C(x) p_objc_getClass(x)
#define M(ret, ...) ((ret (*)(void *, void *, ...))p_objc_msgSend)(__VA_ARGS__)

	void *pi = M(void *, M(void *, C("NSPrintInfo"), S("sharedPrintInfo")), S("retain"));
	if (!pi) { check("printinfo-reads", 0); return; }
	if (!M(int, pi, S("respondsToSelector:"), S("PMPrintSettings"))) {
		M(void, pi, S("release"));
		check("printinfo-reads", 0);
		return;
	}
	if (!M(int, pi, S("respondsToSelector:"), S("updateFromPMPrintSettings"))) {
		M(void, pi, S("release"));
		check("printinfo-reads", 0);
		return;
	}
	void *settings = M(void *, pi, S("PMPrintSettings"));
	if (!settings) { M(void, pi, S("release")); check("printinfo-reads", 0); return; }
	if (pPMSetPageRange(settings, 2, 5) != NOERR) { M(void, pi, S("release")); check("printinfo-reads", 0); return; }
	if (pPMSetCopies(settings, 3, 0) != NOERR) { M(void, pi, S("release")); check("printinfo-reads", 0); return; }
	M(void, pi, S("updateFromPMPrintSettings"));

	U32 copies = 0, first = 0, last = 0;
	if (pPMGetCopies(settings, &copies) != NOERR || copies != 3) { M(void, pi, S("release")); check("printinfo-reads", 0); return; }
	if (pPMGetFirstPage(settings, &first) != NOERR || first != 2) { M(void, pi, S("release")); check("printinfo-reads", 0); return; }
	if (pPMGetLastPage(settings, &last) != NOERR || last != 5) { M(void, pi, S("release")); check("printinfo-reads", 0); return; }

	void **nsPrintCopies = (void **)dlsym(RTLD_DEFAULT, "NSPrintCopies");
	void *copiesKey = nsPrintCopies ? *nsPrintCopies : 0;
	int allPagesNo = 0;
	if (copiesKey) {
		void *dict = M(void *, pi, S("dictionary"));
		void *copiesVal = dict ? M(void *, dict, S("objectForKey:"), copiesKey) : 0;
		if (copiesVal) {
			typedef int (*IntValueFn)(void *, void *);
			IntValueFn intValue = (IntValueFn)p_objc_msgSend;
			int cv = intValue(copiesVal, S("intValue"));
			allPagesNo = (cv == 3);
		}
		void *allPagesKey = 0;
		void **nsPrintAllPages = (void **)dlsym(RTLD_DEFAULT, "NSPrintAllPages");
		if (nsPrintAllPages) allPagesKey = *nsPrintAllPages;
		if (dict && allPagesKey) {
			void *apVal = M(void *, dict, S("objectForKey:"), allPagesKey);
			if (apVal) {
				typedef int (*BoolValueFn)(void *, void *);
				BoolValueFn boolValue = (BoolValueFn)p_objc_msgSend;
				allPagesNo = allPagesNo && (boolValue(apVal, S("boolValue")) == 0);
			} else {
				allPagesNo = 0;
			}
		} else {
			allPagesNo = 0;
		}
	}
	M(void, pi, S("release"));
	check("printinfo-reads", copies == 3 && first == 2 && last == 5 && allPagesNo);
#undef S
#undef C
#undef M
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	void *as = dlopen(AS_PATH, RTLD_NOW);
	void *cf = dlopen(CF_PATH, RTLD_NOW);
	void *ak = dlopen(AK_PATH, RTLD_NOW);
	void *objc = dlopen(OBJC_PATH, RTLD_NOW | RTLD_GLOBAL);
	if (!as || !cf) {
		printf("PROBE-FAIL print-core-probe cannot load frameworks\n");
		return 1;
	}
	load_all(as, cf, ak, objc);

	case_entry();
	case_paper_list();
	case_setter_keeps_paper();
	case_adjusted_landscape();
	case_all_pages();
	case_no_location();
	case_no_printer();
	case_file_document();
	case_scale_keeps_paper();
	case_printinfo();
	case_margins_turn();
	case_scale_round_trip();
	case_printinfo_writes();
	case_printinfo_reads();

	if (g_failed)
		printf("PROBE-FAIL print-core-probe checks=%d failed=%d\n", g_total, g_failed);
	else
		printf("PROBE-OK print-core-probe checks=%d failed=%d\n", g_total, g_failed);
	return g_failed != 0;
}
