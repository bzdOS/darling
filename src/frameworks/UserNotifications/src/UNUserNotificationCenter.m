/*
 This file is part of Darling.

 Copyright (C) 2021 Lubos Dolezel

 Darling is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 Darling is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with Darling.  If not, see <http://www.gnu.org/licenses/>.
*/

#import <UserNotifications/UNUserNotificationCenter.h>
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#import <UserNotifications/UNNotificationSettings.h>
#import <UserNotifications/UNNotificationRequest.h>
#import <UserNotifications/UNMutableNotificationContent.h>
#import <UserNotifications/UNNotificationCategory.h>

NSString * const UNErrorDomain = @"UNErrorDomain";

@interface UNNotificationSettings (DarlingInternal)
+ (instancetype)darlingDeniedSettings;
@end

@implementation UNUserNotificationCenter {
	id _delegate;
	NSSet *_notificationCategories;
}

+ (UNUserNotificationCenter *)currentNotificationCenter
{
	static UNUserNotificationCenter *center;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		center = [[self alloc] init];
	});
	return center;
}

- (instancetype)init
{
	self = [super init];
	if (self) {
		_notificationCategories = [[NSSet alloc] init];
	}
	return self;
}

- (void)dealloc
{
	[_notificationCategories release];
	[super dealloc];
}

- (id<UNUserNotificationCenterDelegate>)delegate
{
	return _delegate;
}

- (void)setDelegate:(id<UNUserNotificationCenterDelegate>)delegate
{
	_delegate = delegate;
}

- (BOOL)supportsContentExtensions
{
	return NO;
}

- (NSSet *)notificationCategories
{
	return _notificationCategories;
}

- (void)setNotificationCategories:(NSSet *)categories
{
	NSSet *copy = categories ? [categories copy] : [[NSSet alloc] init];
	[_notificationCategories release];
	_notificationCategories = copy;
}

- (void)requestAuthorizationWithOptions:(UNAuthorizationOptions)options completionHandler:(void (^)(BOOL granted, NSError * _Nullable error))completionHandler
{
	(void)options;
	if (!completionHandler) {
		return;
	}
	void (^handler)(BOOL, NSError *) = [completionHandler copy];
	dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
		NSError *error = [NSError errorWithDomain: UNErrorDomain code: 1 userInfo: nil];
		handler(NO, error);
		[handler release];
	});
}

- (void)getNotificationSettingsWithCompletionHandler:(void (^)(UNNotificationSettings *settings))completionHandler
{
	if (!completionHandler) {
		return;
	}
	void (^handler)(UNNotificationSettings *) = [completionHandler copy];
	dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
		handler([UNNotificationSettings darlingDeniedSettings]);
		[handler release];
	});
}

- (void)addNotificationRequest:(UNNotificationRequest *)request withCompletionHandler:(void (^)(NSError * _Nullable error))completionHandler
{
	(void)request;
	if (!completionHandler) {
		return;
	}
	void (^handler)(NSError *) = [completionHandler copy];
	dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
		handler([NSError errorWithDomain: UNErrorDomain code: 1 userInfo: nil]);
		[handler release];
	});
}

- (void)getDeliveredNotificationsWithCompletionHandler:(void (^)(NSArray *notifications))completionHandler
{
	if (!completionHandler) {
		return;
	}
	void (^handler)(NSArray *) = [completionHandler copy];
	dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
		handler(@[]);
		[handler release];
	});
}

- (void)getPendingNotificationRequestsWithCompletionHandler:(void (^)(NSArray *requests))completionHandler
{
	if (!completionHandler) {
		return;
	}
	void (^handler)(NSArray *) = [completionHandler copy];
	dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
		handler(@[]);
		[handler release];
	});
}

- (void)getNotificationCategoriesWithCompletionHandler:(void (^)(NSSet *categories))completionHandler
{
	NSSet *categories = [[self.notificationCategories copy] autorelease];
	if (!completionHandler) {
		return;
	}
	void (^handler)(NSSet *) = [completionHandler copy];
	dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
		handler(categories ?: [NSSet set]);
		[handler release];
	});
}

- (void)removeDeliveredNotificationsWithIdentifiers:(NSArray *)identifiers
{
	(void)identifiers;
}

- (void)removeAllDeliveredNotifications
{
}

- (void)removePendingNotificationRequestsWithIdentifiers:(NSArray *)identifiers
{
	(void)identifiers;
}

- (void)removeAllPendingNotificationRequests
{
}

- (void)replaceContentForRequestWithIdentifier:(NSString *)identifier replacementContent:(UNMutableNotificationContent *)content completionHandler:(void (^)(NSError * _Nullable error))completionHandler
{
	(void)identifier;
	(void)content;
	if (!completionHandler) {
		return;
	}
	void (^handler)(NSError *) = [completionHandler copy];
	dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
		handler([NSError errorWithDomain: UNErrorDomain code: 1 userInfo: nil]);
		[handler release];
	});
}

@end
