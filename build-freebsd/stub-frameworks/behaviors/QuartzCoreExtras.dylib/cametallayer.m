/* QuartzCoreExtras behaviour: the ObjC class Chrome binds to this wrapper.
 *
 * Contract: the image exports _OBJC_CLASS_$_CAMetalLayer and
 * _OBJC_METACLASS_$_CAMetalLayer as a real root class object (valid isa/metaclass,
 * never instantiated: +alloc answers nil). Chrome for Testing binds this class
 * with a strong two-level bind whose expected image is
 * /usr/lib/QuartzCoreExtras.dylib ("Expected in: QuartzCoreExtras.dylib"); the
 * wrapper itself must define the name, a re-export of QuartzCore is not followed
 * for every bind. QuartzCore keeps its own copy, as before.
 *
 * Hand written (not generated): the inventory records the pair as satisfied
 * through QuartzCore, so the generator never emits it here.
 */
/* START_QUARTZCOREEXTRAS_DYLIB_CAMETALLAYER */
__attribute__((objc_root_class))
@interface CAMetalLayer
@end

@implementation CAMetalLayer
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
/* END_QUARTZCOREEXTRAS_DYLIB_CAMETALLAYER */
