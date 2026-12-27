/*
 This file is part of Darling.
 */
#include "pmcore.h"

#ifndef kPMNoError
#define kPMNoError 0
#endif
#ifndef noErr
#define noErr 0
#endif

typedef OSStatus PMStatus;


#define kPMInvalidParameter_ ((OSStatus)-50)
#define kPMNoDefaultPrinter_ ((OSStatus)-30872)
#define kPMNotImplemented_ ((OSStatus)-30873)

/* Last-page sentinel for "all pages". Apple's PrintCore uses -1 (0xFFFFFFFF);
   NSPrintInfo and the probe compare against the same definition. */
#ifndef kPMPrintAllPages
#define kPMPrintAllPages ((UInt32)0xFFFFFFFFu)
#endif

struct PMBase {
    uint32_t type;
    int32_t retainCount;
};

enum { PM_TYPE_SESSION = 1, PM_TYPE_SETTINGS = 2, PM_TYPE_FORMAT = 3, PM_TYPE_PRINTER = 4, PM_TYPE_PAPER = 5 };

struct OpaquePMPrinter {
    struct PMBase base;
    char *name;
    CFStringRef idCF;
    CFStringRef nameCF;
    CFArrayRef paperList; /* array of PMPaper */
};

struct OpaquePMPaper {
    struct PMBase base;
    char *paperID;
    char *name;
    CFStringRef paperIDCF;
    CFStringRef nameCF;
    double width;
    double height;
    PMPaperMargins margins;
    struct OpaquePMPrinter *printer; /* not retained */
};

struct OpaquePMPrintSettings {
    struct PMBase base;
    UInt32 copies;
    Boolean collate;
    UInt32 firstPage;
    UInt32 lastPage;
    PMDuplexMode duplex;
    double outHRes;
    double outVRes;
    Boolean hasOutRes;
    CFStringRef jobNameCF; /* Get-rule owner: the settings object keeps this string */
    CFMutableDictionaryRef values;
};

struct OpaquePMPageFormat {
    struct PMBase base;
    PMOrientation orientation;
    double scale; /* scale fraction, 1.0 = 100% */
    struct OpaquePMPaper *paper; /* retained; canonical sheet size + margins */
};

struct OpaquePMPrintSession {
    struct PMBase base;
    struct OpaquePMPrinter *currentPrinter; /* retained */
    struct OpaquePMPrintSettings *settings; /* retained */
    struct OpaquePMPageFormat *format; /* retained */
    PMDestinationType destination;
    CFURLRef destinationURL;
    CFStringRef destinationFormat;
    CGContextRef cgContext;
    void *pdfConsumer;
    CFMutableDataRef pdfData;
};

static pthread_mutex_t g_pm_lock = PTHREAD_MUTEX_INITIALIZER;

static void pm_init_base(struct PMBase *b, uint32_t type)
{
    b->type = type;
    b->retainCount = 1;
}

static PMPaper pm_paper_create_internal(const char *paperID, const char *name,
    double w, double h, double mTop, double mLeft, double mBottom, double mRight,
    struct OpaquePMPrinter *printer);

/* The sheets every printer offers; a sheet set by size takes its identifier and name from here. */
static const struct { const char *paperID, *name; double width, height; } pm_known_papers[] = {
    { "na-letter", "US Letter", 612.0, 792.0 },
    { "iso-a4", "A4", 595.276, 841.89 },
};
enum { PM_KNOWN_PAPERS = sizeof(pm_known_papers) / sizeof(pm_known_papers[0]) };

/* An array stores what its retain callback returns, and passes its allocator first. */
static const void *pm_array_retain(CFAllocatorRef allocator, const void *object)
{
    (void)allocator;
    PMRetain((PMObject)object);
    return object;
}

static void pm_array_release(CFAllocatorRef allocator, const void *object)
{
    (void)allocator;
    PMRelease((PMObject)object);
}

static CFArrayRef pm_printer_default_paper_list(struct OpaquePMPrinter *printer)
{
    /* PM objects are not CF objects: CFRetain would change the field at offset 8, so the array gets their own
       retain and release. No equal callback: two sheets are the same when the pointers are. */
    static const CFArrayCallBacks callbacks = { 0, pm_array_retain, pm_array_release, NULL, NULL };
    const void *papers[PM_KNOWN_PAPERS];
    CFIndex count = 0;
    for (int i = 0; i < PM_KNOWN_PAPERS; i++) {
        PMPaper paper = pm_paper_create_internal(pm_known_papers[i].paperID, pm_known_papers[i].name,
            pm_known_papers[i].width, pm_known_papers[i].height, 36, 36, 36, 36, printer);
        if (paper) papers[count++] = paper;
    }
    CFArrayRef list = CFArrayCreate(kCFAllocatorDefault, papers, count, &callbacks);
    /* The array holds its own references. */
    for (CFIndex i = 0; i < count; i++) PMRelease((PMObject)papers[i]);
    return list;
}

static struct OpaquePMPrinter *pm_printer_create(const char *name)
{
    struct OpaquePMPrinter *p = (struct OpaquePMPrinter *)calloc(1, sizeof(struct OpaquePMPrinter));
    if (!p) return NULL;
    pm_init_base(&p->base, PM_TYPE_PRINTER);
    p->name = strdup(name ? name : "Generic Printer");
    p->idCF = CFStringCreateWithCString(kCFAllocatorDefault, p->name, kCFStringEncodingUTF8);
    p->nameCF = CFStringCreateWithCString(kCFAllocatorDefault, p->name, kCFStringEncodingUTF8);
    p->paperList = pm_printer_default_paper_list(p);
    return p;
}

static PMPaper pm_paper_create_internal(const char *paperID, const char *name,
    double w, double h, double mTop, double mLeft, double mBottom, double mRight,
    struct OpaquePMPrinter *printer)
{
    struct OpaquePMPaper *p = (struct OpaquePMPaper *)calloc(1, sizeof(struct OpaquePMPaper));
    if (!p) return NULL;
    pm_init_base(&p->base, PM_TYPE_PAPER);
    p->paperID = strdup(paperID ? paperID : "custom");
    p->name = strdup(name ? name : "Custom");
    p->paperIDCF = CFStringCreateWithCString(kCFAllocatorDefault, p->paperID, kCFStringEncodingUTF8);
    p->nameCF = CFStringCreateWithCString(kCFAllocatorDefault, p->name, kCFStringEncodingUTF8);
    p->width = w;
    p->height = h;
    p->margins.top = mTop;
    p->margins.left = mLeft;
    p->margins.bottom = mBottom;
    p->margins.right = mRight;
    p->printer = printer;
    return p;
}

static void pm_paper_free(struct OpaquePMPaper *p)
{
    if (!p) return;
    if (p->paperIDCF) CFRelease(p->paperIDCF);
    if (p->nameCF) CFRelease(p->nameCF);
    free(p->paperID);
    free(p->name);
    free(p);
}

static void pm_printer_free(struct OpaquePMPrinter *p)
{
    if (!p) return;
    if (p->idCF) CFRelease(p->idCF);
    if (p->nameCF) CFRelease(p->nameCF);
    if (p->paperList) CFRelease(p->paperList);
    free(p->name);
    free(p);
}

