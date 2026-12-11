/* Metal behaviour: minimal MTLTextureDescriptor stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_MTLTextureDescriptor as an undefined symbol expected in
 * Metal.framework (two-level bind: "Expected in: Metal"). Darling
 * keeps the real stub class elsewhere, which the bind does not consult, so
 * expose a root class in the Metal image itself as well (both copies
 * stay, the same precedent as QuartzCore's CAMetalLayer stub class).
 *
 * Contract: the image exports _OBJC_CLASS_$_MTLTextureDescriptor and
 * _OBJC_METACLASS_$_MTLTextureDescriptor as the class object and its
 * metaclass; every method below answers a minimal value, never touches
 * ivars (the class has none). */
/* START_METAL_MTLTEXTUREDESCRIPTOR */
__attribute__((objc_root_class))
@interface MTLTextureDescriptor
@end

@implementation MTLTextureDescriptor
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_METAL_MTLTEXTUREDESCRIPTOR */
