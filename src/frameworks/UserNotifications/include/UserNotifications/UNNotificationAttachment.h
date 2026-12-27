#ifndef _UNNotificationAttachment_H_
#define _UNNotificationAttachment_H_
#import <Foundation/Foundation.h>
@interface UNNotificationAttachment : NSObject
@property (nonatomic, readonly, copy) NSString *identifier;
@property (nonatomic, readonly, copy) NSURL *URL;
@property (nonatomic, readonly, copy) NSString *type;
+ (instancetype)attachmentWithIdentifier:(NSString *)identifier URL:(NSURL *)URL options:(NSDictionary *)options error:(NSError **)error;
@end
#endif
