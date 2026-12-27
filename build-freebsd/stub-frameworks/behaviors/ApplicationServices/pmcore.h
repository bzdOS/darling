/* ApplicationServices PrintCore behaviour: self-contained ABI.
 *
 * Compiled without an SDK (see rebuild-stub-data.py compile_behaviors): the Darwin
 * libc/pthread layout, the CoreFoundation/CoreGraphics opaque types and the PM object
 * types/prototypes the implementation uses are declared here. CF/CG symbols resolve by
 * flat lookup when the image is loaded; no framework dependency is added to the image. */
#ifndef PMCORE_BEHAVIOUR_H
#define PMCORE_BEHAVIOUR_H

/* ---- Darwin ABI basic types (no stdint.h in the behaviour pass) ---- */
typedef __UINT8_TYPE__ u8;
typedef __UINT16_TYPE__ u16;
typedef __UINT32_TYPE__ u32;
typedef __INT32_TYPE__ i32;
typedef __UINT64_TYPE__ u64;
typedef __SIZE_TYPE__ usize;
typedef long CFIndex;
typedef i32 OSStatus;
typedef u8 UInt8;
typedef u16 UInt16;
typedef u32 UInt32;
typedef u32 OSType;
typedef unsigned char Boolean;
typedef unsigned long CFTypeID;

#ifndef true
#define true 1
#endif
#ifndef false
#define false 0
#endif

#define NULL ((void *)0)

/* ---- libc (Darwin libSystem) ---- */
void *calloc(usize, usize);
void *malloc(usize);
void free(void *);
char *strdup(const char *);
void *memset(void *, int, usize);
void *memcpy(void *, const void *, usize);
usize strlen(const char *);
typedef struct pm_file FILE;
FILE *fopen(const char *, const char *);
usize fwrite(const void *, usize, usize, FILE *);
int fclose(FILE *);

/* ---- pthread mutex (Darwin layout, as in the other behaviours) ---- */
typedef struct opaque_pthread *pthread_t;
typedef struct { long sig; char opaque[56]; } pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER { 0x32AAABA7, { 0 } }
int pthread_mutex_lock(pthread_mutex_t *);
int pthread_mutex_unlock(pthread_mutex_t *);

/* ---- CoreFoundation / CoreGraphics opaque refs ---- */
typedef const void *CFTypeRef;
typedef const void *CFAllocatorRef;
typedef const void *CFStringRef;
typedef const void *CFArrayRef;
typedef const void *(*CFArrayRetainCallBack)(CFAllocatorRef, const void *);
typedef void (*CFArrayReleaseCallBack)(CFAllocatorRef, const void *);
typedef const void *(*CFArrayCopyDescriptionCallBack)(const void *);
typedef Boolean (*CFArrayEqualCallBack)(const void *, const void *);
typedef struct {
    CFIndex version;
    CFArrayRetainCallBack retain;
    CFArrayReleaseCallBack release;
    CFArrayCopyDescriptionCallBack copyDescription;
    CFArrayEqualCallBack equal;
} CFArrayCallBacks;
typedef const void *CFDictionaryRef;
typedef const void *CFDataRef;
typedef const void *CFURLRef;
typedef const void *CFErrorRef;
typedef const void *CFNumberRef;
typedef const void *CFPropertyListRef;
typedef void *CFMutableArrayRef;
typedef void *CFMutableDictionaryRef;
typedef void *CFMutableDataRef;
typedef const void *CGContextRef;
typedef const void *CGDataConsumerRef;

typedef UInt32 CFStringEncoding;
typedef UInt32 CFNumberType;
typedef unsigned long CFPropertyListFormat;
typedef unsigned long CFPropertyListMutabilityOptions;
typedef signed long CFURLPathStyle;

#define kCFAllocatorDefault ((CFAllocatorRef)0)
#define kCFStringEncodingUTF8 ((CFStringEncoding)0x08000100)

/* Compile-time constant CFString without CoreFoundation headers; the constant object's
   isa binds to CoreFoundation by flat lookup when the ApplicationServices image loads. */
#ifndef CFSTR
#define CFSTR(cstr) ((CFStringRef)__builtin___CFStringMakeConstantString("" cstr ""))
#endif

