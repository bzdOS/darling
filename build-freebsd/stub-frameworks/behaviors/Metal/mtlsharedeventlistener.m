/* Metal behaviour: minimal MTLSharedEventListener stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_MTLSharedEventListener as an undefined symbol expected in
 * Metal.framework (two-level bind: "Expected in: Metal"). Darling
 * keeps the real stub class elsewhere, which the bind does not consult, so
 * expose a root class in the Metal image itself as well (both copies
 * stay, the same precedent as QuartzCore's CAMetalLayer stub class). */
#include "../../root-class-methods.h"
@interface MTLSharedEventListener : NSObject
@end

@implementation MTLSharedEventListener
STUB_NSOBJECT_ALLOC_NIL
@end
