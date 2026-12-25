/* AVFoundation behaviour: minimal AVSampleBufferRenderSynchronizer stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_AVSampleBufferRenderSynchronizer as an undefined symbol expected in
 * AVFoundation.framework. Darling keeps the real stub class in
 * AVFoundationExtras.dylib; expose a root class here so dlopen resolves. */
#include "../../root-class-methods.h"
@interface AVSampleBufferRenderSynchronizer : NSObject
@end

@implementation AVSampleBufferRenderSynchronizer
STUB_NSOBJECT_ALLOC_NIL
@end
