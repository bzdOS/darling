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

#import <UserNotifications/UNNotificationRequest.h>
#import <UserNotifications/UNNotificationContent.h>

@implementation UNNotificationRequest {
	NSString *_identifier;
	UNNotificationContent *_content;
	UNNotificationTrigger *_trigger;
}

+ (instancetype)requestWithIdentifier:(NSString *)identifier content:(UNNotificationContent *)content trigger:(UNNotificationTrigger *)trigger
{
	UNNotificationRequest *r = [[self alloc] init];
	r->_identifier = [identifier copy];
	r->_content = [content copy];
	r->_trigger = [trigger retain];
	return [r autorelease];
}

- (void)dealloc
{
	[_identifier release];
	[_content release];
	[_trigger release];
	[super dealloc];
}

- (NSString *)identifier { return _identifier; }
- (UNNotificationContent *)content { return _content; }
- (UNNotificationTrigger *)trigger { return _trigger; }

@end
