/* CoreAudio behaviour: minimal CATapDescription stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_CATapDescription as an undefined symbol expected in
 * CoreAudio.framework. Darling keeps the real stub class in
 * CoreAudioExtras.dylib; expose a root class here so dlopen resolves. */
#include "../../root-class-methods.h"
@interface CATapDescription : NSObject
@end

@implementation CATapDescription
STUB_NSOBJECT_ALLOC_NIL
@end