static void pm_settings_free(struct OpaquePMPrintSettings *s)
{
    if (!s) return;
    if (s->jobNameCF) CFRelease(s->jobNameCF);
    if (s->values) CFRelease(s->values);
    free(s);
}

static void pm_format_free(struct OpaquePMPageFormat *f)
{
    if (!f) return;
    if (f->paper) PMRelease((PMObject)f->paper);
    free(f);
}

static void pm_session_free(struct OpaquePMPrintSession *s)
{
    if (!s) return;
    if (s->currentPrinter) PMRelease((PMObject)s->currentPrinter);
    if (s->settings) PMRelease((PMObject)s->settings);
    if (s->format) PMRelease((PMObject)s->format);
    if (s->destinationURL) CFRelease(s->destinationURL);
    if (s->destinationFormat) CFRelease(s->destinationFormat);
    if (s->cgContext) { CGContextRelease(s->cgContext); s->cgContext = NULL; }
    if (s->pdfData) { CFRelease(s->pdfData); s->pdfData = NULL; }
    /* pdfConsumer is owned by context in our usage */
    free(s);
}

static struct OpaquePMPrintSettings *pm_settings_create(void)
{
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)calloc(1, sizeof(struct OpaquePMPrintSettings));
    if (!s) return NULL;
    pm_init_base(&s->base, PM_TYPE_SETTINGS);
    s->copies = 1;
    s->collate = true;
    s->firstPage = 1;
    s->lastPage = kPMPrintAllPages;
    s->duplex = kPMDuplexNone;
    s->jobNameCF = CFStringCreateWithCString(kCFAllocatorDefault, "Print Job", kCFStringEncodingUTF8);
    s->values = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    return s;
}

/* Gives the format a sheet it now owns and releases the old one. A format always has a sheet: without a new one
   the old one stays. */
static PMStatus pm_format_take_sheet(struct OpaquePMPageFormat *f, PMPaper sheet)
{
    if (!sheet) return -108;
    if (f->paper) PMRelease((PMObject)f->paper);
    f->paper = (struct OpaquePMPaper *)sheet;
    return kPMNoError;
}

static struct OpaquePMPageFormat *pm_format_create(void)
{
    struct OpaquePMPageFormat *f = (struct OpaquePMPageFormat *)calloc(1, sizeof(struct OpaquePMPageFormat));
    if (!f) return NULL;
    pm_init_base(&f->base, PM_TYPE_FORMAT);
    f->orientation = kPMPortrait;
    f->scale = 1.0;
    /* default US Letter; rects are derived from the paper on read */
    if (pm_format_take_sheet(f, pm_paper_create_internal("na-letter", "US Letter", 612.0, 792.0, 36, 36, 36, 36, NULL))) {
        free(f);
        return NULL;
    }
    return f;
}

static struct OpaquePMPrintSession *pm_session_create(void)
{
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)calloc(1, sizeof(struct OpaquePMPrintSession));
    if (!s) return NULL;
    pm_init_base(&s->base, PM_TYPE_SESSION);
    s->destination = kPMDestinationPrinter;
    s->destinationFormat = CFStringCreateWithCString(kCFAllocatorDefault, "application/pdf", kCFStringEncodingUTF8);
    return s;
}

static Boolean pm_is_type(PMObject obj, uint32_t type)
{
    if (!obj) return false;
    struct PMBase *b = (struct PMBase *)obj;
    return b->type == type;
}

/* --- Public PM API --- */

PMStatus PMRetain(PMObject obj)
{
    if (!obj) return kPMInvalidParameter_;
    struct PMBase *b = (struct PMBase *)obj;
    pthread_mutex_lock(&g_pm_lock);
    b->retainCount++;
    pthread_mutex_unlock(&g_pm_lock);
    return kPMNoError;
}

PMStatus PMRelease(PMObject obj)
{
    if (!obj) return kPMInvalidParameter_;
    struct PMBase *b = (struct PMBase *)obj;
    pthread_mutex_lock(&g_pm_lock);
    b->retainCount--;
    int32_t rc = b->retainCount;
    pthread_mutex_unlock(&g_pm_lock);
    if (rc > 0) return kPMNoError;
    switch (b->type) {
        case PM_TYPE_SESSION: pm_session_free((struct OpaquePMPrintSession *)obj); break;
        case PM_TYPE_SETTINGS: pm_settings_free((struct OpaquePMPrintSettings *)obj); break;
        case PM_TYPE_FORMAT: pm_format_free((struct OpaquePMPageFormat *)obj); break;
        case PM_TYPE_PRINTER: pm_printer_free((struct OpaquePMPrinter *)obj); break;
        case PM_TYPE_PAPER: pm_paper_free((struct OpaquePMPaper *)obj); break;
        default: free(obj); break;
    }
    return kPMNoError;
}

PMStatus PMCreateSession(PMPrintSession *outSession)
{
    if (!outSession) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = pm_session_create();
    if (!s) return -108; /* memFullErr */
    *outSession = s;
    return kPMNoError;
}

PMStatus PMCreatePrintSettings(PMPrintSettings *outSettings)
{
    if (!outSettings) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = pm_settings_create();
    if (!s) return -108;
    *outSettings = s;
    return kPMNoError;
}

PMStatus PMCreatePageFormat(PMPageFormat *outFormat)
{
    if (!outFormat) return kPMInvalidParameter_;
    struct OpaquePMPageFormat *f = pm_format_create();
    if (!f) return -108;
    *outFormat = f;
    return kPMNoError;
}

PMStatus PMSessionDefaultPrintSettings(PMPrintSession session, PMPrintSettings settings)
{
    if (!pm_is_type(session, PM_TYPE_SESSION) || !pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)settings;
    s->copies = 1;
    s->collate = true;
    s->firstPage = 1;
    s->lastPage = kPMPrintAllPages;
    s->duplex = kPMDuplexNone;
    s->outHRes = 0;
    s->outVRes = 0;
    s->hasOutRes = false;
    if (s->jobNameCF) { CFRelease(s->jobNameCF); s->jobNameCF = NULL; }
    s->jobNameCF = CFStringCreateWithCString(kCFAllocatorDefault, "Print Job", kCFStringEncodingUTF8);
    if (s->values) { CFRelease(s->values); s->values = NULL; }
    s->values = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    return kPMNoError;
}

PMStatus PMSessionDefaultPageFormat(PMPrintSession session, PMPageFormat format)
{
    if (!pm_is_type(session, PM_TYPE_SESSION) || !pm_is_type(format, PM_TYPE_FORMAT)) return kPMInvalidParameter_;
    struct OpaquePMPageFormat *f = (struct OpaquePMPageFormat *)format;
    f->orientation = kPMPortrait;
    f->scale = 1.0;
    /* Defaults restore the physical sheet too, not just the orientation/scale. */
    return pm_format_take_sheet(f, pm_paper_create_internal("na-letter", "US Letter", 612.0, 792.0, 36, 36, 36, 36, NULL));
}

