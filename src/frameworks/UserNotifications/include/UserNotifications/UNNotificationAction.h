#ifndef _UNNotificationAction_H_
#define _UNNotificationAction_H_
#import <Foundation/Foundation.h>
typedef NSUInteger UNNotificationActionOptions;
@interface UNNotificationAction : NSObject
@property (nonatomic, readonly, copy) NSString *identifier;
@property (nonatomic, readonly, copy) NSString *title;
@property (nonatomic, readonly) UNNotificationActionOptions options;
+ (instancetype)actionWithIdentifier:(NSString *)identifier title:(NSString *)title options:(UNNotificationActionOptions)options;
@end
#endif
