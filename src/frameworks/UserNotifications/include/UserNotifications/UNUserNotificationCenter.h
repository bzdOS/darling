/*
 This file is part of Darling.

 Copyright (C) 2021 Lubos Dolezel
*/
#ifndef _UNUserNotificationCenter_H_
#define _UNUserNotificationCenter_H_
#import <Foundation/Foundation.h>

@class UNNotificationSettings, UNNotificationRequest, UNMutableNotificationContent, UNNotificationCategory;
@protocol UNUserNotificationCenterDelegate;

typedef NSUInteger UNAuthorizationOptions;

@interface UNUserNotificationCenter : NSObject
+ (UNUserNotificationCenter *)currentNotificationCenter;
@property (nonatomic, assign) id<UNUserNotificationCenterDelegate> delegate;
@property (nonatomic, readonly) BOOL supportsContentExtensions;
- (void)requestAuthorizationWithOptions:(UNAuthorizationOptions)options completionHandler:(void (^)(BOOL granted, NSError *error))completionHandler;
- (void)getNotificationSettingsWithCompletionHandler:(void (^)(UNNotificationSettings *settings))completionHandler;
- (void)addNotificationRequest:(UNNotificationRequest *)request withCompletionHandler:(void (^)(NSError *error))completionHandler;
- (void)getDeliveredNotificationsWithCompletionHandler:(void (^)(NSArray *notifications))completionHandler;
- (void)getPendingNotificationRequestsWithCompletionHandler:(void (^)(NSArray *requests))completionHandler;
- (void)getNotificationCategoriesWithCompletionHandler:(void (^)(NSSet *categories))completionHandler;
- (void)setNotificationCategories:(NSSet *)categories;
- (void)removeDeliveredNotificationsWithIdentifiers:(NSArray *)identifiers;
- (void)removeAllDeliveredNotifications;
- (void)removePendingNotificationRequestsWithIdentifiers:(NSArray *)identifiers;
- (void)removeAllPendingNotificationRequests;
- (void)replaceContentForRequestWithIdentifier:(NSString *)identifier replacementContent:(UNMutableNotificationContent *)content completionHandler:(void (^)(NSError *error))completionHandler;
@end

@protocol UNUserNotificationCenterDelegate <NSObject>
@optional
- (void)userNotificationCenter:(UNUserNotificationCenter *)center willPresentNotification:(id)notification withCompletionHandler:(void (^)(NSUInteger options))completionHandler;
- (void)userNotificationCenter:(UNUserNotificationCenter *)center didReceiveNotificationResponse:(id)response withCompletionHandler:(void (^)(void))completionHandler;
@end

extern NSString * const UNErrorDomain;
#endif