/* CFNumberType */
enum {
    kCFNumberSInt8Type = 1, kCFNumberSInt16Type = 2, kCFNumberSInt32Type = 3,
    kCFNumberSInt64Type = 4, kCFNumberFloat32Type = 5, kCFNumberFloat64Type = 6,
    kCFNumberCharType = 7, kCFNumberShortType = 8, kCFNumberIntType = 9,
    kCFNumberLongType = 10, kCFNumberLongLongType = 11, kCFNumberFloatType = 12,
    kCFNumberDoubleType = 13, kCFNumberCFIndexType = 14, kCFNumberNSIntegerType = 15,
    kCFNumberCGFloatType = 16
};
/* CFPropertyListFormat / mutability */
#define kCFPropertyListOpenStepFormat ((CFPropertyListFormat)1)
#define kCFPropertyListXMLFormat_v1_0 ((CFPropertyListFormat)100)
#define kCFPropertyListBinaryFormat_v1_0 ((CFPropertyListFormat)200)
#define kCFPropertyListImmutable ((CFPropertyListMutabilityOptions)0)
/* CFURLPathStyle */
enum { kCFURLPOSIXPathStyle = 0, kCFURLHFSPathStyle = 1, kCFURLWindowsPathStyle = 2 };

/* exported data symbols (flat lookup); address taken, so declared as char objects */
extern const char kCFTypeArrayCallBacks;
extern const char kCFTypeDictionaryKeyCallBacks;
extern const char kCFTypeDictionaryValueCallBacks;
extern const void *kCGPDFContextMediaBox;

/* ---- CoreFoundation functions (resolved by flat lookup) ---- */
CFArrayRef CFArrayCreate(CFAllocatorRef, const void **, CFIndex, const void *);
CFTypeRef CFRetain(CFTypeRef);
void CFRelease(CFTypeRef);
CFStringRef CFStringCreateWithCString(CFAllocatorRef, const char *, CFStringEncoding);
Boolean CFStringGetCString(CFStringRef, char *, CFIndex, CFStringEncoding);
CFIndex CFStringGetLength(CFStringRef);
CFIndex CFStringGetMaximumSizeForEncoding(CFIndex, CFStringEncoding);
CFDataRef CFDataCreate(CFAllocatorRef, const UInt8 *, CFIndex);
CFMutableDataRef CFDataCreateMutable(CFAllocatorRef, CFIndex);
CFIndex CFDataGetLength(CFDataRef);
const UInt8 *CFDataGetBytePtr(CFDataRef);
CFDataRef CFPropertyListCreateData(CFAllocatorRef, CFDictionaryRef, CFPropertyListFormat,
                                  unsigned long, CFErrorRef *);
CFPropertyListRef CFPropertyListCreateWithData(CFAllocatorRef, CFDataRef,
                                               CFPropertyListMutabilityOptions,
                                               CFPropertyListFormat *, CFErrorRef *);
CFMutableDictionaryRef CFDictionaryCreateMutable(CFAllocatorRef, CFIndex, const void *, const void *);
CFMutableDictionaryRef CFDictionaryCreateMutableCopy(CFAllocatorRef, CFIndex, CFDictionaryRef);
void CFDictionarySetValue(CFMutableDictionaryRef, const void *, const void *);
const void *CFDictionaryGetValue(CFDictionaryRef, const void *);
void CFDictionaryRemoveValue(CFMutableDictionaryRef, const void *);
CFNumberRef CFNumberCreate(CFAllocatorRef, CFNumberType, const void *);
Boolean CFNumberGetValue(CFNumberRef, CFNumberType, void *);
Boolean CFURLGetFileSystemRepresentation(CFURLRef, Boolean, UInt8 *, CFIndex);
CFStringRef CFURLCopyFileSystemPath(CFURLRef, CFURLPathStyle);
CFTypeID CFGetTypeID(CFTypeRef);
CFTypeID CFDictionaryGetTypeID(void);

/* ---- CoreGraphics functions / geometry ---- */
typedef struct { double x, y; } PMCGPoint;
typedef struct { double width, height; } PMCGSize;
typedef struct { PMCGPoint origin; PMCGSize size; } CGRect;
static inline CGRect CGRectMake(double x, double y, double w, double h)
{
    CGRect r;
    r.origin.x = x; r.origin.y = y; r.size.width = w; r.size.height = h;
    return r;
}
CGDataConsumerRef CGDataConsumerCreateWithCFData(CFDataRef);
void CGDataConsumerRelease(CGDataConsumerRef);
CGContextRef CGPDFContextCreate(CGDataConsumerRef, const CGRect *, CFDictionaryRef);
void CGPDFContextClose(CGContextRef);
void CGContextBeginPage(CGContextRef, const CGRect *);
void CGContextEndPage(CGContextRef);
void CGContextRelease(CGContextRef);
void CGContextScaleCTM(CGContextRef, double, double);

