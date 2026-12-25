/* AVFoundationExtras behaviour: the ObjC classes Chrome binds to this wrapper.
 *
 * Contract: the image exports _OBJC_CLASS_$_X and _OBJC_METACLASS_$_X for every X
 * below as real root class objects (valid isa/metaclass, never instantiated:
 * +alloc answers nil). These are the classes the CFT framework carries a strong
 * two-level bind for with this wrapper as the expected image ("(from
 * AVFoundationExtras)"), so the wrapper itself must define them: a re-export of
 * AVFoundation is not followed for every bind (measured: dlopen of the CFT
 * framework after a dlclose failed on _OBJC_CLASS_$_AVSampleBufferAudioRenderer
 * with "Expected in: /usr/lib/AVFoundationExtras.dylib"). AVFoundation defines
 * the same names; both images keep their own copy, as before the wrapper's
 * classes were dropped.
 *
 * Hand written (not generated): the inventory records the pairs as satisfied
 * through the re-export closure, so the generator never emits them here.
 */
/* No camera and no microphone here: access is denied, and a request is answered NO on a queue, as the framework
 * answers it. Both images that define AVCaptureDevice answer alike: a lookup by name may return either class. */
extern void dispatch_async(void *queue, void (^block)(void));
extern void *dispatch_get_global_queue(long identifier, unsigned long flags);
#include "../../root-class-methods.h"
extern Class objc_getClass(const char *name);
extern SEL sel_registerName(const char *name);
extern id objc_msgSend(id self, SEL cmd, ...);
extern id class_createInstance(Class cls, unsigned long extraBytes);
extern id objc_autorelease(id obj);
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICE */
@interface AVCaptureDevice : NSObject
@end

@implementation AVCaptureDevice
STUB_NSOBJECT_ALLOC_NIL
+ (long)authorizationStatusForMediaType:(id)mediaType { (void)mediaType; return 2; } /* AVAuthorizationStatusDenied */
+ (void)requestAccessForMediaType:(id)mediaType completionHandler:(void (^)(signed char))handler
{
    (void)mediaType;
    if (handler)
        dispatch_async(dispatch_get_global_queue(0, 0), ^{ handler(0); });
}
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICE */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICEDISCOVERYSESSION */
@interface AVCaptureDeviceDiscoverySession : NSObject
@end

@implementation AVCaptureDeviceDiscoverySession
STUB_NSOBJECT_ALLOC_NIL
/* no capture device: a query is answered with a session whose device list is empty, in both images alike */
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
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICEDISCOVERYSESSION */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICEINPUT */
@interface AVCaptureDeviceInput : NSObject
@end

@implementation AVCaptureDeviceInput
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICEINPUT */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREPHOTOOUTPUT */
@interface AVCapturePhotoOutput : NSObject
@end

@implementation AVCapturePhotoOutput
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREPHOTOOUTPUT */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREPHOTOSETTINGS */
@interface AVCapturePhotoSettings : NSObject
@end

@implementation AVCapturePhotoSettings
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREPHOTOSETTINGS */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTURESESSION */
@interface AVCaptureSession : NSObject
@end

@implementation AVCaptureSession
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTURESESSION */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREVIDEODATAOUTPUT */
@interface AVCaptureVideoDataOutput : NSObject
@end

@implementation AVCaptureVideoDataOutput
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREVIDEODATAOUTPUT */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERAUDIORENDERER */
@interface AVSampleBufferAudioRenderer : NSObject
@end

@implementation AVSampleBufferAudioRenderer
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERAUDIORENDERER */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERDISPLAYLAYER */
@interface AVSampleBufferDisplayLayer : NSObject
@end

@implementation AVSampleBufferDisplayLayer
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERDISPLAYLAYER */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERRENDERSYNCHRONIZER */
@interface AVSampleBufferRenderSynchronizer : NSObject
@end

@implementation AVSampleBufferRenderSynchronizer
STUB_NSOBJECT_ALLOC_NIL
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERRENDERSYNCHRONIZER */
