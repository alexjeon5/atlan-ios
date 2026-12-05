// SPDX-License-Identifier: GPL-2.0-or-later
#import <UIKit/UIKit.h>
#import <CoreLocation/CoreLocation.h>
#include "apple_audio_sink.hpp"
#include "apple_network.hpp"
#include "metal_gl_backend.hpp"
#include "atlan/gl_margin.hpp"
#import "adapters/atlan/ios/launcher_settings.h"
#import "adapters/atlan/ios/launcher_view_controller.h"
#import "adapters/adas/ios/lane_watch.h"
#include "adapters/adas/lane_departure.hpp"
#import "adapters/turbogps/ios/turbogps_view_controller.h"
#include "adapters/turbogps/turbogps_package.hpp"
#import <QuartzCore/CAMetalLayer.h>
#include "adapters/atlan/atlan_adapter.hpp"
#include "atlan/demo.hpp"
#include "adapters/atlan/app_package.hpp"
#include "adapters/atlan/data_status.hpp"
#include <string>
#include <cstdio>
#include "shell/input.hpp"
#include "shell/log_file.hpp"
#include "shell/render_config.hpp"
#include "shell/session.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <memory>
#include <pthread.h>
#include <pthread/qos.h>
#include <vector>

@interface ShellViewController : UIViewController <CLLocationManagerDelegate, LauncherDelegate, TurboGPSHost>
@property(nonatomic, readonly) BOOL running;  // a guest session is running
@end

@implementation ShellViewController {
    std::unique_ptr<atlan::shell::GuestSession> _session;
    atlan::AppleAudioSink _audio;
    atlan::shell::SurfaceState _surface;
    UIView* _metalView;
    std::unique_ptr<atlan::MetalGlBackend> _gl;
    std::unique_ptr<atlan::MarginGlBackend> _margin;  // between the guest and _gl: the map under the notch's strip
    CAMetalLayer* _layer;
    atlan::shell::InputQueue _input;
    std::atomic<std::uint64_t> _guestSurface;  // (width << 32) | height from the guest's setSurfaces; 0 until reported
    std::vector<UITouch*> _fingers;            // slot index = pointer id; nil when free
    CLLocationManager* _location;
    NSString* _locationFailure;                // the last failure written to the log
    int _locationSource;                       // 0 not started, -1 starting, 1 the device (CoreLocation), 2 the pinned position
    NSTimer* _pinTimer;                        // repeats the pinned position like a GPS receiver while it is used
    NSString* _pinnedAt;                       // the pinned position last logged
    atlan::shell::SessionLogFile _logFile;
    NSString* _package;                        // the app package in the ATLAN folder
    NSString* _mapRoot;                        // the ATLAN folder when it is not Documents/ATLAN, else nil
    NSString* _stateRoot;                      // where that data set's NAND state is kept; nil: Documents/ATLAN/NAND
    BOOL _launched;                            // the first screen has been chosen
    LauncherViewController* _launcher;
    NSTimer* _watch;                           // brings the launcher back when a run ends by itself
    BOOL _landscape;                           // locked to landscape: the navigation runs or is about to
    BOOL _startPending;                        // start the navigation once the screen has turned to landscape
    BOOL _stopped;                             // a run stopped by itself; the app has to be opened again
    LaneWatch* _laneWatch;                     // lane departure warning while the navigation runs (launcher setting)
    std::shared_ptr<atlan::shell::AtlanAdapter> _adapter;  // the running app's adapter (messages to and from it)
    TurboGPSViewController* _turboGPS;         // Turbo GPS while it lives (shown, or behind the navigation)
    BOOL _atlanHidden;                         // Turbo GPS told the navigation to step back (REC_SCREEN_SIZE 2)
}

// A file that belongs to the app build: the one the app carries (a build that brings its own, docs/ios.md), which
// is as new as the app itself; without one, the file in Documents, where a missing one is then reported.
- (NSString*)appFilePath:(NSString*)name {
    NSString* built = [NSBundle.mainBundle pathForResource:name ofType:nil];
    return built ?: [self.documentsPath stringByAppendingPathComponent:name];
}
// Bindings from host input to the guest's native methods: input.cfg (format in shell/input.hpp).
- (NSString*)inputBindingsPath {
    return [self appFilePath:@"input.cfg"];
}

- (atlan::shell::PixelSize)touchSurface {
    const auto guest = _guestSurface.load();
    if (guest != 0) return {static_cast<std::uint32_t>(guest >> 32), static_cast<std::uint32_t>(guest)};
    return _surface.get();
}

// On an iPhone with a notch or Dynamic Island, the strip of the display it sits in, as an inset on that one side.
// In landscape the safe area reports the same inset on both sides; the notch is at the device's top, which is on
// the left in landscape-right and on the right in landscape-left. Elsewhere (iPad, iPhones without a notch) zero.
- (UIEdgeInsets)notchInsets {
    if (!LauncherSettings.shared.notchInset) return UIEdgeInsetsZero;  // the user's choice in the launcher
    if (UIDevice.currentDevice.userInterfaceIdiom != UIUserInterfaceIdiomPhone) return UIEdgeInsetsZero;
    const UIEdgeInsets safe = self.view.safeAreaInsets;
    const CGFloat notch = MAX(safe.left, safe.right);
    if (!(notch > 0)) return UIEdgeInsetsZero;
    const UIInterfaceOrientation orientation = self.view.window.windowScene.interfaceOrientation;
    return orientation == UIInterfaceOrientationLandscapeLeft ? UIEdgeInsetsMake(0, 0, 0, notch)
                                                             : UIEdgeInsetsMake(0, notch, 0, 0);
}

