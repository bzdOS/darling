/*
 This file is part of Darling.

 Copyright (C) 2021 Lubos Dolezel
*/
#import <UserNotifications/UNNotificationAction.h>

@implementation UNNotificationAction {
	NSString *_identifier;
	NSString *_title;
	UNNotificationActionOptions _options;
}
+ (instancetype)actionWithIdentifier:(NSString *)identifier title:(NSString *)title options:(UNNotificationActionOptions)options
{
	UNNotificationAction *a = [[self alloc] init];
	a->_identifier = [identifier copy];
	a->_title = [title copy];
	a->_options = options;
	return [a autorelease];
}
- (void)dealloc { [_identifier release]; [_title release]; [super dealloc]; }
- (NSString *)identifier { return _identifier; }
- (NSString *)title { return _title; }
- (UNNotificationActionOptions)options { return _options; }
@end
