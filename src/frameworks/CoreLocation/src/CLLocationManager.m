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

#import <CoreLocation/CLLocationManager.h>
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>

NSString * const kCLErrorDomain = @"kCLErrorDomain";
const CLLocationAccuracy kCLLocationAccuracyBestForNavigation = -2.0;
const CLLocationAccuracy kCLLocationAccuracyBest = -1.0;
const CLLocationAccuracy kCLLocationAccuracyNearestTenMeters = 10.0;
const CLLocationAccuracy kCLLocationAccuracyHundredMeters = 100.0;
const CLLocationAccuracy kCLLocationAccuracyKilometer = 1000.0;
const CLLocationAccuracy kCLLocationAccuracyThreeKilometers = 3000.0;

@implementation CLLocationManager {
	id _delegate;
	CLLocationAccuracy _desiredAccuracy;
	CLLocationDistance _distanceFilter;
}

+ (BOOL)locationServicesEnabled
{
	return NO;
}

+ (CLAuthorizationStatus)authorizationStatus
{
	return kCLAuthorizationStatusDenied;
}

- (instancetype)init
{
	self = [super init];
	if (self) {
		_desiredAccuracy = 0;
		_distanceFilter = 0;
	}
	return self;
}

- (id<CLLocationManagerDelegate>)delegate
{
	return _delegate;
}

- (void)setDelegate:(id<CLLocationManagerDelegate>)delegate
{
	_delegate = delegate;
	[self _notifyAuthorizationChanged];
}

- (CLAuthorizationStatus)authorizationStatus
{
	return kCLAuthorizationStatusDenied;
}

- (CLLocationAccuracy)desiredAccuracy { return _desiredAccuracy; }
- (void)setDesiredAccuracy:(CLLocationAccuracy)v { _desiredAccuracy = v; }
- (CLLocationDistance)distanceFilter { return _distanceFilter; }
- (void)setDistanceFilter:(CLLocationDistance)v { _distanceFilter = v; }

- (void)_notifyAuthorizationChanged
{
	id<CLLocationManagerDelegate> delegate = _delegate;
	if (!delegate) {
		return;
	}
	dispatch_async(dispatch_get_main_queue(), ^{
		if (_delegate != delegate) {
			return;
		}
		if ([delegate respondsToSelector:@selector(locationManagerDidChangeAuthorization:)]) {
			[delegate locationManagerDidChangeAuthorization:self];
		} else if ([delegate respondsToSelector:@selector(locationManager:didChangeAuthorizationStatus:)]) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
			[delegate locationManager:self didChangeAuthorizationStatus:kCLAuthorizationStatusDenied];
#pragma clang diagnostic pop
		}
	});
}

- (void)requestWhenInUseAuthorization
{
	[self _notifyAuthorizationChanged];
}

- (void)requestAlwaysAuthorization
{
	[self _notifyAuthorizationChanged];
}

- (void)requestLocation
{
	[self _failDenied];
}

- (void)startUpdatingLocation
{
	[self _failDenied];
}

- (void)stopUpdatingLocation
{
}

- (void)_failDenied
{
	id<CLLocationManagerDelegate> delegate = _delegate;
	if (!delegate || ![delegate respondsToSelector:@selector(locationManager:didFailWithError:)]) {
		return;
	}
	NSError *error = [NSError errorWithDomain:kCLErrorDomain code:kCLErrorDenied userInfo:nil];
	dispatch_async(dispatch_get_main_queue(), ^{
		if (_delegate != delegate) {
			return;
		}
		[delegate locationManager:self didFailWithError:error];
	});
}

@end
