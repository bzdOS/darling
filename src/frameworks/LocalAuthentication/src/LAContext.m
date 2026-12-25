/*
 This file is part of Darling.

 Copyright (C) 2025 Darling Developers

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

#import <LocalAuthentication/LAContext.h>
#import <LocalAuthentication/LAError.h>

#import <Foundation/NSError.h>
#import <dispatch/dispatch.h>

NSString *const LAErrorDomain = @kLAErrorDomain;

/* START_LACONTEXT_REFUSAL */
/* Contract: there is no passcode, biometry sensor or companion device here, so no policy can be evaluated.
 * The error names what the policy lacks, or says that the context was invalidated. */
static NSError *refusal(BOOL invalidated, NSInteger policy)
{
    NSInteger code = kLAErrorTouchIDNotAvailable; /* biometry not available */
    if (invalidated)
        code = kLAErrorInvalidContext;
    else if (policy == kLAPolicyDeviceOwnerAuthentication)
        code = kLAErrorPasscodeNotSet;
    else if (policy == 3)
        code = -11; /* a companion device alone: LAErrorCompanionNotAvailable */
    return [NSError errorWithDomain: LAErrorDomain code: code userInfo: nil];
}

/* Contract: an evaluation replies once, later and on another queue, as the framework replies. */
static void refuseLater(void (^reply)(BOOL, NSError *), NSError *error)
{
    if (reply)
        dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{ reply(NO, error); });
}
/* END_LACONTEXT_REFUSAL */

@implementation LAContext {
    BOOL _invalidated;
}

/* the header's properties are stored for their owner; no dialog ever shows them */
- (void)dealloc
{
    [_localizedReason release];
    [_localizedFallbackTitle release];
    [_localizedCancelTitle release];
    [_maxBiometryFailures release];
    [super dealloc];
}

- (BOOL)canEvaluatePolicy: (LAPolicy)policy error: (NSError **)error
{
    if (error)
        *error = refusal(_invalidated, policy);
    return NO;
}

- (void)evaluatePolicy: (LAPolicy)policy
       localizedReason: (NSString *)localizedReason
                 reply: (void (^)(BOOL, NSError *))reply
{
    refuseLater(reply, refusal(_invalidated, policy));
}

/* a key guarded by user presence asks for the device owner */
- (void)evaluateAccessControl: (SecAccessControlRef)accessControl
                    operation: (LAAccessControlOperation)operation
              localizedReason: (NSString *)localizedReason
                        reply: (void (^)(BOOL, NSError *))reply
{
    refuseLater(reply, refusal(_invalidated, kLAPolicyDeviceOwnerAuthentication));
}

/* no credential can be stored: nothing would ever ask for it */
- (BOOL)setCredential: (NSData *)credential type: (LACredentialType)type
{
    return NO;
}

- (BOOL)isCredentialSet: (LACredentialType)type
{
    return NO;
}

- (NSInteger)biometryType
{
    return 0; /* LABiometryTypeNone */
}

- (void)invalidate
{
    _invalidated = YES;
}

@end
