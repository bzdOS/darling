#ifndef _UNMutableNotificationContent_H_
#define _UNMutableNotificationContent_H_
#import <UserNotifications/UNNotificationContent.h>
@interface UNMutableNotificationContent : UNNotificationContent
@property (nonatomic, copy) NSString *title;
@property (nonatomic, copy) NSString *subtitle;
@property (nonatomic, copy) NSString *body;
@property (nonatomic, copy) NSNumber *badge;
@property (nonatomic, retain) UNNotificationSound *sound;
@property (nonatomic, copy) NSString *categoryIdentifier;
@property (nonatomic, copy) NSDictionary *userInfo;
@property (nonatomic, copy) NSArray *attachments;
@property (nonatomic, copy) NSString *threadIdentifier;
@property (nonatomic, copy) NSString *targetContentIdentifier;
@property (nonatomic, copy) NSString *launchImageName;
@end
#endif