// Where the guest surface is shown inside the metal view; touches map through the same rectangle.
- (atlan::shell::ViewRect)shownRect {
    // The guest's screen is stretched over the whole display whatever its size, as the app's Android layout does
    // on a phone; its UI is laid out for exactly that size. Only the notch's strip is left out (the map runs on under
    // it, or it stays black; layoutSurface), since the notch would cover the guest's text there. The rounded corners
    // and the home indicator are left as they are.
    const CGSize view = _metalView.bounds.size;
    const UIEdgeInsets notch = self.notchInsets;
    const CGFloat width = view.width - notch.left - notch.right;
    if (!(width > 0)) return {0, 0, view.width, view.height};
    return {notch.left, 0, width, view.height};
}

// The layer covers the guest's surface (shownRect) and, with the notch map setting, the notch's strip too, where the
// margin backend shows what the guest draws past its edge: the map, while its buttons and text stay on the surface.
- (void)layoutSurface {
    if (!_layer) return;
    const auto shown = self.shownRect;
    const CGSize view = _metalView.bounds.size;
    const auto guest = self.touchSurface;
    const auto area = LauncherSettings.shared.notchMap ? atlan::shell::ViewRect{0, 0, view.width, view.height} : shown;
    const CGFloat leftPoints = MAX(0.0, shown.x - area.x);
    const CGFloat rightPoints = MAX(0.0, area.x + area.width - shown.x - shown.width);
    std::uint32_t left = 0, right = 0;
    if (shown.width > 0 && guest.width > 0) {
        const CGFloat pixelsPerPoint = guest.width / shown.width;
        left = static_cast<std::uint32_t>(std::lround(leftPoints * pixelsPerPoint));
        right = static_cast<std::uint32_t>(std::lround(rightPoints * pixelsPerPoint));
    }
    if (_margin && guest.width > 0) _margin->set_layout(guest.width, left, right);
    const CGSize drawable = CGSizeMake(guest.width + left + right, guest.height);
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (guest.width > 0 && guest.height > 0 && !CGSizeEqualToSize(_layer.drawableSize, drawable)) _layer.drawableSize = drawable;
    if (left + right > 0) _layer.frame = CGRectMake(shown.x - leftPoints, shown.y, shown.width + leftPoints + rightPoints, shown.height);
    else _layer.frame = CGRectMake(shown.x, shown.y, shown.width, shown.height);
    [CATransaction commit];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    [self layoutSurface];
    if (_laneWatch) _laneWatch.orientation = self.view.window.windowScene.interfaceOrientation;
    [self startIfLandscape];
}

// The launcher turns with the device; the navigation itself is laid out for landscape only, so the app locks to
// landscape from the moment it starts (and the launcher reached through FINE DRIVE stays landscape).
- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
    if (_landscape) return UIInterfaceOrientationMaskLandscape;
    return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad ? UIInterfaceOrientationMaskAll
                                                                                : UIInterfaceOrientationMaskAllButUpsideDown;
}

- (void)setLandscape:(BOOL)landscape {
    _landscape = landscape;
    _launcher.landscapeOnly = landscape;
    if (@available(iOS 16.0, *)) {
        [self setNeedsUpdateOfSupportedInterfaceOrientations];
        if (!landscape) return;
        for (UIScene* scene in UIApplication.sharedApplication.connectedScenes) {
            if (![scene isKindOfClass:UIWindowScene.class]) continue;
            auto* preferences = [[UIWindowSceneGeometryPreferencesIOS alloc] initWithInterfaceOrientations:UIInterfaceOrientationMaskLandscape];
            [(UIWindowScene*)scene requestGeometryUpdateWithPreferences:preferences errorHandler:nil];
        }
    } else {
        [UIViewController attemptRotationToDeviceOrientation];
    }
}

// The guest's surface is sized from the view when it starts, so the run waits until the view is landscape.
- (void)startInLandscape {
    [self setLandscape:YES];
    _startPending = YES;
    [self startIfLandscape];
}

- (void)startIfLandscape {
    if (!_startPending || self.presentedViewController || !self.view.window) return;
    const CGSize size = self.view.bounds.size;
    if (!(size.width > size.height)) return;
    _startPending = NO;
    __weak ShellViewController* weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        ShellViewController* strongSelf = weakSelf;
        if (!strongSelf) return;
        [strongSelf runGuest];
        if (!strongSelf.running) [strongSelf showLauncher];
    });
}

- (void)viewSafeAreaInsetsDidChange {
    [super viewSafeAreaInsetsDidChange];
    [self layoutSurface];
}