PMStatus PMSessionValidatePrintSettings(PMPrintSession session, PMPrintSettings settings, Boolean *changed)
{
    if (!pm_is_type(session, PM_TYPE_SESSION) || !pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    if (changed) *changed = false;
    return kPMNoError;
}

PMStatus PMSessionValidatePageFormat(PMPrintSession session, PMPageFormat format, Boolean *changed)
{
    if (!pm_is_type(session, PM_TYPE_SESSION) || !pm_is_type(format, PM_TYPE_FORMAT)) return kPMInvalidParameter_;
    if (changed) *changed = false;
    return kPMNoError;
}

PMStatus PMCopyPrintSettings(PMPrintSettings src, PMPrintSettings dest)
{
    if (!pm_is_type(src, PM_TYPE_SETTINGS) || !pm_is_type(dest, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)src;
    struct OpaquePMPrintSettings *d = (struct OpaquePMPrintSettings *)dest;
    /* Copying an object onto itself is already done; the field-by-field path below
       would release the job name/values and then read them back from the same object. */
    if (s == d) return kPMNoError;
    d->copies = s->copies;
    d->collate = s->collate;
    d->firstPage = s->firstPage;
    d->lastPage = s->lastPage;
    d->duplex = s->duplex;
    d->outHRes = s->outHRes;
    d->outVRes = s->outVRes;
    d->hasOutRes = s->hasOutRes;
    if (d->jobNameCF) { CFRelease(d->jobNameCF); d->jobNameCF = NULL; }
    d->jobNameCF = s->jobNameCF ? (CFStringRef)CFRetain(s->jobNameCF)
                                : CFStringCreateWithCString(kCFAllocatorDefault, "Print Job", kCFStringEncodingUTF8);
    if (d->values) CFRelease(d->values);
    d->values = s->values ? (CFMutableDictionaryRef)CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, s->values) : CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    return kPMNoError;
}

PMStatus PMCopyPageFormat(PMPageFormat src, PMPageFormat dest)
{
    if (!pm_is_type(src, PM_TYPE_FORMAT) || !pm_is_type(dest, PM_TYPE_FORMAT)) return kPMInvalidParameter_;
    struct OpaquePMPageFormat *s = (struct OpaquePMPageFormat *)src;
    struct OpaquePMPageFormat *d = (struct OpaquePMPageFormat *)dest;
    d->orientation = s->orientation;
    d->scale = s->scale;
    struct OpaquePMPaper *sp = s->paper;
    if (sp) PMRetain((PMObject)sp);
    if (d->paper) PMRelease((PMObject)d->paper);
    d->paper = sp;
    return kPMNoError;
}

PMStatus PMGetFirstPage(PMPrintSettings settings, UInt32 *first)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !first) return kPMInvalidParameter_;
    *first = ((struct OpaquePMPrintSettings *)settings)->firstPage;
    return kPMNoError;
}
PMStatus PMSetFirstPage(PMPrintSettings settings, UInt32 first, Boolean lock)
{
    (void)lock;
    if (!pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    ((struct OpaquePMPrintSettings *)settings)->firstPage = first;
    return kPMNoError;
}
PMStatus PMGetLastPage(PMPrintSettings settings, UInt32 *last)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !last) return kPMInvalidParameter_;
    *last = ((struct OpaquePMPrintSettings *)settings)->lastPage;
    return kPMNoError;
}
PMStatus PMSetLastPage(PMPrintSettings settings, UInt32 last, Boolean lock)
{
    (void)lock;
    if (!pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    ((struct OpaquePMPrintSettings *)settings)->lastPage = last;
    return kPMNoError;
}
PMStatus PMGetPageRange(PMPrintSettings settings, UInt32 *minPage, UInt32 *maxPage)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !minPage || !maxPage) return kPMInvalidParameter_;
    *minPage = ((struct OpaquePMPrintSettings *)settings)->firstPage;
    *maxPage = ((struct OpaquePMPrintSettings *)settings)->lastPage;
    return kPMNoError;
}
PMStatus PMSetPageRange(PMPrintSettings settings, UInt32 minPage, UInt32 maxPage)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    ((struct OpaquePMPrintSettings *)settings)->firstPage = minPage;
    ((struct OpaquePMPrintSettings *)settings)->lastPage = maxPage;
    return kPMNoError;
}
PMStatus PMGetCopies(PMPrintSettings settings, UInt32 *copies)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !copies) return kPMInvalidParameter_;
    *copies = ((struct OpaquePMPrintSettings *)settings)->copies;
    return kPMNoError;
}
PMStatus PMSetCopies(PMPrintSettings settings, UInt32 copies, Boolean lock)
{
    (void)lock;
    if (!pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    ((struct OpaquePMPrintSettings *)settings)->copies = copies;
    return kPMNoError;
}
PMStatus PMGetCollate(PMPrintSettings settings, Boolean *collate)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !collate) return kPMInvalidParameter_;
    *collate = ((struct OpaquePMPrintSettings *)settings)->collate;
    return kPMNoError;
}
PMStatus PMSetCollate(PMPrintSettings settings, Boolean collate)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    ((struct OpaquePMPrintSettings *)settings)->collate = collate;
    return kPMNoError;
}
PMStatus PMGetDuplex(PMPrintSettings settings, PMDuplexMode *duplex)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !duplex) return kPMInvalidParameter_;
    *duplex = ((struct OpaquePMPrintSettings *)settings)->duplex;
    return kPMNoError;
}
PMStatus PMSetDuplex(PMPrintSettings settings, PMDuplexMode duplex)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    ((struct OpaquePMPrintSettings *)settings)->duplex = duplex;
    return kPMNoError;
}
PMStatus PMGetOrientation(PMPageFormat format, PMOrientation *orientation)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !orientation) return kPMInvalidParameter_;
    *orientation = ((struct OpaquePMPageFormat *)format)->orientation;
    return kPMNoError;
}
PMStatus PMSetOrientation(PMPageFormat format, PMOrientation orientation, Boolean lock)
{
    (void)lock;
    if (!pm_is_type(format, PM_TYPE_FORMAT)) return kPMInvalidParameter_;
    /* Store only; the rect getters and the PDF page box derive the rotated geometry
       from the paper, so no imperative side swap is needed. */
    ((struct OpaquePMPageFormat *)format)->orientation = orientation;
    return kPMNoError;
}
PMStatus PMGetScale(PMPageFormat format, double *scale)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !scale) return kPMInvalidParameter_;
    *scale = ((struct OpaquePMPageFormat *)format)->scale * 100.0; /* PM uses percent */
    return kPMNoError;
}
PMStatus PMSetScale(PMPageFormat format, double scale)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT)) return kPMInvalidParameter_;
    struct OpaquePMPageFormat *f = (struct OpaquePMPageFormat *)format;
    double newF = scale / 100.0;
    if (newF <= 0.0) newF = 1.0;
    /* Store the fraction only. Adjusted rects are computed on read as physical / frac,
       so setting scale repeatedly never compounds a multiplier into stored rectangles. */
    f->scale = newF;
    return kPMNoError;
}

/* The margins of a physical sheet as they lie on the sheet turned to its orientation. Landscape turns the page
   90 degrees counter-clockwise: the page top lies on the physical left side. Reverse landscape turns it the
   other way, reverse portrait by 180 degrees. */
