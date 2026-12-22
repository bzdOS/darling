/* Minimal CoreImage stub — exports class pointers and detector constants
 * needed by AppKit/Chrome link and dyld load.
 *
 * The real framework has never been ported; these are link/load-time
 * placeholders. Return values are nil/NULL/zero — sufficient for symbol
 * resolution; at runtime the behaviors framework overrides with real
 * implementations. */

/* ---- Objective-C class pointers (AppKit link) ---- */

#import <Foundation/Foundation.h>

@interface CIContext : NSObject
@end

@implementation CIContext
@end

@interface CIImage : NSObject
@end

@implementation CIImage
@end

@interface CIDetector : NSObject
@end

@implementation CIDetector
@end

/* START_CIDETECTOR_CONSTANTS */
/* String constants a consumer reads through the symbol: the symbol has to be a
 * pointer in a data section, not zero bytes in __text. */
NSString *const CIDetectorTypeFace = @"CIDetectorTypeFace";
NSString *const CIDetectorTypeText = @"CIDetectorTypeText";
NSString *const CIDetectorAccuracy = @"CIDetectorAccuracy";
NSString *const CIDetectorAccuracyLow = @"CIDetectorAccuracyLow";
NSString *const CIDetectorAccuracyHigh = @"CIDetectorAccuracyHigh";
/* END_CIDETECTOR_CONSTANTS */