// Turning the phone over (landscape-left to landscape-right) keeps the size and the insets but moves the notch to
// the other side; lay the surface out again once the new orientation is in place.
- (void)viewWillTransitionToSize:(CGSize)size withTransitionCoordinator:(id<UIViewControllerTransitionCoordinator>)coordinator {
    [super viewWillTransitionToSize:size withTransitionCoordinator:coordinator];
    __weak ShellViewController* weakSelf = self;
    [coordinator animateAlongsideTransition:nil completion:^(id<UIViewControllerTransitionCoordinatorContext> context) {
        (void)context;
        [weakSelf layoutSurface];
    }];
}

- (void)forward:(NSSet<UITouch*>*)touches phase:(atlan::shell::TouchPhase)phase {
    using atlan::shell::TouchPhase;
    const auto shown = self.shownRect;
    for (UITouch* touch in touches) {
        // Touches the launcher (presented over the guest) leaves unhandled travel up the responder chain to this
        // controller; only those that began on the guest's own view are the guest's.
        if (![touch.view isDescendantOfView:self.view]) continue;
        std::size_t slot = 0;
        while (slot < _fingers.size() && _fingers[slot] != touch) ++slot;
        if (slot == _fingers.size()) {
            if (phase != TouchPhase::down) continue;  // began before the surface took touches
            slot = 0;
            while (slot < _fingers.size() && _fingers[slot] != nil) ++slot;
            if (slot == _fingers.size()) _fingers.push_back(nil);
            _fingers[slot] = touch;
        }
        const CGPoint at = [touch locationInView:_metalView];
        const auto point = atlan::shell::to_surface(at.x, at.y, shown, self.touchSurface);
        _input.push(atlan::shell::TouchEvent{phase, static_cast<std::uint32_t>(slot), point.x, point.y,
                                             static_cast<std::uint64_t>(touch.timestamp * 1000.0)});
        if (phase == TouchPhase::up || phase == TouchPhase::cancel) _fingers[slot] = nil;
    }
}
- (void)touchesBegan:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event; [self forward:touches phase:atlan::shell::TouchPhase::down];
}
- (void)touchesMoved:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event; [self forward:touches phase:atlan::shell::TouchPhase::move];
}
- (void)touchesEnded:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event; [self forward:touches phase:atlan::shell::TouchPhase::up];
}
- (void)touchesCancelled:(NSSet<UITouch*>*)touches withEvent:(UIEvent*)event {
    (void)event; [self forward:touches phase:atlan::shell::TouchPhase::cancel];
}

