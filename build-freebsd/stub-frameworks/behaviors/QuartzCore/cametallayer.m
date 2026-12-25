/* QuartzCore behaviour: minimal CAMetalLayer stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_CAMetalLayer as an undefined symbol expected in
 * QuartzCore.framework (two-level bind: "Expected in: QuartzCore"). Darling
 * keeps the real stub class elsewhere, which the bind does not consult, so
 * expose a root class in the QuartzCore image itself as well (both copies
 * stay, the same precedent as AVFoundation's stub classes). */
#include "../../root-class-methods.h"
@interface CAMetalLayer : NSObject
@end

@implementation CAMetalLayer
STUB_NSOBJECT_ALLOC_NIL
@end
