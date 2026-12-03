// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#import <UIKit/UIKit.h>
#include <cstdint>

// What Turbo GPS reaches of the car unit: the navigation app (its messages both ways, whether it runs) and the
// unit's screens around it.
@protocol TurboGPSHost <NSObject>
- (BOOL)turboGPSAtlanRunning;
// MessageToAtlan.sendMessage: a message to the navigation app.
- (void)turboGPSSendToAtlan:(std::uint32_t)message param:(std::int32_t)param;
// The host file for a path the navigation app names (its pictures under its ATLAN folder); nil when unknown.
- (NSString*)turboGPSHostPathForGuestPath:(NSString*)path;
// The map button / ATLAN button: show the navigation. The home button: the unit's home screen (the launcher).
- (void)turboGPSShowAtlan;
- (void)turboGPSShowHome;
// The activity finished (its close button): the next opening starts it anew.
- (void)turboGPSFinished;
@end

// Turbo GPS's own activity and its fragment (com.finedigital.turbogps MainActivity / MainFragment) with the unit's
// common top and bottom bars, carried over line by line onto UIKit. The screens, pictures and words come from the
// user's TurboGPS.dat (adapters/turbogps/turbogps_package.hpp).
@interface TurboGPSViewController : UIViewController
// nil when the package cannot be read.
- (instancetype)initWithPackagePath:(NSString*)path host:(id<TurboGPSHost>)host;
@property(nonatomic) BOOL landscapeOnly;
// A message the navigation app sent (its broadcast kr.mappers.Atlan.BMSG_ATLAN). Main thread.
- (void)atlanMessage:(std::uint32_t)message param:(std::int32_t)param data:(NSData*)data;
@end
