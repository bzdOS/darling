/* CoreAudio behaviour: minimal CATapDescription stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_CATapDescription as an undefined symbol expected in
 * CoreAudio.framework. Darling keeps the real stub class in
 * CoreAudioExtras.dylib; expose a root class here so dlopen resolves. */
__attribute__((objc_root_class))
@interface CATapDescription
@end

@implementation CATapDescription
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