static PMPaperMargins pm_turn(PMPaperMargins s, PMOrientation orientation)
{
    PMPaperMargins r = s;
    if (orientation == kPMLandscape) {
        r.top = s.left; r.left = s.bottom; r.bottom = s.right; r.right = s.top;
    } else if (orientation == kPMReverseLandscape) {
        r.top = s.right; r.left = s.top; r.bottom = s.left; r.right = s.bottom;
    } else if (orientation == kPMReversePortrait) {
        r.top = s.bottom; r.left = s.right; r.bottom = s.top; r.right = s.left;
    }
    return r;
}

/* The inverse of pm_turn: the two landscapes undo each other, the other two undo themselves. */
static PMPaperMargins pm_unturn(PMPaperMargins s, PMOrientation orientation)
{
    if (orientation == kPMLandscape) return pm_turn(s, kPMReverseLandscape);
    if (orientation == kPMReverseLandscape) return pm_turn(s, kPMLandscape);
    return pm_turn(s, orientation);
}

static Boolean pm_is_landscape(const struct OpaquePMPageFormat *f)
{
    return f->orientation == kPMLandscape || f->orientation == kPMReverseLandscape;
}

/* The page format stores one physical sheet, an orientation and a scale; every rectangle is computed on read.
   Unadjusted rects are the physical sheet. Adjusted rects are the sheet turned to the orientation, in the user
   space of the scale: at 50% twice as many points fit on it. */
static void pm_compute_rects(const struct OpaquePMPageFormat *f, Boolean adjusted,
                             PMRect *paperRect, PMRect *pageRect)
{
    double w = f->paper->width, h = f->paper->height, grow = 1.0;
    PMPaperMargins m = f->paper->margins;
    if (adjusted) {
        if (pm_is_landscape(f)) { double t = w; w = h; h = t; }
        m = pm_turn(m, f->orientation);
        grow = 1.0 / f->scale;
    }
    if (paperRect) {
        paperRect->top = 0.0;
        paperRect->left = 0.0;
        paperRect->bottom = h * grow;
        paperRect->right = w * grow;
    }
    if (pageRect) {
        pageRect->top = m.top * grow;
        pageRect->left = m.left * grow;
        pageRect->bottom = (h - m.bottom) * grow;
        pageRect->right = (w - m.right) * grow;
    }
}

/* PDF page box: the sheet turned to its orientation, never scaled. */
static CGRect pm_media_box(const struct OpaquePMPageFormat *f)
{
    double w = f->paper->width, h = f->paper->height;
    return pm_is_landscape(f) ? CGRectMake(0.0, 0.0, h, w) : CGRectMake(0.0, 0.0, w, h);
}

PMStatus PMGetAdjustedPageRect(PMPageFormat format, PMRect *rect)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !rect) return kPMInvalidParameter_;
    pm_compute_rects((struct OpaquePMPageFormat *)format, true, NULL, rect);
    return kPMNoError;
}
PMStatus PMGetAdjustedPaperRect(PMPageFormat format, PMRect *rect)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !rect) return kPMInvalidParameter_;
    pm_compute_rects((struct OpaquePMPageFormat *)format, true, rect, NULL);
    return kPMNoError;
}
PMStatus PMGetUnadjustedPageRect(PMPageFormat format, PMRect *rect)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !rect) return kPMInvalidParameter_;
    pm_compute_rects((struct OpaquePMPageFormat *)format, false, NULL, rect);
    return kPMNoError;
}
PMStatus PMGetUnadjustedPaperRect(PMPageFormat format, PMRect *rect)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !rect) return kPMInvalidParameter_;
    pm_compute_rects((struct OpaquePMPageFormat *)format, false, rect, NULL);
    return kPMNoError;
}

/* Puts a new sheet on the format. The old one may also be held by the printer's list, by another format or by the
   caller, so it is never changed. A size within a point of a known sheet takes that sheet's identifier and name. */
static PMStatus pm_format_set_sheet(struct OpaquePMPageFormat *f, double w, double h, PMPaperMargins m)
{
    const char *paperID = "custom", *name = "Custom";
    for (int i = 0; i < PM_KNOWN_PAPERS; i++) {
        double dw = w - pm_known_papers[i].width, dh = h - pm_known_papers[i].height;
        if (dw >= -1.0 && dw <= 1.0 && dh >= -1.0 && dh <= 1.0) {
            paperID = pm_known_papers[i].paperID;
            name = pm_known_papers[i].name;
        }
    }
    return pm_format_take_sheet(f, pm_paper_create_internal(paperID, name, w, h, m.top, m.left, m.bottom, m.right, NULL));
}

/* The setters are the inverse of the adjusted getters: they take the turned and scaled rectangle and store the
   physical sheet. */
PMStatus PMSetAdjustedPaperRect(PMPageFormat format, const PMRect *rect)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !rect) return kPMInvalidParameter_;
    struct OpaquePMPageFormat *f = (struct OpaquePMPageFormat *)format;
    double w = (rect->right - rect->left) * f->scale;
    double h = (rect->bottom - rect->top) * f->scale;
    if (!(w > 0.0) || !(h > 0.0)) return kPMInvalidParameter_;
    if (pm_is_landscape(f)) { double t = w; w = h; h = t; }
    return pm_format_set_sheet(f, w, h, f->paper->margins);
}
PMStatus PMSetAdjustedPageRect(PMPageFormat format, const PMRect *rect)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !rect) return kPMInvalidParameter_;
    struct OpaquePMPageFormat *f = (struct OpaquePMPageFormat *)format;
    PMRect sheet;
    pm_compute_rects(f, true, &sheet, NULL);
    PMPaperMargins m;
    m.top = rect->top * f->scale;
    m.left = rect->left * f->scale;
    m.bottom = (sheet.bottom - rect->bottom) * f->scale;
    m.right = (sheet.right - rect->right) * f->scale;
    return pm_format_set_sheet(f, f->paper->width, f->paper->height, pm_unturn(m, f->orientation));
}

PMStatus PMGetPageFormatPaper(PMPageFormat format, PMPaper *paper)
{
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !paper) return kPMInvalidParameter_;
    struct OpaquePMPageFormat *f = (struct OpaquePMPageFormat *)format;
    *paper = f->paper;
    return kPMNoError;
}

PMStatus PMGetPageFormatExtendedData(PMPageFormat format, OSType dataID, UInt32 *size, void *extendedData)
{
    (void)dataID; (void)size; (void)extendedData;
    if (!pm_is_type(format, PM_TYPE_FORMAT)) return kPMInvalidParameter_;
    return kPMNotImplemented_;
}
PMStatus PMSetPageFormatExtendedData(PMPageFormat format, OSType dataID, UInt32 size, void *extendedData)
{
    (void)dataID; (void)size; (void)extendedData;
    if (!pm_is_type(format, PM_TYPE_FORMAT)) return kPMInvalidParameter_;
    return kPMNotImplemented_;
}

