/*
 This file is part of Darling.

 Copyright (C) 2021 Lubos Dolezel
*/
#import <UserNotifications/UNNotificationCategory.h>

@implementation UNNotificationCategory {
	NSString *_identifier;
	NSArray *_actions;
	NSArray *_intentIdentifiers;
	UNNotificationCategoryOptions _options;
}
+ (instancetype)categoryWithIdentifier:(NSString *)identifier actions:(NSArray *)actions intentIdentifiers:(NSArray *)intentIdentifiers options:(UNNotificationCategoryOptions)options
{
	UNNotificationCategory *c = [[self alloc] init];
	c->_identifier = [identifier copy];
	c->_actions = [actions copy] ?: @[];
	c->_intentIdentifiers = [intentIdentifiers copy] ?: @[];
	c->_options = options;
	return [c autorelease];
}
- (void)dealloc { [_identifier release]; [_actions release]; [_intentIdentifiers release]; [super dealloc]; }
- (NSString *)identifier { return _identifier; }
- (NSArray *)actions { return _actions; }
- (NSArray *)intentIdentifiers { return _intentIdentifiers; }
- (UNNotificationCategoryOptions)options { return _options; }
@end