/* ---- PrintCore object model ---- */
typedef void *PMObject;
typedef struct OpaquePMPrintSession *PMPrintSession;
typedef struct OpaquePMPrintSettings *PMPrintSettings;
typedef struct OpaquePMPageFormat *PMPageFormat;
typedef struct OpaquePMPrinter *PMPrinter;
typedef struct OpaquePMPaper *PMPaper;
typedef struct OpaquePMPreset *PMPreset;

typedef UInt16 PMDestinationType;
typedef UInt32 PMOrientation;
typedef UInt32 PMDuplexMode;

typedef struct PMRect { double top, left, bottom, right; } PMRect;
typedef struct PMPaperMargins { double top, left, bottom, right; } PMPaperMargins;
typedef struct PMResolution { double hRes, vRes; } PMResolution;

enum {
    kPMDestinationInvalid = 0, kPMDestinationPrinter = 1, kPMDestinationFile = 2,
    kPMDestinationFax = 3, kPMDestinationPreview = 4, kPMDestinationProcessPDF = 5
};
enum {
    kPMPortrait = 1, kPMLandscape = 2, kPMReversePortrait = 3, kPMReverseLandscape = 4
};
enum {
    kPMDuplexNone = 1, kPMDuplexNoTumble = 2, kPMDuplexTumble = 3, kPMSimplexTumble = 4
};
enum { kPMDontWantBoolean = 0, kPMWantBoolean = 1 };
enum { kPMDataFormatXMLDefault = 0, kPMDataFormatXMLMinimal = 1, kPMDataFormatXMLCompressed = 2 };

#define kPMGeneralError ((OSStatus)-30870)

/* ---- PrintCore prototypes (Apple signatures; PMPrinterGetName /
   PMPrinterCreateFromPrinterID return the object, not an OSStatus out-param) ---- */
OSStatus PMRetain(PMObject);
OSStatus PMRelease(PMObject);
OSStatus PMCreateSession(PMPrintSession *);
OSStatus PMCreatePrintSettings(PMPrintSettings *);
OSStatus PMCreatePageFormat(PMPageFormat *);
OSStatus PMSessionDefaultPrintSettings(PMPrintSession, PMPrintSettings);
OSStatus PMSessionDefaultPageFormat(PMPrintSession, PMPageFormat);
OSStatus PMSessionValidatePrintSettings(PMPrintSession, PMPrintSettings, Boolean *);
OSStatus PMSessionValidatePageFormat(PMPrintSession, PMPageFormat, Boolean *);
OSStatus PMCopyPrintSettings(PMPrintSettings, PMPrintSettings);
OSStatus PMCopyPageFormat(PMPageFormat, PMPageFormat);
OSStatus PMGetFirstPage(PMPrintSettings, UInt32 *);
OSStatus PMSetFirstPage(PMPrintSettings, UInt32, Boolean);
OSStatus PMGetLastPage(PMPrintSettings, UInt32 *);
OSStatus PMSetLastPage(PMPrintSettings, UInt32, Boolean);
OSStatus PMGetPageRange(PMPrintSettings, UInt32 *, UInt32 *);
OSStatus PMSetPageRange(PMPrintSettings, UInt32, UInt32);
OSStatus PMGetCopies(PMPrintSettings, UInt32 *);
OSStatus PMSetCopies(PMPrintSettings, UInt32, Boolean);
OSStatus PMGetCollate(PMPrintSettings, Boolean *);
OSStatus PMSetCollate(PMPrintSettings, Boolean);
OSStatus PMGetDuplex(PMPrintSettings, PMDuplexMode *);
OSStatus PMSetDuplex(PMPrintSettings, PMDuplexMode);
OSStatus PMGetOrientation(PMPageFormat, PMOrientation *);
OSStatus PMSetOrientation(PMPageFormat, PMOrientation, Boolean);
OSStatus PMGetScale(PMPageFormat, double *);
OSStatus PMSetScale(PMPageFormat, double);
OSStatus PMGetAdjustedPageRect(PMPageFormat, PMRect *);
OSStatus PMGetAdjustedPaperRect(PMPageFormat, PMRect *);
OSStatus PMGetUnadjustedPageRect(PMPageFormat, PMRect *);
OSStatus PMGetUnadjustedPaperRect(PMPageFormat, PMRect *);
OSStatus PMSetAdjustedPageRect(PMPageFormat, const PMRect *);
OSStatus PMSetAdjustedPaperRect(PMPageFormat, const PMRect *);
OSStatus PMGetPageFormatPaper(PMPageFormat, PMPaper *);
OSStatus PMGetPageFormatExtendedData(PMPageFormat, OSType, UInt32 *, void *);
OSStatus PMSetPageFormatExtendedData(PMPageFormat, OSType, UInt32, void *);
OSStatus PMCreatePageFormatWithPMPaper(PMPageFormat *, PMPaper);
OSStatus PMPaperGetWidth(PMPaper, double *);
OSStatus PMPaperGetHeight(PMPaper, double *);
OSStatus PMPaperGetMargins(PMPaper, PMPaperMargins *);
OSStatus PMPaperGetID(PMPaper, CFStringRef *);
OSStatus PMPaperGetPPDPaperName(PMPaper, CFStringRef *);
OSStatus PMPaperGetName(PMPaper, CFStringRef *);
OSStatus PMPaperCreateLocalizedName(PMPaper, PMPrinter, CFStringRef *);
OSStatus PMPaperCreateCustom(PMPrinter, CFStringRef, CFStringRef, double, double,
                             const PMPaperMargins *, PMPaper *);
