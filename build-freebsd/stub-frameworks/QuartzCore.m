/* Minimal QuartzCore stub — exports class pointers needed by AppKit link. */

#import <Foundation/Foundation.h>

// START_CALAYER_MASKSTOBOUNDS
@interface CALayer : NSObject
{
    BOOL _masksToBounds;
}
- (void)setMasksToBounds: (BOOL) flag;
- (BOOL)masksToBounds;
@end
// END_CALAYER_MASKSTOBOUNDS

// START_CALAYER_MASKSTOBOUNDS_IMPL
@implementation CALayer

- (void)setMasksToBounds: (BOOL) flag
{
    _masksToBounds = flag;
}

- (BOOL)masksToBounds
{
    return _masksToBounds;
}
// END_CALAYER_MASKSTOBOUNDS_IMPL
@end

static unsigned int CATransactionLevel;

@interface CATransaction : NSObject
@end

@implementation CATransaction

+ (void) begin
{
    CATransactionLevel++;
}

+ (void) commit
{
    if (CATransactionLevel > 0)
        CATransactionLevel--;
}

@end

@interface CAOpenGLLayer : NSObject
@end

@implementation CAOpenGLLayer
@end

@interface CALayerContext : NSObject
{
    NSRect _frame;
}

@end

@implementation CALayerContext

- (id) initWithFrame: (NSRect) frame
{
    if ((self = [super init]) != nil)
        _frame = frame;
    return self;
}

@end
