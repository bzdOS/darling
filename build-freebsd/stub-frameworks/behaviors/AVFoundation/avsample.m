/* AVFoundation behaviour: minimal AVSampleBufferAudioRenderer stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_AVSampleBufferAudioRenderer as an undefined symbol expected in
 * AVFoundation.framework. Darling keeps the real stub class in
 * AVFoundationExtras.dylib; expose a root class here so dlopen resolves. */
#include "../../root-class-methods.h"
@interface AVSampleBufferAudioRenderer : NSObject
@end

@implementation AVSampleBufferAudioRenderer
STUB_NSOBJECT_ALLOC_NIL
@end
