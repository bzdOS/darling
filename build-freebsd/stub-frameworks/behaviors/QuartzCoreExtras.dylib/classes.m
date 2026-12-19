/* QuartzCoreExtras behaviour: ObjC classes Chrome binds to this wrapper.
 *
 * Contract: the image exports _OBJC_CLASS_$_X and _OBJC_METACLASS_$_X for every X
 * below as real root class objects (valid isa/metaclass, never instantiated:
 * +alloc answers nil). These are the classes the Chrome run binaries carry a
 * strong two-level bind for with /usr/lib/QuartzCoreExtras.dylib as the expected
 * image ("Expected in: QuartzCoreExtras.dylib"), so the wrapper itself must
 * define them: a re-export of QuartzCore is not followed for every bind.
 * QuartzCore keeps its own copies, as before the wrapper's classes were dropped.
 *
 * Hand written (not generated): the inventory records these pairs under the
 * QuartzCore image, so the generator never emits them here.
 */
/* START_QUARTZCOREEXTRAS_DYLIB_CACONTEXT */
__attribute__((objc_root_class))
@interface CAContext
@end

@implementation CAContext
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_QUARTZCOREEXTRAS_DYLIB_CACONTEXT */
/* START_QUARTZCOREEXTRAS_DYLIB_CAEDRMETADATA */
__attribute__((objc_root_class))
@interface CAEDRMetadata
@end

@implementation CAEDRMetadata
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_QUARTZCOREEXTRAS_DYLIB_CAEDRMETADATA */
/* START_QUARTZCOREEXTRAS_DYLIB_CALAYERHOST */
__attribute__((objc_root_class))
@interface CALayerHost
@end

@implementation CALayerHost
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_QUARTZCOREEXTRAS_DYLIB_CALAYERHOST */
/* START_QUARTZCOREEXTRAS_DYLIB_CASHAPELAYER */
__attribute__((objc_root_class))
@interface CAShapeLayer
@end

@implementation CAShapeLayer
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_QUARTZCOREEXTRAS_DYLIB_CASHAPELAYER */
/* START_QUARTZCOREEXTRAS_DYLIB_CATRANSFORMLAYER */
__attribute__((objc_root_class))
@interface CATransformLayer
@end

@implementation CATransformLayer
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_QUARTZCOREEXTRAS_DYLIB_CATRANSFORMLAYER */