PMStatus PMCreatePageFormatWithPMPaper(PMPageFormat *outFormat, PMPaper paper)
{
    if (!outFormat || !pm_is_type(paper, PM_TYPE_PAPER)) return kPMInvalidParameter_;
    struct OpaquePMPageFormat *f = pm_format_create();
    if (!f) return -108;
    struct OpaquePMPaper *p = (struct OpaquePMPaper *)paper;
    PMRetain((PMObject)p);
    if (f->paper) PMRelease((PMObject)f->paper);
    f->paper = p;
    *outFormat = f;
    return kPMNoError;
}

PMStatus PMPaperGetWidth(PMPaper paper, double *width)
{
    if (!pm_is_type(paper, PM_TYPE_PAPER) || !width) return kPMInvalidParameter_;
    *width = ((struct OpaquePMPaper *)paper)->width;
    return kPMNoError;
}
PMStatus PMPaperGetHeight(PMPaper paper, double *height)
{
    if (!pm_is_type(paper, PM_TYPE_PAPER) || !height) return kPMInvalidParameter_;
    *height = ((struct OpaquePMPaper *)paper)->height;
    return kPMNoError;
}
PMStatus PMPaperGetMargins(PMPaper paper, PMPaperMargins *margins)
{
    if (!pm_is_type(paper, PM_TYPE_PAPER) || !margins) return kPMInvalidParameter_;
    *margins = ((struct OpaquePMPaper *)paper)->margins;
    return kPMNoError;
}
PMStatus PMPaperGetID(PMPaper paper, CFStringRef *paperID)
{
    if (!pm_is_type(paper, PM_TYPE_PAPER) || !paperID) return kPMInvalidParameter_;
    struct OpaquePMPaper *p = (struct OpaquePMPaper *)paper;
    *paperID = p->paperIDCF; /* Get rule: internal reference, not owned by caller */
    return (*paperID != NULL) ? kPMNoError : kPMInvalidParameter_;
}
PMStatus PMPaperGetPPDPaperName(PMPaper paper, CFStringRef *name)
{
    if (!pm_is_type(paper, PM_TYPE_PAPER) || !name) return kPMInvalidParameter_;
    struct OpaquePMPaper *p = (struct OpaquePMPaper *)paper;
    *name = p->nameCF; /* Get rule: internal reference, not owned by caller */
    return (*name != NULL) ? kPMNoError : kPMInvalidParameter_;
}
PMStatus PMPaperGetName(PMPaper paper, CFStringRef *name)
{
    return PMPaperGetPPDPaperName(paper, name);
}
PMStatus PMPaperCreateLocalizedName(PMPaper paper, PMPrinter printer, CFStringRef *name)
{
    (void)printer;
    if (!name) return kPMInvalidParameter_;
    CFStringRef internal = NULL;
    PMStatus st = PMPaperGetPPDPaperName(paper, &internal);
    if (st != kPMNoError || !internal) {
        *name = NULL;
        return st;
    }
    /* Create rule: the caller receives a +1 reference; the paper keeps its own. */
    *name = (CFStringRef)CFRetain(internal);
    return kPMNoError;
}

PMStatus PMPaperCreateCustom(PMPrinter printer, CFStringRef paperID, CFStringRef name, double width, double height, const PMPaperMargins *margins, PMPaper *outPaper)
{
    if (!outPaper) return kPMInvalidParameter_;
    char idBuf[256] = "custom";
    char nameBuf[256] = "Custom";
    if (paperID) CFStringGetCString(paperID, idBuf, sizeof(idBuf), kCFStringEncodingUTF8);
    if (name) CFStringGetCString(name, nameBuf, sizeof(nameBuf), kCFStringEncodingUTF8);
    PMPaperMargins m = {36,36,36,36};
    if (margins) m = *margins;
    PMPaper p = pm_paper_create_internal(idBuf, nameBuf, width, height, m.top, m.left, m.bottom, m.right, (struct OpaquePMPrinter *)printer);
    if (!p) return -108;
    *outPaper = p;
    return kPMNoError;
}

PMPrinter PMPrinterCreateFromPrinterID(CFStringRef printerID)
{
    /* No default printer and no CUPS enumeration: a missing id has no printer. */
    if (!printerID) return NULL;
    /* An explicitly named queue is represented by an in-memory printer value object;
       the returned reference is +1 (caller owns it). It does not claim the queue is online. */
    char idBuf[256] = "Printer";
    CFStringGetCString(printerID, idBuf, sizeof(idBuf), kCFStringEncodingUTF8);
    return (PMPrinter)pm_printer_create(idBuf);
}

PMStatus PMSessionGetCurrentPrinter(PMPrintSession session, PMPrinter *outPrinter)
{
    if (!pm_is_type(session, PM_TYPE_SESSION) || !outPrinter) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    if (s->currentPrinter) {
        /* Get rule: the session owns the printer; the caller does not release it. */
        *outPrinter = (PMPrinter)s->currentPrinter;
        return kPMNoError;
    }
    *outPrinter = NULL;
    return kPMNoDefaultPrinter_;
}

CFStringRef PMPrinterGetName(PMPrinter printer)
{
    if (!pm_is_type(printer, PM_TYPE_PRINTER)) return NULL;
    /* Get rule: the printer owns the returned name; the caller does not release it. */
    return ((struct OpaquePMPrinter *)printer)->nameCF;
}

CFStringRef PMPrinterGetID(PMPrinter printer)
{
    if (!pm_is_type(printer, PM_TYPE_PRINTER)) return NULL;
    /* Get rule: the printer owns the string; the caller does not release it. */
    return ((struct OpaquePMPrinter *)printer)->idCF;
}

PMStatus PMPrinterGetPaperList(PMPrinter printer, CFArrayRef *paperList)
{
    if (!pm_is_type(printer, PM_TYPE_PRINTER) || !paperList) return kPMInvalidParameter_;
    struct OpaquePMPrinter *p = (struct OpaquePMPrinter *)printer;
    *paperList = p->paperList;
    return kPMNoError;
}

PMStatus PMPrinterGetOutputResolution(PMPrinter printer, PMPrintSettings settings, PMResolution *resolutionP)
{
    (void)printer;
    if (!resolutionP) return kPMInvalidParameter_;
    resolutionP->hRes = 300.0;
    resolutionP->vRes = 300.0;
    if (pm_is_type(settings, PM_TYPE_SETTINGS)) {
        struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)settings;
        if (s->hasOutRes) {
            resolutionP->hRes = s->outHRes;
            resolutionP->vRes = s->outVRes;
        }
    }
    return kPMNoError;
}
PMStatus PMPrinterSetOutputResolution(PMPrinter printer, PMPrintSettings settings, const PMResolution *resolutionP)
{
    (void)printer;
    if (!resolutionP) return kPMInvalidParameter_;
    if (!pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)settings;
    s->outHRes = resolutionP->hRes;
    s->outVRes = resolutionP->vRes;
    s->hasOutRes = true;
    return kPMNoError;
}
PMStatus PMPrinterGetPrinterResolutionCount(PMPrinter printer, UInt32 *count)
{
    (void)printer;
    if (!count) return kPMInvalidParameter_;
    *count = 1;
    return kPMNoError;
}
PMStatus PMPrinterGetIndexedPrinterResolution(PMPrinter printer, UInt32 index, PMResolution *resolutionP)
{
    (void)printer;
    if (!resolutionP) return kPMInvalidParameter_;
    if (index != 1) return kPMInvalidParameter_;
    resolutionP->hRes = 300.0;
    resolutionP->vRes = 300.0;
    return kPMNoError;
}
Boolean PMPrinterIsDefault(PMPrinter printer) { (void)printer; return false; }

