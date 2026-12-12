/* Foundation behaviour: minimal NSConstantDoubleNumber stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_NSConstantDoubleNumber as an undefined symbol expected in
 * Foundation.framework (two-level bind: "Expected in: Foundation"). The class
 * lives in FoundationExtras.dylib, which the bind does not consult, so expose
 * a root class in the Foundation image itself as well (both copies stay, the
 * same precedent as AVFoundation's stub classes). */
__attribute__((objc_root_class))
@interface NSConstantDoubleNumber
@end

@implementation NSConstantDoubleNumber
+ (id)alloc { return 0; }
+ (id)allocWithZone:(void *)z { (void)z; return 0; }
+ (id)new { return 0; }
- (id)description { return self; }
- (id)copyWithZone:(void *)zone { (void)zone; return self; }
- (id)copy { return self; }
- (id)class { return self; }
@end
