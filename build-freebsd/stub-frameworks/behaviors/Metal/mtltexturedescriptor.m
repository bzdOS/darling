/* Metal behaviour: minimal MTLTextureDescriptor stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_MTLTextureDescriptor as an undefined symbol expected in
 * Metal.framework (two-level bind: "Expected in: Metal"). Darling
 * keeps the real stub class elsewhere, which the bind does not consult, so
 * expose a root class in the Metal image itself as well (both copies
 * stay, the same precedent as QuartzCore's CAMetalLayer stub class).
 *
 * Contract: the image exports _OBJC_CLASS_$_MTLTextureDescriptor and
 * _OBJC_METACLASS_$_MTLTextureDescriptor as the class object and its
 * metaclass; every method below answers a minimal value, never touches
 * ivars (the class has none). */
#include "../../root-class-methods.h"
/* START_METAL_MTLTEXTUREDESCRIPTOR */
@interface MTLTextureDescriptor : NSObject
@end

@implementation MTLTextureDescriptor
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_METAL_MTLTEXTUREDESCRIPTOR */