// Where the navigation's position comes from: the device, or the developer setting's fixed position (launcher
// settings), switched live whenever the setting changes once the navigation has started.
- (void)startLocation {
    if (_locationSource == 0) {
        _locationSource = -1;  // wanted, source not chosen yet
        // The log says when the app was not in front, and the updates are asked for again when it returns: the
        // location service may stop them while the app is inactive.
        NSNotificationCenter* center = NSNotificationCenter.defaultCenter;
        [center addObserver:self selector:@selector(appBecameActive) name:UIApplicationDidBecomeActiveNotification object:nil];
        [center addObserver:self selector:@selector(appWillResign) name:UIApplicationWillResignActiveNotification object:nil];
    }
    [self applyLocationSource];
}
- (void)applyLocationSource {
    if (_locationSource == 0) return;
    LauncherSettings* settings = LauncherSettings.shared;
    if (settings.pinLocation) {
        if (_locationSource != 2) {
            [_location stopUpdatingLocation];
            __weak ShellViewController* weakSelf = self;
            _pinTimer = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*) { [weakSelf pushPinnedLocation]; }];
            _locationSource = 2;
        }
        NSString* where = [NSString stringWithFormat:@"%.6f, %.6f, %g", settings.pinnedLatitude, settings.pinnedLongitude,
                                                     settings.pinnedCourse];
        if (![where isEqualToString:_pinnedAt]) {
            _pinnedAt = where;
            [self note:[@"location pinned " stringByAppendingString:where]];
        }
        [self pushPinnedLocation];
        return;
    }
    if (_locationSource == 1) return;
    if (_locationSource == 2) [self note:@"location from the device"];
    [_pinTimer invalidate];
    _pinTimer = nil;
    _pinnedAt = nil;
    _locationSource = 1;
    if (!_location) {
        _location = [CLLocationManager new];
        _location.delegate = self;
        _location.desiredAccuracy = kCLLocationAccuracyBestForNavigation;
        _location.activityType = CLActivityTypeAutomotiveNavigation;
        _location.pausesLocationUpdatesAutomatically = NO;
    }
    const CLAuthorizationStatus status = _location.authorizationStatus;
    if (status == kCLAuthorizationStatusNotDetermined) [_location requestWhenInUseAuthorization];
    else if (status == kCLAuthorizationStatusDenied || status == kCLAuthorizationStatusRestricted) [self note:@"location denied"];
    else [_location startUpdatingLocation];
}
// The pinned position as a stationary fix: speed 0, the set heading, a good accuracy, the current time.
- (void)pushPinnedLocation {
    LauncherSettings* settings = LauncherSettings.shared;
    const auto now = static_cast<std::uint64_t>(NSDate.date.timeIntervalSince1970 * 1000.0);
    _input.push(atlan::shell::LocationFix{settings.pinnedLatitude, settings.pinnedLongitude, 0, 0, settings.pinnedCourse, 5, now});
}
- (void)locationManagerDidChangeAuthorization:(CLLocationManager*)manager {
    if (_locationSource != 1) return;  // the pinned position is in use
    const CLAuthorizationStatus status = manager.authorizationStatus;
    if (status == kCLAuthorizationStatusAuthorizedWhenInUse || status == kCLAuthorizationStatusAuthorizedAlways)
        [manager startUpdatingLocation];
    else if (status != kCLAuthorizationStatusNotDetermined) [self note:@"location denied"];
}
- (void)locationManager:(CLLocationManager*)manager didUpdateLocations:(NSArray<CLLocation*>*)locations {
    (void)manager;
    CLLocation* fix = locations.lastObject;
    if (_locationSource != 1 || !fix || fix.horizontalAccuracy < 0) return;  // an invalid fix carries no position
    atlan::shell::LocationFix out{fix.coordinate.latitude, fix.coordinate.longitude, fix.altitude, fix.speed,
                                  fix.course, fix.horizontalAccuracy,
                                  static_cast<std::uint64_t>(fix.timestamp.timeIntervalSince1970 * 1000.0)};
    out.speed_accuracy_mps = fix.speedAccuracy;
    out.course_accuracy_deg = fix.courseAccuracy;
    _input.push(out);
    [_laneWatch updateSpeed:fix.speed >= 0 ? fix.speed * 3.6 : -1];
}
- (void)locationManager:(CLLocationManager*)manager didFailWithError:(NSError*)error {
    if (error.code == kCLErrorLocationUnknown) return;
    const CLAuthorizationStatus status = manager.authorizationStatus;
    const UIApplicationState state = UIApplication.sharedApplication.applicationState;
    NSString* line = [NSString stringWithFormat:@"location failed: %@ code %ld, authorization %d, app state %ld", error.domain,
                                                (long)error.code, (int)status, (long)state];
    if (![line isEqualToString:_locationFailure]) { _locationFailure = line; [self note:line]; }  // once per kind until the app is active again
    // "Denied" while the app is in front and still allowed: the service stopped the updates; ask for them again
    // shortly. In the background an app allowed "while in use" gets none: appBecameActive asks again.
    const bool allowed = status == kCLAuthorizationStatusAuthorizedWhenInUse || status == kCLAuthorizationStatusAuthorizedAlways;
    if (error.code == kCLErrorDenied && allowed && _locationSource == 1 && state == UIApplicationStateActive) {
        __weak ShellViewController* weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ [weakSelf restartLocationUpdates]; });
    }
}
- (void)restartLocationUpdates {
    if (_locationSource != 1 || !_location) return;
    const CLAuthorizationStatus status = _location.authorizationStatus;
    if (status != kCLAuthorizationStatusAuthorizedWhenInUse && status != kCLAuthorizationStatusAuthorizedAlways) return;
    [_location stopUpdatingLocation];
    [_location startUpdatingLocation];
}
- (void)appBecameActive {
    [self note:@"app active"];
    _locationFailure = nil;
    [self restartLocationUpdates];
}
- (void)appWillResign {
    [self note:@"app inactive"];
}

- (NSString*)documentsPath {
    return [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject.path;
}

// The app as installed on Android: ATLAN/APP/atlan.dat or an APK in the ATLAN folder (adapters/atlan/app_package.hpp), in
// the app's Documents or in a folder the user picked in the launcher.
- (void)findPackage {
    LauncherSettings* settings = LauncherSettings.shared;
    NSString* folder = settings.atlanFolder;
    // Documents/ATLAN is where the app looks by itself; another data set beside it (ATLAN_RTA, ...) or a folder
    // picked elsewhere is mounted in its place. A data set in Documents keeps its own NAND state inside it.
    const BOOL standard = !settings.atlanFolderIsPicked &&
                          [folder.lastPathComponent caseInsensitiveCompare:@"ATLAN"] == NSOrderedSame &&
                          [folder.stringByDeletingLastPathComponent isEqualToString:self.documentsPath];
    _mapRoot = folder.length && !standard ? folder : nil;
    _stateRoot = _mapRoot && !settings.atlanFolderIsPicked ? [folder stringByAppendingPathComponent:@"NAND"] : nil;
    const std::string path = _mapRoot ? atlan::shell::find_package_in(_mapRoot.UTF8String)
                                      : atlan::shell::find_package(self.documentsPath.UTF8String);
    _package = path.empty() ? nil : [NSString stringWithUTF8String:path.c_str()];
}

- (BOOL)running {
    return _session && _session->state() == atlan::shell::SessionState::running;
}

// The first screen: the navigation itself when the user turned auto start on and the ATLAN folder is complete,
// otherwise the launcher (which also explains what is missing).
- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (_launched) return;
    _launched = YES;
    if (!LauncherSettings.shared.autoStart) { [self showLauncher]; return; }
    NSString* folder = LauncherSettings.shared.atlanFolder;
    __weak ShellViewController* weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        const bool ready = atlan::shell::inspect_atlan_data(folder.UTF8String ?: "").ready();
        dispatch_async(dispatch_get_main_queue(), ^{
            ShellViewController* strongSelf = weakSelf;
            if (!strongSelf) return;
            if (ready) [strongSelf startInLandscape];
            else [strongSelf showLauncher];
        });
    });
}

