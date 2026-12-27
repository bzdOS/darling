#ifndef _UNNotificationCategory_H_
#define _UNNotificationCategory_H_
#import <Foundation/Foundation.h>
typedef NSUInteger UNNotificationCategoryOptions;
@interface UNNotificationCategory : NSObject
@property (nonatomic, readonly, copy) NSString *identifier;
@property (nonatomic, readonly, copy) NSArray *actions;
@property (nonatomic, readonly, copy) NSArray *intentIdentifiers;
@property (nonatomic, readonly) UNNotificationCategoryOptions options;
+ (instancetype)categoryWithIdentifier:(NSString *)identifier actions:(NSArray *)actions intentIdentifiers:(NSArray *)intentIdentifiers options:(UNNotificationCategoryOptions)options;
@end
#endif