PMStatus PMSessionSetCurrentPMPrinter(PMPrintSession session, PMPrinter printer)
{
    if (!pm_is_type(session, PM_TYPE_SESSION)) return kPMInvalidParameter_;
    if (!printer) return kPMInvalidParameter_;
    if (!pm_is_type(printer, PM_TYPE_PRINTER)) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    struct OpaquePMPrinter *p = (struct OpaquePMPrinter *)printer;
    PMRetain((PMObject)p);
    if (s->currentPrinter) PMRelease((PMObject)s->currentPrinter);
    s->currentPrinter = p;
    return kPMNoError;
}

PMStatus PMSessionSetDestination(PMPrintSession session, PMPrintSettings settings, PMDestinationType destType, CFStringRef destFormat, CFURLRef destLocation)
{
    (void)settings;
    if (!pm_is_type(session, PM_TYPE_SESSION)) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    s->destination = destType;
    if (s->destinationFormat) { CFRelease(s->destinationFormat); s->destinationFormat = NULL; }
    if (destFormat) s->destinationFormat = (CFStringRef)CFRetain(destFormat);
    if (s->destinationURL) { CFRelease(s->destinationURL); s->destinationURL = NULL; }
    if (destLocation) {
        s->destinationURL = (CFURLRef)CFRetain(destLocation);
    }
    return kPMNoError;
}

PMStatus PMSessionGetDestinationType(PMPrintSession session, PMPrintSettings settings, PMDestinationType *destType)
{
    (void)settings;
    if (!pm_is_type(session, PM_TYPE_SESSION) || !destType) return kPMInvalidParameter_;
    *destType = ((struct OpaquePMPrintSession *)session)->destination;
    return kPMNoError;
}

PMStatus PMSessionCopyDestinationFormat(PMPrintSession session, PMPrintSettings settings, CFStringRef *destFormat)
{
    (void)settings;
    if (!pm_is_type(session, PM_TYPE_SESSION) || !destFormat) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    if (s->destinationFormat) {
        *destFormat = (CFStringRef)CFRetain(s->destinationFormat);
    } else {
        *destFormat = CFStringCreateWithCString(kCFAllocatorDefault, "application/pdf", kCFStringEncodingUTF8);
    }
    return kPMNoError;
}

PMStatus PMSessionCopyDestinationLocation(PMPrintSession session, PMPrintSettings settings, CFURLRef *destLocation)
{
    (void)settings;
    if (!pm_is_type(session, PM_TYPE_SESSION) || !destLocation) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    if (s->destinationURL) {
        *destLocation = (CFURLRef)CFRetain(s->destinationURL);
        return kPMNoError;
    }
    /* No destination set - no address is not an error; Chrome handles a NULL address itself. */
    *destLocation = NULL;
    return kPMNoError;
}

PMStatus PMSessionSetDestinationURL(PMPrintSession session, CFURLRef url)
{
    return PMSessionSetDestination(session, NULL, kPMDestinationFile, NULL, url);
}

PMStatus PMSessionBeginCGDocumentNoDialog(PMPrintSession session, PMPrintSettings settings, PMPageFormat format)
{
    (void)settings; (void)format;
    if (!pm_is_type(session, PM_TYPE_SESSION)) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    /* No print queue: Printer and Fax destinations cannot succeed. File and Preview
       create a real context below. */
    if (s->destination == kPMDestinationPrinter || s->destination == kPMDestinationFax)
        return kPMNoDefaultPrinter_;
    /* Clean previous */
    if (s->cgContext) { CGContextRelease(s->cgContext); s->cgContext = NULL; }
    if (s->pdfData) { CFRelease(s->pdfData); s->pdfData = NULL; }
    s->pdfData = CFDataCreateMutable(kCFAllocatorDefault, 0);
    if (!s->pdfData) return -108;
    CGDataConsumerRef consumer = CGDataConsumerCreateWithCFData(s->pdfData);
    if (!consumer) { CFRelease(s->pdfData); s->pdfData = NULL; return -108; }
    /* MediaBox is the physical sheet: orientation-aware, but never scaled. The scale
       factor is applied to the page CTM in BeginPage, not to the page dimensions. */
    CGRect mediaBox = CGRectMake(0, 0, 612, 792);
    if (pm_is_type(format, PM_TYPE_FORMAT))
        mediaBox = pm_media_box((struct OpaquePMPageFormat *)format);
    CFMutableDictionaryRef aux = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDataRef boxData = CFDataCreate(kCFAllocatorDefault, (const UInt8 *)&mediaBox, sizeof(mediaBox));
    if (aux && boxData) CFDictionarySetValue(aux, kCGPDFContextMediaBox, boxData);
    s->cgContext = CGPDFContextCreate(consumer, &mediaBox, aux);
    if (boxData) CFRelease(boxData);
    if (aux) CFRelease(aux);
    CGDataConsumerRelease(consumer);
    if (!s->cgContext) { CFRelease(s->pdfData); s->pdfData = NULL; return kPMGeneralError; }
    return kPMNoError;
}

PMStatus PMSessionBeginPageNoDialog(PMPrintSession session, PMPageFormat format, const PMRect *pageFrame)
{
    (void)pageFrame;
    if (!pm_is_type(session, PM_TYPE_SESSION)) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    if (!s->cgContext) return kPMInvalidParameter_;
    CGRect mediaBox = CGRectMake(0, 0, 612, 792);
    double frac = 1.0;
    if (pm_is_type(format, PM_TYPE_FORMAT)) {
        struct OpaquePMPageFormat *f = (struct OpaquePMPageFormat *)format;
        mediaBox = pm_media_box(f);
        frac = f->scale > 0.0 ? f->scale : 1.0;
    }
    CGContextBeginPage(s->cgContext, &mediaBox);
    /* The adjusted user space is physical/frac; map it back onto the physical page. */
    if (frac != 1.0)
        CGContextScaleCTM(s->cgContext, frac, frac);
    return kPMNoError;
}

PMStatus PMSessionGetCGGraphicsContext(PMPrintSession session, CGContextRef *outContext)
{
    if (!pm_is_type(session, PM_TYPE_SESSION) || !outContext) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    if (!s->cgContext) { *outContext = NULL; return kPMInvalidParameter_; }
    *outContext = s->cgContext;
    return kPMNoError;
}

PMStatus PMSessionEndPageNoDialog(PMPrintSession session)
{
    if (!pm_is_type(session, PM_TYPE_SESSION)) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    if (!s->cgContext) return kPMInvalidParameter_;
    CGContextEndPage(s->cgContext);
    return kPMNoError;
}

