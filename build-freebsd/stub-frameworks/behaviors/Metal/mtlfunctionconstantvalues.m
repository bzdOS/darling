/* Metal behaviour: minimal MTLFunctionConstantValues stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_MTLFunctionConstantValues as an undefined symbol expected in
 * Metal.framework (two-level bind: "Expected in: Metal"). Darling keeps the
 * real stub class in MetalExtras.dylib, which the bind does not consult, so
 * expose a root class in the Metal image itself as well (both copies stay,
 * the same precedent as MTLTextureDescriptor).
 *
 * Contract: the image exports _OBJC_CLASS_$_MTLFunctionConstantValues and
 * _OBJC_METACLASS_$_MTLFunctionConstantValues as the class object and its
 * metaclass; every method below answers a minimal value, never touches
 * ivars (the class has none). */
/* START_METAL_MTLFUNCTIONCONSTANTVALUES */
__attribute__((objc_root_class))
@interface MTLFunctionConstantValues
@end

@implementation MTLFunctionConstantValues
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_METAL_MTLFUNCTIONCONSTANTVALUES */
