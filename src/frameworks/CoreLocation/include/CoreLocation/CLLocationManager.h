/*
 This file is part of Darling.

 Copyright (C) 2019 Lubos Dolezel
*/
#ifndef _CLLocationManager_H_
#define _CLLocationManager_H_
#import <Foundation/Foundation.h>
#import <CoreLocation/CLLocation.h>

typedef int CLAuthorizationStatus;
typedef double CLLocationAccuracy;
typedef double CLLocationDistance;
enum {
	kCLAuthorizationStatusNotDetermined = 0,
	kCLAuthorizationStatusRestricted = 1,
	kCLAuthorizationStatusDenied = 2,
	kCLAuthorizationStatusAuthorizedAlways = 3,
	kCLAuthorizationStatusAuthorizedWhenInUse = 4,
};
enum {
	kCLErrorLocationUnknown = 0,
	kCLErrorDenied = 1,
};

@class CLLocationManager;
@protocol CLLocationManagerDelegate <NSObject>
@optional
- (void)locationManagerDidChangeAuthorization:(CLLocationManager *)manager;
- (void)locationManager:(CLLocationManager *)manager didChangeAuthorizationStatus:(CLAuthorizationStatus)status;
- (void)locationManager:(CLLocationManager *)manager didFailWithError:(NSError *)error;
- (void)locationManager:(CLLocationManager *)manager didUpdateLocations:(NSArray *)locations;
@end

@interface CLLocationManager : NSObject
+ (BOOL)locationServicesEnabled;
+ (CLAuthorizationStatus)authorizationStatus;
@property(assign, nonatomic) id<CLLocationManagerDelegate> delegate;
@property(assign, nonatomic) CLLocationAccuracy desiredAccuracy;
@property(assign, nonatomic) CLLocationDistance distanceFilter;
@property(nonatomic, readonly) CLAuthorizationStatus authorizationStatus;
- (void)requestWhenInUseAuthorization;
- (void)requestAlwaysAuthorization;
- (void)requestLocation;
- (void)startUpdatingLocation;
- (void)stopUpdatingLocation;
@end

extern NSString * const kCLErrorDomain;
extern const CLLocationAccuracy kCLLocationAccuracyBestForNavigation;
extern const CLLocationAccuracy kCLLocationAccuracyBest;
extern const CLLocationAccuracy kCLLocationAccuracyNearestTenMeters;
extern const CLLocationAccuracy kCLLocationAccuracyHundredMeters;
extern const CLLocationAccuracy kCLLocationAccuracyKilometer;
extern const CLLocationAccuracy kCLLocationAccuracyThreeKilometers;
#endif
