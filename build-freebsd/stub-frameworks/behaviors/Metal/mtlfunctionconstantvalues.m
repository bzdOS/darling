/* Metal behaviour: minimal MTLFunctionConstantValues stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_MTLFunctionConstantValues as an undefined symbol expected in
 * Metal.framework (two-level bind: "Expected in: Metal"). Darling keeps the
 * real stub class in MetalExtras.dylib, which the bind does not consult, so
 * expose a root class in the Metal image itself as well (both copies stay,
 * the same precedent as MTLTextureDescriptor).
 *
 * Contract: the image exports _OBJC_CLASS_$_MTLFunctionConstantValues and
 * _OBJC_METACLASS_$_MTLFunctionConstantValues as the class object and its
 * metaclass; every method below answers a minimal value, never touches
 * ivars (the class has none). */
#include "../../root-class-methods.h"
/* START_METAL_MTLFUNCTIONCONSTANTVALUES */
@interface MTLFunctionConstantValues : NSObject
@end

@implementation MTLFunctionConstantValues
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_METAL_MTLFUNCTIONCONSTANTVALUES */