PMStatus PMSessionEndDocumentNoDialog(PMPrintSession session)
{
    if (!pm_is_type(session, PM_TYPE_SESSION)) return kPMInvalidParameter_;
    struct OpaquePMPrintSession *s = (struct OpaquePMPrintSession *)session;
    if (!s->cgContext) return kPMInvalidParameter_;
    CGPDFContextClose(s->cgContext);
    CGContextRelease(s->cgContext);
    s->cgContext = NULL;
    /* A file destination must write the whole PDF. A missing URL/path, fopen failure,
       short write or fclose error is a failure, not a silent success. */
    OSStatus writeErr = kPMNoError;
    if (s->destination == kPMDestinationFile) {
        if (!s->destinationURL || !s->pdfData) {
            writeErr = kPMGeneralError;
        } else {
            CFIndex len = CFDataGetLength(s->pdfData);
            const UInt8 *bytes = CFDataGetBytePtr(s->pdfData);
            char path[1024];
            int gotPath = 0;
            path[0] = 0;
            if (CFURLGetFileSystemRepresentation(s->destinationURL, true, (UInt8 *)path, sizeof(path)) && path[0]) {
                gotPath = 1;
            } else {
                CFStringRef sref = CFURLCopyFileSystemPath(s->destinationURL, kCFURLPOSIXPathStyle);
                if (sref) {
                    if (CFStringGetCString(sref, path, sizeof(path), kCFStringEncodingUTF8) && path[0])
                        gotPath = 1;
                    CFRelease(sref);
                }
            }
            if (!gotPath) {
                writeErr = kPMGeneralError;
            } else {
                FILE *f = fopen(path, "wb");
                if (!f) {
                    writeErr = kPMGeneralError;
                } else {
                    usize written = fwrite(bytes, 1, (usize)len, f);
                    int closed = fclose(f);
                    if (written != (usize)len || closed != 0)
                        writeErr = kPMGeneralError;
                }
            }
        }
    }
    if (s->pdfData) { CFRelease(s->pdfData); s->pdfData = NULL; }
    return writeErr;
}

PMStatus PMPrintSettingsSetJobName(PMPrintSettings settings, CFStringRef jobName)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS)) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)settings;
    if (s->jobNameCF) { CFRelease(s->jobNameCF); s->jobNameCF = NULL; }
    if (jobName)
        s->jobNameCF = (CFStringRef)CFRetain(jobName);
    else
        s->jobNameCF = CFStringCreateWithCString(kCFAllocatorDefault, "Print Job", kCFStringEncodingUTF8);
    return kPMNoError;
}

PMStatus PMPrintSettingsGetJobName(PMPrintSettings settings, CFStringRef *jobName)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !jobName) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)settings;
    if (!s->jobNameCF)
        s->jobNameCF = CFStringCreateWithCString(kCFAllocatorDefault, "Print Job", kCFStringEncodingUTF8);
    /* Get rule: the settings object owns the returned string; the caller does not release it. */
    *jobName = s->jobNameCF;
    return kPMNoError;
}

PMStatus PMPrintSettingsSetValue(PMPrintSettings settings, CFStringRef key, CFTypeRef value)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !key) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)settings;
    if (!s->values) s->values = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (value) CFDictionarySetValue(s->values, key, value);
    else CFDictionaryRemoveValue(s->values, key);
    return kPMNoError;
}

PMStatus PMPrintSettingsGetValue(PMPrintSettings settings, CFStringRef key, CFTypeRef *value)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !key || !value) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)settings;
    *value = s->values ? CFDictionaryGetValue(s->values, key) : NULL;
    return kPMNoError;
}

PMStatus PMPrintSettingsCopyKeys(PMPrintSettings settings, CFArrayRef *keys)
{
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !keys) return kPMInvalidParameter_;
    struct OpaquePMPrintSettings *s = (struct OpaquePMPrintSettings *)settings;
    if (!s->values || CFDictionaryGetCount(s->values) == 0) {
        *keys = CFArrayCreate(kCFAllocatorDefault, NULL, 0, &kCFTypeArrayCallBacks);
        return kPMNoError;
    }
    CFIndex count = CFDictionaryGetCount(s->values);
    const void **k = (const void **)malloc(sizeof(void*) * (size_t)count);
    const void **v = (const void **)malloc(sizeof(void*) * (size_t)count);
    if (!k || !v) { free(k); free(v); return -108; }
    CFDictionaryGetKeysAndValues(s->values, k, v);
    *keys = CFArrayCreate(kCFAllocatorDefault, k, count, &kCFTypeArrayCallBacks);
    free(k); free(v);
    return kPMNoError;
}

/* Data representation: minimal XML plist-like blob carrying our fields. */
static CFDictionaryRef pm_settings_to_dict(struct OpaquePMPrintSettings *s)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFNumberRef n;
    n = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &s->copies); CFDictionarySetValue(d, CFSTR("copies"), n); CFRelease(n);
    int coll = s->collate ? 1 : 0; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &coll); CFDictionarySetValue(d, CFSTR("collate"), n); CFRelease(n);
    n = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &s->firstPage); CFDictionarySetValue(d, CFSTR("firstPage"), n); CFRelease(n);
    n = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &s->lastPage); CFDictionarySetValue(d, CFSTR("lastPage"), n); CFRelease(n);
    n = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &s->duplex); CFDictionarySetValue(d, CFSTR("duplex"), n); CFRelease(n);
    CFDictionarySetValue(d, CFSTR("jobName"), s->jobNameCF ? s->jobNameCF : CFSTR("Print Job"));
    /* Values set via PMPrintSettingsSetValue and the output resolution must survive the
       cross-process data representation; Chrome passes settings between processes this way. */
    if (s->values) CFDictionarySetValue(d, CFSTR("values"), s->values);
    double rv;
    rv = s->outHRes; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &rv); CFDictionarySetValue(d, CFSTR("outHRes"), n); CFRelease(n);
    rv = s->outVRes; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &rv); CFDictionarySetValue(d, CFSTR("outVRes"), n); CFRelease(n);
    int hasRes = s->hasOutRes ? 1 : 0; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &hasRes); CFDictionarySetValue(d, CFSTR("hasOutRes"), n); CFRelease(n);
    return d;
}
static void pm_settings_from_dict(struct OpaquePMPrintSettings *s, CFDictionaryRef d)
{
    if (!d) return;
    CFNumberRef n;
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("copies")); if (n) CFNumberGetValue(n, kCFNumberSInt32Type, &s->copies);
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("firstPage")); if (n) CFNumberGetValue(n, kCFNumberSInt32Type, &s->firstPage);
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("lastPage")); if (n) CFNumberGetValue(n, kCFNumberSInt32Type, &s->lastPage);
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("duplex")); if (n) CFNumberGetValue(n, kCFNumberSInt32Type, &s->duplex);
    int coll = 1; n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("collate")); if (n) { CFNumberGetValue(n, kCFNumberIntType, &coll); s->collate = coll ? true : false; }
    CFStringRef jn = (CFStringRef)CFDictionaryGetValue(d, CFSTR("jobName"));
    if (jn) {
        if (s->jobNameCF) CFRelease(s->jobNameCF);
        s->jobNameCF = (CFStringRef)CFRetain(jn);
    }
    CFDictionaryRef vd = (CFDictionaryRef)CFDictionaryGetValue(d, CFSTR("values"));
    if (vd && CFGetTypeID(vd) == CFDictionaryGetTypeID()) {
        if (s->values) CFRelease(s->values);
        s->values = (CFMutableDictionaryRef)CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, vd);
    }
    double dv;
    int iv;
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("outHRes")); if (n && CFNumberGetValue(n, kCFNumberDoubleType, &dv)) s->outHRes = dv;
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("outVRes")); if (n && CFNumberGetValue(n, kCFNumberDoubleType, &dv)) s->outVRes = dv;
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("hasOutRes")); if (n && CFNumberGetValue(n, kCFNumberIntType, &iv)) s->hasOutRes = iv ? true : false;
}

