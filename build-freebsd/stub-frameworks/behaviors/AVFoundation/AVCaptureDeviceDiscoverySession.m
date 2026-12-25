/* AVFoundation behaviour: the AVCaptureDeviceDiscoverySession class of a machine with no capture device.
 *
 * Hand written: the image exports _OBJC_CLASS_$_AVCaptureDeviceDiscoverySession and its metaclass; +alloc/+new answer
 * nil, so a session comes only from a query, and the class touches no ivars. */
/* No camera and no microphone here: a query is answered with a session whose device list is empty. Both images that
 * define the class answer alike: a lookup by name may return either class. */
#include "../../root-class-methods.h"
extern Class objc_getClass(const char *name);
extern SEL sel_registerName(const char *name);
extern id objc_msgSend(id self, SEL cmd, ...);
extern id class_createInstance(Class cls, unsigned long extraBytes);
extern id objc_autorelease(id obj);
/* START_AVFOUNDATION_AVCAPTUREDEVICEDISCOVERYSESSION */
@interface AVCaptureDeviceDiscoverySession : NSObject
@end

@implementation AVCaptureDeviceDiscoverySession
STUB_NSOBJECT_ALLOC_NIL
+ (id)discoverySessionWithDeviceTypes:(id)deviceTypes mediaType:(id)mediaType position:(long)position
{
    (void)deviceTypes; (void)mediaType; (void)position;
    return objc_autorelease(class_createInstance((Class)self, 0));
}
- (id)devices
{
    return ((id (*)(Class, SEL))objc_msgSend)(objc_getClass("NSArray"), sel_registerName("array"));
}
@end
/* END_AVFOUNDATION_AVCAPTUREDEVICEDISCOVERYSESSION */
