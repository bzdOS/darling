#ifndef _UNNotificationSettings_H_
#define _UNNotificationSettings_H_
#import <Foundation/Foundation.h>
typedef NSInteger UNAuthorizationStatus;
typedef NSInteger UNNotificationSetting;
typedef NSInteger UNAlertStyle;
enum { UNAuthorizationStatusNotDetermined = 0, UNAuthorizationStatusDenied = 1, UNAuthorizationStatusAuthorized = 2, UNAuthorizationStatusProvisional = 3 };
enum { UNNotificationSettingNotSupported = 0, UNNotificationSettingDisabled = 1, UNNotificationSettingEnabled = 2 };
enum { UNAlertStyleNone = 0, UNAlertStyleBanner = 1, UNAlertStyleAlert = 2 };
@interface UNNotificationSettings : NSObject
@property (nonatomic, readonly) UNAuthorizationStatus authorizationStatus;
@property (nonatomic, readonly) UNNotificationSetting notificationCenterSetting;
@property (nonatomic, readonly) UNNotificationSetting lockScreenSetting;
@property (nonatomic, readonly) UNNotificationSetting alertSetting;
@property (nonatomic, readonly) UNNotificationSetting badgeSetting;
@property (nonatomic, readonly) UNNotificationSetting soundSetting;
@property (nonatomic, readonly) UNNotificationSetting criticalAlertSetting;
@property (nonatomic, readonly) UNNotificationSetting announcementSetting;
@property (nonatomic, readonly) UNAlertStyle alertStyle;
@end
#endif
