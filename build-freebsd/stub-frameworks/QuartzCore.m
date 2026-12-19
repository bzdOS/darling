/* Minimal QuartzCore stub — exports class pointers needed by AppKit link. */

#import <Foundation/Foundation.h>

@interface CALayer : NSObject
@end

@implementation CALayer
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