- (void)launcherWantsNavigation:(LauncherViewController*)launcher {
    (void)launcher;
    if (self.running) {
        // Back to the map after Turbo GPS sent the navigation behind it: the unit's home screen asks it forward.
        if (_atlanHidden && _adapter) _adapter->send_message(0x3e8, 0);  // REC_SCREEN_SIZE full
        _atlanHidden = NO;
        [self dismissViewControllerAnimated:YES completion:nil];
        return;
    }
    if (_stopped) { exit(0); }
    [self startInLandscape];
    __weak ShellViewController* weakSelf = self;
    [self dismissViewControllerAnimated:YES completion:^{ [weakSelf startIfLandscape]; }];
}

- (void)settingsChanged {
    [self layoutSurface];  // the notch inset may have been switched
    atlan::AppleAudioSink::set_duck_others(LauncherSettings.shared.duckOthers);
    [self applyLocationSource];  // the developer setting's fixed position, switched on or off or moved
    [self applyLaneWatch];
    [self applySessionLog];
}

// With the launcher's developer setting on (off by default), every log line, unfiltered, goes to
// Documents/logs/session-<time>.log (the newest five are kept). Switching it takes effect at once.
- (void)applySessionLog {
    if (LauncherSettings.shared.sessionLog)
        _logFile.open([self.documentsPath stringByAppendingPathComponent:@"logs"].UTF8String);
    else
        _logFile.close();
}

// The ADAS app's package: App/ADAS.dat beside the ATLAN folder in use (in Documents, or next to a picked folder).
- (NSString*)adasPackage {
    NSString* folder = LauncherSettings.shared.atlanFolder;
    for (NSString* root in @[folder.length ? folder.stringByDeletingLastPathComponent : @"", self.documentsPath]) {
        if (!root.length) continue;
        const std::string path = atlan::adas::find_package(root.UTF8String);
        if (!path.empty()) return [NSString stringWithUTF8String:path.c_str()];
    }
    return nil;
}

// Lane departure warning runs with the navigation when the launcher setting is on and the ADAS package is there.
- (void)applyLaneWatch {
    const BOOL wanted = LauncherSettings.shared.laneWarning && self.running;
    if (!wanted) {
        if (_laneWatch) { [_laneWatch stop]; _laneWatch = nil; [self note:@"lane watch off"]; }
        return;
    }
    if (_laneWatch) return;
    NSString* package = self.adasPackage;
    if (!package) { [self note:@"lane watch: no App/ADAS.dat"]; return; }
    __weak ShellViewController* weakSelf = self;
    _laneWatch = [[LaneWatch alloc] initWithPackage:package log:^(NSString* line) {
        dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf note:line]; });
    }];
    _laneWatch.orientation = self.view.window.windowScene.interfaceOrientation;
    // The navigation draws its own lane panel from the messages the ADAS app sent it on the unit.
    std::weak_ptr<atlan::shell::AtlanAdapter> adapter = _adapter;
    _laneWatch.panelHandler = ^(uint32_t param) {
        if (const auto target = adapter.lock()) target->send_message(LaneWatch.panelMessage, static_cast<std::int32_t>(param));
    };
    [_laneWatch start];
    [self note:[NSString stringWithFormat:@"lane watch on: %@", package.lastPathComponent]];
}

#pragma mark Turbo GPS

// The data set's ATLAN folder (the navigation's pictures are under it).
- (NSString*)atlanFolder {
    NSString* folder = LauncherSettings.shared.atlanFolder;
    return folder.length ? folder : [self.documentsPath stringByAppendingPathComponent:@"ATLAN"];
}

// The user's TurboGPS.dat: App/TurboGPS.dat of the SD card the ATLAN folder came from, or one in Documents.
- (NSString*)turboGPSPackage {
    const std::string path = atlan::turbogps::find_package({self.atlanFolder.UTF8String ?: "", self.documentsPath.UTF8String});
    return path.empty() ? nil : [NSString stringWithUTF8String:path.c_str()];
}

- (BOOL)launcherHasTurboGPS:(LauncherViewController*)launcher {
    (void)launcher;
    return self.turboGPSPackage != nil;
}

- (void)launcherWantsTurboGPS:(LauncherViewController*)launcher {
    (void)launcher;
    [self openTurboGPS];
}

