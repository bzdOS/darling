/* Minimal CoreImage stub — exports class pointers and detector constants
 * needed by AppKit/Chrome link and dyld load.
 *
 * The real framework has never been ported; these are link/load-time
 * placeholders. Return values are nil/NULL/zero — sufficient for symbol
 * resolution; at runtime the behaviors framework overrides with real
 * implementations. */

/* ---- Objective-C class pointers (AppKit link) ---- */

__asm(".globl _OBJC_CLASS_$_CIContext");
__asm("_OBJC_CLASS_$_CIContext: .quad 0");

__asm(".globl _OBJC_METACLASS_$_CIContext");
__asm("_OBJC_METACLASS_$_CIContext: .quad 0");

__asm(".globl _OBJC_CLASS_$_CIImage");
__asm("_OBJC_CLASS_$_CIImage: .quad 0");

__asm(".globl _OBJC_METACLASS_$_CIImage");
__asm("_OBJC_METACLASS_$_CIImage: .quad 0");

__asm(".globl _OBJC_CLASS_$_CIDetector");
__asm("_OBJC_CLASS_$_CIDetector: .quad 0");

__asm(".globl _OBJC_METACLASS_$_CIDetector");
__asm("_OBJC_METACLASS_$_CIDetector: .quad 0");

/* ---- CFStringRef detector constants (dyld audit of Chrome Framework) ----
 * CIDetectorTypeFace, CIDetectorTypeText, CIDetectorAccuracy,
 * CIDetectorAccuracyLow, CIDetectorAccuracyHigh are const CFStringRef
 * globals; exported as zero so dyld resolves them (nil, like a NULL
 * CFStringRef, is a valid message argument). */

__asm(".globl _CIDetectorTypeFace");
__asm("_CIDetectorTypeFace: .quad 0");

__asm(".globl _CIDetectorTypeText");
__asm("_CIDetectorTypeText: .quad 0");

__asm(".globl _CIDetectorAccuracy");
__asm("_CIDetectorAccuracy: .quad 0");

__asm(".globl _CIDetectorAccuracyLow");
__asm("_CIDetectorAccuracyLow: .quad 0");

__asm(".globl _CIDetectorAccuracyHigh");
__asm("_CIDetectorAccuracyHigh: .quad 0");