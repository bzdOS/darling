#ifndef _UNNotificationSound_H_
#define _UNNotificationSound_H_
#import <Foundation/Foundation.h>
@interface UNNotificationSound : NSObject
+ (instancetype)defaultSound;
+ (instancetype)defaultCriticalSound;
+ (instancetype)criticalSoundNamed:(NSString *)name;
@end
#endif