// Turbo GPS over whatever shows (the launcher, or the navigation when its own app button asked for it).
- (void)openTurboGPS {
    if (!_turboGPS) {
        NSString* path = self.turboGPSPackage;
        if (!path) return;
        _turboGPS = [[TurboGPSViewController alloc] initWithPackagePath:path host:self];
        if (!_turboGPS) { [self note:@"turbogps: package unreadable"]; return; }
        [self note:[@"turbogps: " stringByAppendingString:path.lastPathComponent]];
    }
    UIViewController* top = self;
    while (top.presentedViewController) top = top.presentedViewController;
    if (top == _turboGPS) return;
    _turboGPS.landscapeOnly = YES;
    [self setLandscape:YES];
    [top presentViewController:_turboGPS animated:YES completion:nil];
}

// A message of the navigation app to the unit's other apps (main thread).
- (void)atlanMessage:(std::uint32_t)message param:(std::int32_t)param data:(NSData*)data {
    // Its app button on the map (SND_FUNCTION_APP_BTN) with the app Turbo GPS registered (FunctionInfo.TURBOGPS): the
    // unit's home screen passes it on and Turbo GPS comes to the front.
    if (message == 0x35 && param == 10) { [self openTurboGPS]; return; }
    // The navigation has started (SND_NAVI_INIT): with the user's Turbo GPS at hand its app button on the map is
    // Turbo GPS's, as the unit's launcher service (FAL) sets it at start-up; Turbo GPS itself sets it again whenever it
    // steps back (MainActivity$4).
    if (message == 0x11) {
        if (self.turboGPSPackage && _adapter) _adapter->send_message(0x42a, 10);  // REC_FUNC_APP_BTN, FunctionInfo.TURBOGPS
        return;
    }
    [_turboGPS atlanMessage:message param:param data:data];
}

- (BOOL)turboGPSAtlanRunning { return self.running; }

- (void)turboGPSSendToAtlan:(std::uint32_t)message param:(std::int32_t)param {
    if (!_adapter || !self.running) return;
    if (message == 0x3e8) _atlanHidden = param != 0;  // REC_SCREEN_SIZE
    _adapter->send_message(message, param);
}

// The navigation names its pictures by its own paths (ROOTPATH/ATLAN/...): the same file under the data set's folder.
- (NSString*)turboGPSHostPathForGuestPath:(NSString*)path {
    const NSRange found = [path rangeOfString:@"/atlan/" options:NSCaseInsensitiveSearch | NSBackwardsSearch];
    if (found.location == NSNotFound) return nil;
    return [self.atlanFolder stringByAppendingPathComponent:[path substringFromIndex:NSMaxRange(found)]];
}

- (void)turboGPSShowAtlan {
    _atlanHidden = NO;
    if (self.running) { [self dismissViewControllerAnimated:YES completion:nil]; return; }
    if (_launcher) [self launcherWantsNavigation:_launcher];
}

- (void)turboGPSShowHome {
    __weak ShellViewController* weakSelf = self;
    UIViewController* presenter = _turboGPS.presentingViewController;
    if (!presenter) { [self showLauncher]; return; }
    [presenter dismissViewControllerAnimated:YES completion:^{ [weakSelf showLauncher]; }];
}

- (void)turboGPSFinished {
    TurboGPSViewController* finished = _turboGPS;
    _turboGPS = nil;
    (void)finished;
}

// Posted on any thread.
- (void)framePolicyChanged {
    __weak ShellViewController* weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf applyFramePolicy]; });
}

// Frames slow down when the device is hot, and in Low Power Mode, below the 20 per second the run allows at most.
// A phone in a car mount, charging, with the screen on, often reports `serious` for a whole drive, so that state
// only trims the rate; `fair` keeps it.
- (void)applyFramePolicy {
    if (!_session) return;
    NSProcessInfo* info = NSProcessInfo.processInfo;
    std::uint32_t floor = 0;
    switch (info.thermalState) {
    case NSProcessInfoThermalStateSerious: floor = 67; break;    // 15 frames per second
    case NSProcessInfoThermalStateCritical: floor = 100; break;  // 10
    default: break;
    }
    if (info.lowPowerModeEnabled) floor = std::max<std::uint32_t>(floor, 100);
    _session->set_frame_interval_floor_ms(floor);
    [self note:[NSString stringWithFormat:@"frame floor %u ms (thermal %ld, low power %d)", floor,
                                          static_cast<long>(info.thermalState), info.lowPowerModeEnabled ? 1 : 0]];
}

// A line of the shell itself, kept in the session log file.
- (void)note:(NSString*)line {
    _logFile.write(line.UTF8String ?: "?");
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.blackColor;
    _metalView = [UIView new];
    _metalView.layer.opaque = YES;
    _metalView.multipleTouchEnabled = YES;
    _metalView.backgroundColor = UIColor.blackColor;
    self.view.multipleTouchEnabled = YES;
    [self.view insertSubview:_metalView atIndex:0];
    _metalView.frame = self.view.bounds;
    _metalView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self applySessionLog];
    try {
        const auto demo = atlan::run_demo();
        [self note:[NSString stringWithFormat:@"selftest %u", demo.value]];
    } catch (const std::exception&) {
        [self note:@"selftest failed"];
    }
    atlan::AppleAudioSink::set_duck_others(LauncherSettings.shared.duckOthers);
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(settingsChanged)
        name:LauncherSettingsDidChange object:nil];
    // The device getting warm or Low Power Mode lowers the frame rate (applyFramePolicy).
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(framePolicyChanged)
        name:NSProcessInfoThermalStateDidChangeNotification object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(framePolicyChanged)
        name:NSProcessInfoPowerStateDidChangeNotification object:nil];
}