PMPrinter PMPrinterCreateFromPrinterID(CFStringRef);
OSStatus PMSessionGetCurrentPrinter(PMPrintSession, PMPrinter *);
CFStringRef PMPrinterGetName(PMPrinter);
CFStringRef PMPrinterGetID(PMPrinter);
OSStatus PMPrinterGetPaperList(PMPrinter, CFArrayRef *);
OSStatus PMPrinterGetOutputResolution(PMPrinter, PMPrintSettings, PMResolution *);
OSStatus PMPrinterSetOutputResolution(PMPrinter, PMPrintSettings, const PMResolution *);
OSStatus PMPrinterGetPrinterResolutionCount(PMPrinter, UInt32 *);
OSStatus PMPrinterGetIndexedPrinterResolution(PMPrinter, UInt32, PMResolution *);
Boolean PMPrinterIsDefault(PMPrinter);
OSStatus PMSessionSetCurrentPMPrinter(PMPrintSession, PMPrinter);
OSStatus PMSessionSetDestination(PMPrintSession, PMPrintSettings, PMDestinationType,
                                 CFStringRef, CFURLRef);
OSStatus PMSessionGetDestinationType(PMPrintSession, PMPrintSettings, PMDestinationType *);
OSStatus PMSessionCopyDestinationFormat(PMPrintSession, PMPrintSettings, CFStringRef *);
OSStatus PMSessionCopyDestinationLocation(PMPrintSession, PMPrintSettings, CFURLRef *);
OSStatus PMSessionBeginCGDocumentNoDialog(PMPrintSession, PMPrintSettings, PMPageFormat);
OSStatus PMSessionBeginPageNoDialog(PMPrintSession, PMPageFormat, const PMRect *);
OSStatus PMSessionGetCGGraphicsContext(PMPrintSession, CGContextRef *);
OSStatus PMSessionEndPageNoDialog(PMPrintSession);
OSStatus PMSessionEndDocumentNoDialog(PMPrintSession);
OSStatus PMPrintSettingsSetJobName(PMPrintSettings, CFStringRef);
OSStatus PMPrintSettingsGetJobName(PMPrintSettings, CFStringRef *);
OSStatus PMPrintSettingsSetValue(PMPrintSettings, CFStringRef, CFTypeRef);
OSStatus PMPrintSettingsGetValue(PMPrintSettings, CFStringRef, CFTypeRef *);
OSStatus PMPrintSettingsCopyKeys(PMPrintSettings, CFArrayRef *);
OSStatus PMPageFormatCreateDataRepresentation(PMPageFormat, CFDataRef *, PMDestinationType);
OSStatus PMPageFormatCreateWithDataRepresentation(CFDataRef, PMPageFormat *);
OSStatus PMPrintSettingsCreateDataRepresentation(PMPrintSettings, CFDataRef *, PMDestinationType);
OSStatus PMPrintSettingsCreateWithDataRepresentation(CFDataRef, PMPrintSettings *);

/* ---- fixed-width / size types the implementation spells with stdint names ---- */
typedef __UINT8_TYPE__ uint8_t;
typedef __UINT16_TYPE__ uint16_t;
typedef __UINT32_TYPE__ uint32_t;
typedef __UINT64_TYPE__ uint64_t;
typedef __INT8_TYPE__ int8_t;
typedef __INT16_TYPE__ int16_t;
typedef __INT32_TYPE__ int32_t;
typedef __INT64_TYPE__ int64_t;
typedef __SIZE_TYPE__ size_t;
typedef __INTPTR_TYPE__ intptr_t;
typedef __UINTPTR_TYPE__ uintptr_t;

/* ---- additional CoreFoundation functions used by the implementation ---- */
CFIndex CFDictionaryGetCount(CFDictionaryRef);
void CFDictionaryGetKeysAndValues(CFDictionaryRef, const void **, const void **);

#endif /* PMCORE_BEHAVIOUR_H */