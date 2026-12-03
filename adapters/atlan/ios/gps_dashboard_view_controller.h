// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#import <UIKit/UIKit.h>

// A GPS dashboard opened from the launcher: speed on a dial, the fix state, accuracy, altitude and direction of travel,
// read from the device's own location service while the screen is shown. `onNavigation` takes the user to the
// navigation (started or resumed by the launcher's own path); the back button returns to the launcher.
@interface GPSDashboardViewController : UIViewController
- (instancetype)initWithNavigationTitle:(NSString*)title onNavigation:(void (^)(void))onNavigation;
@property(nonatomic) BOOL landscapeOnly;
@end