// The launcher over the guest, which keeps running underneath (the guest's home button, a finished run, or the
// first screen of the app).
- (void)showLauncher {
    if (!_launcher) _launcher = [[LauncherViewController alloc] initWithDelegate:self];
    _launcher.running = self.running;
    [self setLandscape:self.running];
    if (self.presentedViewController) return;
    [self presentViewController:_launcher animated:_launched && self.running completion:nil];
}

- (void)watchSession {
    if (self.running || !_session) return;
    [_watch invalidate];
    _watch = nil;
    [self applyLaneWatch];  // the camera goes off with the run
    // A run that stopped on its own is not started again in this process: a second guest session after a stop has
    // crashed the app. The launcher offers to close the app instead; opening it again starts cleanly.
    _stopped = YES;
    if (!_launcher) _launcher = [[LauncherViewController alloc] initWithDelegate:self];
    _launcher.stopped = YES;
    [self showLauncher];
}

- (void)runGuest {
    if (_session) { _session->stop(); _session->join(); _session.reset(); }
    [self findPackage];
    NSString* library = _package;
    if (!library) { [self note:@"library missing"]; return; }
    [self note:library.lastPathComponent];
    __weak ShellViewController* weakSelf = self;
    atlan::shell::SessionConfig config;
    atlan::shell::AtlanAdapter::Config app;  // the app's Java side: network and the guest's surface size
    config.library_path = library.UTF8String;
    config.audio_sink = &_audio;
    config.data_root = self.documentsPath.UTF8String;
    const auto display = self.shownRect;  // the display less the notch's strip
    _surface.set(atlan::shell::render_size(display.width, display.height,
                                           self.view.window.screen.nativeScale ?: UIScreen.mainScreen.nativeScale));
    config.surface = &_surface;
    // The guest's own quit (its exit dialog): leave like the Android app does. The session thread has finished its
    // work by then; a short delay lets the last log line and sound out.
    config.on_guest_exit = [] {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.3 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ exit(0); });
    };
    config.frame_interval_ms = 50;  // 20 frames per second at most, for heat
    config.still_frame_interval_ms = 100;  // a picture that does not change: 10, then 5 frames per second
    config.still_timer_slack_ms = 20;  // and the guest's polling threads are served 50 times a second at most meanwhile
    // Heat options (launcher settings), read when the navigation starts.
    const bool steadyFrames = LauncherSettings.shared.steadyFrames, efficientCores = LauncherSettings.shared.efficientCores;
    if (steadyFrames) config.steady_drive_interval_ms = 100;  // a straight road at an even speed: 10 frames per second
    if (efficientCores) config.on_thread_start = [] { pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0); };
    [self note:[NSString stringWithFormat:@"heat options: steady frames %d, efficient cores %d", steadyFrames ? 1 : 0, efficientCores ? 1 : 0]];
    _guestSurface.store(0);
    (void)_input.drain();
    config.input = &_input;
    config.interactive = true;
    config.render_on_demand = true;
    LauncherSettings* settings = LauncherSettings.shared;
    const bool perfLog = settings.perfLog, networkLog = settings.networkLog;
    config.perf_log = perfLog;  // the 10-second frame report also lists block cache coverage and the busiest imports
    if (_mapRoot) app.map_root = _mapRoot.UTF8String;
    if (_stateRoot) app.state_root = _stateRoot.UTF8String;
    app.http = atlan::apple_http_fetch();
    app.network_available = atlan::apple_network_available();
    // Optional byte signatures for run-time library functions the guest image does not export.
    config.native_signatures = [self appFilePath:@"native.sig"].UTF8String;
    if (settings.profiler) {
        // The per-function profiler (launcher settings) writes its files to Documents/profile.
        NSString* profileFolder = [self.documentsPath stringByAppendingPathComponent:@"profile"];
        [NSFileManager.defaultManager createDirectoryAtPath:profileFolder withIntermediateDirectories:YES attributes:nil error:nil];
        config.profile_path = [profileFolder stringByAppendingPathComponent:@"p"].UTF8String;
    }
    {
        std::string why;
        if (auto bindings = atlan::shell::load_input_bindings(self.inputBindingsPath.UTF8String, why)) {
            config.input_bindings = std::move(*bindings);
            [self note:config.input_bindings.empty() ? @"input bindings missing" : @"input bindings ok"];
        } else {
            [self note:[NSString stringWithFormat:@"input bindings rejected: %s", why.c_str()]];
        }
    }
    [self startLocation];
    // perf-<time>.log and net-<time>.log beside the session log in Documents/logs, with its time (the newest five of
    // each are kept); the files the app wrote straight into Documents before are removed.
    const std::string logsPath = [self.documentsPath stringByAppendingPathComponent:@"logs"].UTF8String;
    std::string stamp = _logFile.stamp();
    if (stamp.empty()) stamp = atlan::shell::log_stamp();
    const std::string perfPath = perfLog ? atlan::shell::prepare_log(logsPath, "perf", stamp) : std::string();
    const std::string netPath = networkLog ? atlan::shell::prepare_log(logsPath, "net", stamp) : std::string();
    if (!perfPath.empty()) std::remove(perfPath.c_str());  // a second run under the same stamp starts its own file
    if (!netPath.empty()) std::remove(netPath.c_str());
    std::remove([self.documentsPath stringByAppendingPathComponent:@"perf.log"].UTF8String);
    std::remove([self.documentsPath stringByAppendingPathComponent:@"net.log"].UTF8String);
    // A CAMetalLayer sublayer sized in native pixels; GL output is presented there.
    {
        const auto size = _surface.get();
        [_layer removeFromSuperlayer];  // the previous run's layer
        CAMetalLayer* layer = [CAMetalLayer layer];
        layer.drawableSize = CGSizeMake(size.width, size.height);
        layer.contentsGravity = kCAGravityResize;
        [_metalView.layer addSublayer:layer];
        _layer = layer;
        _gl = std::make_unique<atlan::MetalGlBackend>((__bridge void*)layer);
        _margin = std::make_unique<atlan::MarginGlBackend>(*_gl);
        _margin->set_scene_names(atlan::shell::AtlanAdapter::position_attribute, atlan::shell::AtlanAdapter::clip_matrix);
        [self layoutSurface];
        atlan::shell::SessionLogFile* logFile = &_logFile;  // outlives the backend and the session
        _gl->set_log([logFile](const std::string& line) { logFile->write("gl " + line); });
        config.gl_backend = _margin.get();
        // The guest sizes its GL surface itself (MainActivity.setSurfaces); render at exactly that size and show
        // it in the aspect-fitting rectangle of the view.
        std::atomic<std::uint64_t>* guestSurface = &_guestSurface;  // outlives the session (joined in dealloc)
        app.on_set_surfaces = [weakSelf, guestSurface](std::int32_t width, std::int32_t height) {
            if (width > 0 && height > 0)
                guestSurface->store((std::uint64_t{static_cast<std::uint32_t>(width)} << 32) | static_cast<std::uint32_t>(height));
            dispatch_async(dispatch_get_main_queue(), ^{
                if (width > 0 && height > 0) [weakSelf layoutSurface];  // the drawable: that size plus the strip
            });
        };
    }
    app.on_home = [weakSelf] {
        dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf showLauncher]; });
    };
    // The app's messages to the unit's other apps: Turbo GPS reads its turn and camera boxes from them.
    app.on_message = [weakSelf](std::uint32_t message, std::int32_t param, const std::vector<std::uint8_t>& bytes) {
        if (message != 0x35 && message != 0x64 && message != 0x65 && message != 0x13 && message != 0x11) return;  // what Turbo GPS takes
        NSData* data = [NSData dataWithBytes:bytes.data() length:bytes.size()];
        dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf atlanMessage:message param:param data:data]; });
    };
    _adapter = std::make_shared<atlan::shell::AtlanAdapter>(std::move(app));
    config.adapter = _adapter;
    _session = std::make_unique<atlan::shell::GuestSession>(
        config,
        [perfPath, netPath, perfLog, networkLog, logFile = &_logFile](const std::string& line) {
            logFile->write(line);
            // Performance lines are also kept in logs/perf-<time>.log and network lines in logs/net-<time>.log, which
            // the Files app can open and share, when the launcher's developer settings ask for them.
            const bool network = line.starts_with("net ") || line.starts_with("http ") || line.starts_with("java online") ||
                                 line.starts_with("java MainActivity.IsConnected");
            const std::string& path = network ? netPath : perfPath;
            if (!path.empty() && ((perfLog && line.starts_with("perf ")) || (networkLog && network))) {
                if (std::FILE* file = std::fopen(path.c_str(), "a")) {
                    std::fputs(line.c_str(), file);
                    std::fputc('\n', file);
                    std::fclose(file);
                }
            }
        });
    if (!_session->start()) { [self note:@"thread start failed"]; return; }
    [self applyFramePolicy];
    [self applyLaneWatch];
    UIApplication.sharedApplication.idleTimerDisabled = YES;  // a navigation screen stays on without touches
    [_watch invalidate];
    _watch = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*) { [weakSelf watchSession]; }];
}

- (void)dealloc {
    if (_session) { _session->stop(); _session->join(); }
}
@end

@interface RuntimeAppDelegate : UIResponder <UIApplicationDelegate>
@property(nonatomic, strong) UIWindow* window;
@end

@implementation RuntimeAppDelegate
- (BOOL)application:(UIApplication*)application
    didFinishLaunchingWithOptions:(NSDictionary*)options {
    (void)application;
    (void)options;
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    self.window.rootViewController = [ShellViewController new];
    [LauncherSettings.shared applyAppearanceTo:self.window];
    [self.window makeKeyAndVisible];
    return YES;
}
@end

int main(int argc, char* argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(RuntimeAppDelegate.class));
    }
}
