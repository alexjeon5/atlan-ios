// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#import <UIKit/UIKit.h>

NS_ASSUME_NONNULL_BEGIN

// Lane departure warning while the navigation runs: the back camera (the phone sits in a windscreen mount, screen to
// the driver) feeds the ADAS app's own lane library (adapters/adas/lane_departure.hpp) on a thread of its own, and a
// departure plays a short tone panned to its side. The camera only runs at 40 km/h and above, and fewer frames are
// taken as the device warms up.
@interface LaneWatch : NSObject
// `package` is the ADAS app's package file; `log` gets one line now and then (any thread).
- (instancetype)initWithPackage:(NSString*)package log:(void (^)(NSString* line))log NS_DESIGNATED_INITIALIZER;
- (instancetype)init NS_UNAVAILABLE;
- (void)start;
- (void)stop;
// The latest ground speed in km/h; negative when unknown. Any thread.
- (void)updateSpeed:(double)kmh;
// The interface orientation the phone is held in (landscape left or right), so the picture is upright.
@property(nonatomic) UIInterfaceOrientation orientation;
// What the navigation's own lane panel should show, as the ADAS app reported it (REC_LDWSINFO's param): 0x30000 lanes
// tracked, 0x40000 waiting (camera off, calibrating), 0x10005 / 0x20005 left / right departure, 0 hidden (stopped).
// Called on the watch's own queue when it changes; set before start.
@property(nonatomic, copy, nullable) void (^panelHandler)(uint32_t param);
// REC_LDWSINFO, the message that carries it.
@property(class, nonatomic, readonly) uint32_t panelMessage;
@end

NS_ASSUME_NONNULL_END
