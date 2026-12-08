/* AVFoundation behaviour: minimal AVSampleBufferAudioRenderer stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_AVSampleBufferAudioRenderer as an undefined symbol expected in
 * AVFoundation.framework. Darling keeps the real stub class in
 * AVFoundationExtras.dylib; expose a root class here so dlopen resolves. */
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
