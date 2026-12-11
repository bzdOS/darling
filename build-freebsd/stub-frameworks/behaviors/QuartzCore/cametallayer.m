/* QuartzCore behaviour: minimal CAMetalLayer stub class.
 *
 * Chrome Framework (Google Chrome for Testing) references
 * _OBJC_CLASS_$_CAMetalLayer as an undefined symbol expected in
 * QuartzCore.framework (two-level bind: "Expected in: QuartzCore"). Darling
 * keeps the real stub class elsewhere, which the bind does not consult, so
 * expose a root class in the QuartzCore image itself as well (both copies
 * stay, the same precedent as AVFoundation's stub classes). */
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