PMStatus PMPrintSettingsCreateDataRepresentation(PMPrintSettings settings, CFDataRef *data, PMDestinationType formatType)
{
    (void)formatType;
    if (!pm_is_type(settings, PM_TYPE_SETTINGS) || !data) return kPMInvalidParameter_;
    CFDictionaryRef d = pm_settings_to_dict((struct OpaquePMPrintSettings *)settings);
    CFErrorRef err = NULL;
    *data = CFPropertyListCreateData(kCFAllocatorDefault, d, kCFPropertyListXMLFormat_v1_0, 0, &err);
    CFRelease(d);
    if (!*data) { if (err) CFRelease(err); return kPMGeneralError; }
    return kPMNoError;
}
PMStatus PMPrintSettingsCreateWithDataRepresentation(CFDataRef data, PMPrintSettings *outSettings)
{
    if (!data || !outSettings) return kPMInvalidParameter_;
    CFErrorRef err = NULL;
    CFDictionaryRef d = (CFDictionaryRef)CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, &err);
    if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) { if (d) CFRelease(d); if (err) CFRelease(err); return kPMInvalidParameter_; }
    struct OpaquePMPrintSettings *s = pm_settings_create();
    if (!s) { CFRelease(d); return -108; }
    pm_settings_from_dict(s, d);
    CFRelease(d);
    *outSettings = s;
    return kPMNoError;
}

static CFDictionaryRef pm_format_to_dict(struct OpaquePMPageFormat *f)
{
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFNumberRef n; double v;
    n = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &f->orientation); CFDictionarySetValue(d, CFSTR("orientation"), n); CFRelease(n);
    v = f->scale; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &v); CFDictionarySetValue(d, CFSTR("scale"), n); CFRelease(n);
    if (f->paper) {
        struct OpaquePMPaper *p = f->paper;
        CFStringRef pid = CFStringCreateWithCString(kCFAllocatorDefault, p->paperID ? p->paperID : "custom", kCFStringEncodingUTF8);
        CFStringRef pname = CFStringCreateWithCString(kCFAllocatorDefault, p->name ? p->name : "Custom", kCFStringEncodingUTF8);
        CFDictionarySetValue(d, CFSTR("paperID"), pid); CFRelease(pid);
        CFDictionarySetValue(d, CFSTR("paperName"), pname); CFRelease(pname);
        v = p->width; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &v); CFDictionarySetValue(d, CFSTR("paperW"), n); CFRelease(n);
        v = p->height; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &v); CFDictionarySetValue(d, CFSTR("paperH"), n); CFRelease(n);
        v = p->margins.top; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &v); CFDictionarySetValue(d, CFSTR("paperMT"), n); CFRelease(n);
        v = p->margins.left; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &v); CFDictionarySetValue(d, CFSTR("paperML"), n); CFRelease(n);
        v = p->margins.bottom; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &v); CFDictionarySetValue(d, CFSTR("paperMB"), n); CFRelease(n);
        v = p->margins.right; n = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &v); CFDictionarySetValue(d, CFSTR("paperMR"), n); CFRelease(n);
    }
    return d;
}
static void pm_format_from_dict(struct OpaquePMPageFormat *f, CFDictionaryRef d)
{
    if (!d) return;
    CFNumberRef n; double v;
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("orientation")); if (n) CFNumberGetValue(n, kCFNumberSInt32Type, &f->orientation);
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("scale")); if (n && CFNumberGetValue(n, kCFNumberDoubleType, &v) && v > 0.0) f->scale = v;
    double pw = 0, ph = 0, mt = 36, ml = 36, mb = 36, mr = 36;
    int gotW = 0, gotH = 0;
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("paperW")); if (n && CFNumberGetValue(n, kCFNumberDoubleType, &pw) && pw > 0) gotW = 1;
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("paperH")); if (n && CFNumberGetValue(n, kCFNumberDoubleType, &ph) && ph > 0) gotH = 1;
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("paperMT")); if (n) CFNumberGetValue(n, kCFNumberDoubleType, &mt);
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("paperML")); if (n) CFNumberGetValue(n, kCFNumberDoubleType, &ml);
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("paperMB")); if (n) CFNumberGetValue(n, kCFNumberDoubleType, &mb);
    n = (CFNumberRef)CFDictionaryGetValue(d, CFSTR("paperMR")); if (n) CFNumberGetValue(n, kCFNumberDoubleType, &mr);
    CFStringRef pid = (CFStringRef)CFDictionaryGetValue(d, CFSTR("paperID"));
    CFStringRef pname = (CFStringRef)CFDictionaryGetValue(d, CFSTR("paperName"));
    if (gotW && gotH) {
        char idBuf[256] = "custom";
        char nameBuf[256] = "Custom";
        if (pid) CFStringGetCString(pid, idBuf, sizeof(idBuf), kCFStringEncodingUTF8);
        if (pname) CFStringGetCString(pname, nameBuf, sizeof(nameBuf), kCFStringEncodingUTF8);
        pm_format_take_sheet(f, pm_paper_create_internal(idBuf, nameBuf, pw, ph, mt, ml, mb, mr, NULL));
    }
}

PMStatus PMPageFormatCreateDataRepresentation(PMPageFormat format, CFDataRef *data, PMDestinationType formatType)
{
    (void)formatType;
    if (!pm_is_type(format, PM_TYPE_FORMAT) || !data) return kPMInvalidParameter_;
    CFDictionaryRef d = pm_format_to_dict((struct OpaquePMPageFormat *)format);
    CFErrorRef err = NULL;
    *data = CFPropertyListCreateData(kCFAllocatorDefault, d, kCFPropertyListXMLFormat_v1_0, 0, &err);
    CFRelease(d);
    if (!*data) { if (err) CFRelease(err); return kPMGeneralError; }
    return kPMNoError;
}
PMStatus PMPageFormatCreateWithDataRepresentation(CFDataRef data, PMPageFormat *outFormat)
{
    if (!data || !outFormat) return kPMInvalidParameter_;
    CFErrorRef err = NULL;
    CFDictionaryRef d = (CFDictionaryRef)CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, &err);
    if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) { if (d) CFRelease(d); if (err) CFRelease(err); return kPMInvalidParameter_; }
    struct OpaquePMPageFormat *f = pm_format_create();
    if (!f) { CFRelease(d); return -108; }
    pm_format_from_dict(f, d);
    CFRelease(d);
    *outFormat = f;
    return kPMNoError;
}