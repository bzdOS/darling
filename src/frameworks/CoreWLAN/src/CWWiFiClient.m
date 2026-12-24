/*
 This file is part of Darling.

 Copyright (C) 2019 Lubos Dolezel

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

#import <CoreWLAN/CWWiFiClient.h>

#include <errno.h>
#include <dispatch/dispatch.h>

@implementation CWWiFiClient

// A machine without a Wi-Fi interface: these are the answers macOS gives there —
// one shared client, no interface, and event monitoring that cannot start (ENXIO).
+ (CWWiFiClient *)sharedWiFiClient
{
    static CWWiFiClient *sharedClient = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        sharedClient = [[CWWiFiClient alloc] init];
    });
    return sharedClient;
}

+ (NSArray *)interfaceNames
{
    return [NSArray array];
}

@synthesize delegate = _delegate;

- (CWInterface *)interface
{
    return nil;
}

- (CWInterface *)interfaceWithName:(NSString *)name
{
    (void)name;
    return nil;
}

- (NSArray *)interfaces
{
    return [NSArray array];
}

- (BOOL)startMonitoringEventWithType:(NSInteger)type error:(NSError **)error
{
    (void)type;
    if (error != NULL) {
        *error = [NSError errorWithDomain:NSPOSIXErrorDomain
                                     code:ENXIO
                                 userInfo:nil];
    }
    return NO;
}

- (BOOL)stopMonitoringEventWithType:(NSInteger)type error:(NSError **)error
{
    (void)type;
    (void)error;
    return YES;
}

- (BOOL)stopMonitoringAllEventsAndReturnError:(NSError **)error
{
    (void)error;
    return YES;
}

@end
