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

#import <UserNotifications/UNNotificationContent.h>
#import <UserNotifications/UNMutableNotificationContent.h>

@implementation UNNotificationContent {
	NSString *_title;
	NSString *_subtitle;
	NSString *_body;
	NSNumber *_badge;
	UNNotificationSound *_sound;
	NSString *_categoryIdentifier;
	NSDictionary *_userInfo;
	NSArray *_attachments;
	NSString *_threadIdentifier;
	NSString *_targetContentIdentifier;
	NSString *_launchImageName;
}

- (instancetype)init
{
	self = [super init];
	if (self) {
		_title = @"";
		_subtitle = @"";
		_body = @"";
		_categoryIdentifier = @"";
		_threadIdentifier = @"";
		_userInfo = @{};
		_attachments = @[];
		[_title retain];
		[_subtitle retain];
		[_body retain];
		[_categoryIdentifier retain];
		[_threadIdentifier retain];
		[_userInfo retain];
		[_attachments retain];
	}
	return self;
}

- (void)dealloc
{
	[_title release];
	[_subtitle release];
	[_body release];
	[_badge release];
	[_sound release];
	[_categoryIdentifier release];
	[_userInfo release];
	[_attachments release];
	[_threadIdentifier release];
	[_targetContentIdentifier release];
	[_launchImageName release];
	[super dealloc];
}

- (id)copyWithZone:(NSZone *)zone
{
	UNNotificationContent *c = [[self class] allocWithZone: zone];
	if ([c isKindOfClass: [UNNotificationContent class]]) {
		c->_title = [_title copy];
		c->_subtitle = [_subtitle copy];
		c->_body = [_body copy];
		c->_badge = [_badge copy];
		c->_sound = [_sound retain];
		c->_categoryIdentifier = [_categoryIdentifier copy];
		c->_userInfo = [_userInfo copy];
		c->_attachments = [_attachments copy];
		c->_threadIdentifier = [_threadIdentifier copy];
		c->_targetContentIdentifier = [_targetContentIdentifier copy];
		c->_launchImageName = [_launchImageName copy];
	}
	return c;
}

- (id)mutableCopyWithZone:(NSZone *)zone
{
	UNMutableNotificationContent *c = [[UNMutableNotificationContent allocWithZone: zone] init];
	if (c) {
		c.title = _title;
		c.subtitle = _subtitle;
		c.body = _body;
		c.badge = _badge;
		c.sound = _sound;
		c.categoryIdentifier = _categoryIdentifier;
		c.userInfo = _userInfo;
		c.attachments = _attachments;
		c.threadIdentifier = _threadIdentifier;
		c.targetContentIdentifier = _targetContentIdentifier;
		c.launchImageName = _launchImageName;
	}
	return c;
}

- (NSString *)title { return _title; }
- (NSString *)subtitle { return _subtitle; }
- (NSString *)body { return _body; }
- (NSNumber *)badge { return _badge; }
- (UNNotificationSound *)sound { return _sound; }
- (NSString *)categoryIdentifier { return _categoryIdentifier; }
- (NSDictionary *)userInfo { return _userInfo; }
- (NSArray *)attachments { return _attachments; }
- (NSString *)threadIdentifier { return _threadIdentifier; }
- (NSString *)targetContentIdentifier { return _targetContentIdentifier; }
- (NSString *)launchImageName { return _launchImageName; }

- (void)setTitle:(NSString *)v { [_title release]; _title = [v copy] ?: @""; }
- (void)setSubtitle:(NSString *)v { [_subtitle release]; _subtitle = [v copy] ?: @""; }
- (void)setBody:(NSString *)v { [_body release]; _body = [v copy] ?: @""; }
- (void)setBadge:(NSNumber *)v { [_badge release]; _badge = [v copy]; }
- (void)setSound:(UNNotificationSound *)v { [_sound release]; _sound = [v retain]; }
- (void)setCategoryIdentifier:(NSString *)v { [_categoryIdentifier release]; _categoryIdentifier = [v copy] ?: @""; }
- (void)setUserInfo:(NSDictionary *)v { [_userInfo release]; _userInfo = [v copy] ?: @{}; }
- (void)setAttachments:(NSArray *)v { [_attachments release]; _attachments = [v copy] ?: @[]; }
- (void)setThreadIdentifier:(NSString *)v { [_threadIdentifier release]; _threadIdentifier = [v copy] ?: @""; }
- (void)setTargetContentIdentifier:(NSString *)v { [_targetContentIdentifier release]; _targetContentIdentifier = [v copy]; }
- (void)setLaunchImageName:(NSString *)v { [_launchImageName release]; _launchImageName = [v copy]; }

@end
