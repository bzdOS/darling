/*
 This file is part of Darling.

 Copyright (C) 2021 Lubos Dolezel
*/
#import <UserNotifications/UNNotificationAttachment.h>
#import <Foundation/Foundation.h>

@implementation UNNotificationAttachment {
	NSString *_identifier;
	NSURL *_URL;
	NSString *_type;
}
+ (instancetype)attachmentWithIdentifier:(NSString *)identifier URL:(NSURL *)URL options:(NSDictionary *)options error:(NSError * _Nullable *)error
{
	(void)options;
	if (!URL || ![URL isFileURL] || ![[NSFileManager defaultManager] fileExistsAtPath:[URL path]]) {
		if (error) *error = [NSError errorWithDomain:@"UNErrorDomain" code:100 userInfo:nil];
		return nil;
	}
	UNNotificationAttachment *a = [[self alloc] init];
	a->_identifier = [identifier copy];
	a->_URL = [URL copy];
	a->_type = @"public.data";
	return [a autorelease];
}
- (void)dealloc { [_identifier release]; [_URL release]; [_type release]; [super dealloc]; }
- (NSString *)identifier { return _identifier; }
- (NSURL *)URL { return _URL; }
- (NSString *)type { return _type; }
@end
