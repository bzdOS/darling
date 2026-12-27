/*
 This file is part of Darling.

 Copyright (C) 2021 Lubos Dolezel
*/
#import <UserNotifications/UNNotificationSound.h>

@implementation UNNotificationSound
+ (instancetype)defaultSound { static UNNotificationSound *s; static dispatch_once_t once; dispatch_once(&once, ^{ s = [[self alloc] init]; }); return s; }
+ (instancetype)defaultCriticalSound { return [self defaultSound]; }
+ (instancetype)criticalSoundNamed:(NSString *)name { (void)name; return [self defaultSound]; }
@end
