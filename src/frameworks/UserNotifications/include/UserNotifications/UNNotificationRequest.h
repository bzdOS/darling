#ifndef _UNNotificationRequest_H_
#define _UNNotificationRequest_H_
#import <Foundation/Foundation.h>
@class UNNotificationContent, UNNotificationTrigger;
@interface UNNotificationRequest : NSObject
@property (nonatomic, readonly, copy) NSString *identifier;
@property (nonatomic, readonly, copy) UNNotificationContent *content;
@property (nonatomic, readonly) UNNotificationTrigger *trigger;
+ (instancetype)requestWithIdentifier:(NSString *)identifier content:(UNNotificationContent *)content trigger:(UNNotificationTrigger *)trigger;
@end
#endif
