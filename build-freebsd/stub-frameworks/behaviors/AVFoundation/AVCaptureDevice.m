/* AVFoundation behaviour: the AVCaptureDevice class of a machine with no capture device.
 *
 * Hand written: the image exports _OBJC_CLASS_$_AVCaptureDevice and _OBJC_METACLASS_$_AVCaptureDevice as a root class
 * that is never instantiated and touches no ivars. */
/* No camera and no microphone here: access is denied, and a request is answered NO on a queue, as the framework
 * answers it. Both images that define AVCaptureDevice answer alike: a lookup by name may return either class. */
extern void dispatch_async(void *queue, void (^block)(void));
extern void *dispatch_get_global_queue(long identifier, unsigned long flags);
/* START_AVFOUNDATION_AVCAPTUREDEVICE */
__attribute__((objc_root_class))
@interface AVCaptureDevice
@end

@implementation AVCaptureDevice
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
+ (long)authorizationStatusForMediaType:(id)mediaType { (void)mediaType; return 2; } /* AVAuthorizationStatusDenied */
+ (void)requestAccessForMediaType:(id)mediaType completionHandler:(void (^)(signed char))handler
{
    (void)mediaType;
    if (handler)
        dispatch_async(dispatch_get_global_queue(0, 0), ^{ handler(0); });
}
@end
/* END_AVFOUNDATION_AVCAPTUREDEVICE */
