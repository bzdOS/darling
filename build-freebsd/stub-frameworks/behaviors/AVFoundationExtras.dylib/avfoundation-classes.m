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
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICE */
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
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICE */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICEDISCOVERYSESSION */
__attribute__((objc_root_class))
@interface AVCaptureDeviceDiscoverySession
@end

@implementation AVCaptureDeviceDiscoverySession
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICEDISCOVERYSESSION */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICEINPUT */
__attribute__((objc_root_class))
@interface AVCaptureDeviceInput
@end

@implementation AVCaptureDeviceInput
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREDEVICEINPUT */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREPHOTOOUTPUT */
__attribute__((objc_root_class))
@interface AVCapturePhotoOutput
@end

@implementation AVCapturePhotoOutput
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREPHOTOOUTPUT */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREPHOTOSETTINGS */
__attribute__((objc_root_class))
@interface AVCapturePhotoSettings
@end

@implementation AVCapturePhotoSettings
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREPHOTOSETTINGS */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTURESESSION */
__attribute__((objc_root_class))
@interface AVCaptureSession
@end

@implementation AVCaptureSession
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTURESESSION */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREVIDEODATAOUTPUT */
__attribute__((objc_root_class))
@interface AVCaptureVideoDataOutput
@end

@implementation AVCaptureVideoDataOutput
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVCAPTUREVIDEODATAOUTPUT */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERAUDIORENDERER */
__attribute__((objc_root_class))
@interface AVSampleBufferAudioRenderer
@end

@implementation AVSampleBufferAudioRenderer
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERAUDIORENDERER */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERDISPLAYLAYER */
__attribute__((objc_root_class))
@interface AVSampleBufferDisplayLayer
@end

@implementation AVSampleBufferDisplayLayer
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERDISPLAYLAYER */
/* START_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERRENDERSYNCHRONIZER */
__attribute__((objc_root_class))
@interface AVSampleBufferRenderSynchronizer
@end

@implementation AVSampleBufferRenderSynchronizer
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_AVFOUNDATIONEXTRAS_DYLIB_AVSAMPLEBUFFERRENDERSYNCHRONIZER */
