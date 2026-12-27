#ifndef _UNNotificationContent_H_
#define _UNNotificationContent_H_
#import <Foundation/Foundation.h>
@class UNNotificationSound;
@interface UNNotificationContent : NSObject <NSCopying, NSMutableCopying>
@property (nonatomic, readonly, copy) NSString *title;
@property (nonatomic, readonly, copy) NSString *subtitle;
@property (nonatomic, readonly, copy) NSString *body;
@property (nonatomic, readonly, copy) NSNumber *badge;
@property (nonatomic, readonly) UNNotificationSound *sound;
@property (nonatomic, readonly, copy) NSString *categoryIdentifier;
@property (nonatomic, readonly, copy) NSDictionary *userInfo;
@property (nonatomic, readonly, copy) NSArray *attachments;
@property (nonatomic, readonly, copy) NSString *threadIdentifier;
@property (nonatomic, readonly, copy) NSString *targetContentIdentifier;
@property (nonatomic, readonly, copy) NSString *launchImageName;
@end
#endif
