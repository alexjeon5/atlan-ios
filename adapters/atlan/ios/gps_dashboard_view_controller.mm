// SPDX-License-Identifier: GPL-2.0-or-later
#import "gps_dashboard_view_controller.h"
#import "launcher_kit.h"
#import "launcher_style.h"
#import "launcher_text.h"
#import <CoreLocation/CoreLocation.h>
#include <algorithm>
#include <cmath>

namespace text = launcher_text;

namespace {
constexpr double dial_top_speed = 240;  // km/h at the end of the dial
constexpr double stale_after = 5;       // seconds without a new fix before the state reads as searching

NSString* compass(double degrees) {
    NSArray<NSString*>* names = @[text::north, text::north_east, text::east, text::south_east,
                                  text::south, text::south_west, text::west, text::north_west];
    const auto index = static_cast<NSUInteger>(std::lround(std::fmod(degrees + 360.0, 360.0) / 45.0)) % 8;
    return names[index];
}
}

// The speed dial: an open ring (270°) filled up to the speed, the number in the middle and its unit under it.
@interface GPSDial : UIView
@property(nonatomic) double speed;  // km/h; negative when unknown
@end

@implementation GPSDial {
    CAShapeLayer* _track;
    CAShapeLayer* _fill;
    UILabel* _number;
    UILabel* _unit;
}

- (instancetype)initWithFrame:(CGRect)frame {
    if ((self = [super initWithFrame:frame])) {
        _track = [CAShapeLayer layer];
        _fill = [CAShapeLayer layer];
        for (CAShapeLayer* layer in @[_track, _fill]) {
            layer.fillColor = UIColor.clearColor.CGColor;
            layer.lineCap = kCALineCapRound;
            [self.layer addSublayer:layer];
        }
        _fill.strokeEnd = 0;
        _number = [UILabel new];
        _number.textAlignment = NSTextAlignmentCenter;
        _number.adjustsFontSizeToFitWidth = YES;
        _unit = LKLabel(text::kmh, LauncherMetrics::current().body, UIFontWeightRegular, LauncherColor.muted);
        _unit.textAlignment = NSTextAlignmentCenter;
        UIStackView* middle = LKColumn(@[_number, _unit], 0);
        middle.alignment = UIStackViewAlignmentCenter;
        middle.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:middle];
        [NSLayoutConstraint activateConstraints:@[
            [middle.centerXAnchor constraintEqualToAnchor:self.centerXAnchor],
            [middle.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [middle.widthAnchor constraintLessThanOrEqualToAnchor:self.widthAnchor multiplier:0.7],
        ]];
        self.speed = -1;
    }
    return self;
}

- (void)setSpeed:(double)speed {
    _speed = speed;
    _number.text = speed < 0 ? text::unknown : [NSString stringWithFormat:@"%ld", std::lround(speed)];
    [CATransaction begin];
    [CATransaction setAnimationDuration:0.4];
    _fill.strokeEnd = speed <= 0 ? 0 : std::min(speed, dial_top_speed) / dial_top_speed;
    [CATransaction commit];
}

- (void)layoutSubviews {
    [super layoutSubviews];
    const CGFloat side = std::min(self.bounds.size.width, self.bounds.size.height);
    const CGFloat width = std::max<CGFloat>(6, side * 0.05);
    const CGPoint centre = CGPointMake(CGRectGetMidX(self.bounds), CGRectGetMidY(self.bounds));
    UIBezierPath* ring = [UIBezierPath bezierPathWithArcCenter:centre radius:(side - width) / 2
                                                    startAngle:0.75 * M_PI endAngle:2.25 * M_PI clockwise:YES];
    for (CAShapeLayer* layer in @[_track, _fill]) {
        layer.frame = self.bounds;
        layer.path = ring.CGPath;
        layer.lineWidth = width;
    }
    _number.font = LauncherFont(std::round(side * 0.3), UIFontWeightSemibold);
    _number.textColor = LauncherColor.ink;
    [self updateColors];
}

- (void)updateColors {
    _track.strokeColor = LauncherColor.raised.CGColor;
    _fill.strokeColor = LauncherColor.accent.CGColor;
}

- (void)traitCollectionDidChange:(UITraitCollection*)previous {
    [super traitCollectionDidChange:previous];
    [self updateColors];
}
@end

@interface GPSDashboardViewController () <CLLocationManagerDelegate>
@end

@implementation GPSDashboardViewController {
    NSString* _navigationTitle;
    void (^_onNavigation)(void);
    CLLocationManager* _manager;
    CLLocation* _last;
    NSTimer* _timer;
    GPSDial* _dial;
    UIView* _dot;
    UILabel* _state;
    UILabel* _accuracy;
    UILabel* _altitude;
    UILabel* _course;
    UILabel* _position;
    UIView* _content;
    BOOL _builtPortrait;
}

- (instancetype)initWithNavigationTitle:(NSString*)title onNavigation:(void (^)(void))onNavigation {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        _navigationTitle = title;
        _onNavigation = [onNavigation copy];
        self.modalPresentationStyle = UIModalPresentationFullScreen;
        self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    }
    return self;
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
    return _landscapeOnly ? UIInterfaceOrientationMaskLandscape : UIInterfaceOrientationMaskAll;
}

- (BOOL)portrait {
    const CGSize size = self.view.bounds.size;
    return size.height > size.width;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = LauncherColor.bg;
    _manager = [CLLocationManager new];
    _manager.delegate = self;
    _manager.desiredAccuracy = kCLLocationAccuracyBestForNavigation;
    _manager.activityType = CLActivityTypeAutomotiveNavigation;
    _manager.distanceFilter = kCLDistanceFilterNone;
    [self build];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    if (self.portrait != _builtPortrait) [self build];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    if (_manager.authorizationStatus == kCLAuthorizationStatusNotDetermined) [_manager requestWhenInUseAuthorization];
    [_manager startUpdatingLocation];
    __weak GPSDashboardViewController* weakSelf = self;
    _timer = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*) { [weakSelf refresh]; }];
    [self refresh];
}

- (void)viewDidDisappear:(BOOL)animated {
    [super viewDidDisappear:animated];
    [_manager stopUpdatingLocation];
    [_timer invalidate];
    _timer = nil;
}

// The screen from the building blocks the launcher uses; values are filled in by refresh.
- (void)build {
    const auto& m = LauncherMetrics::current();
    [_content removeFromSuperview];
    _builtPortrait = self.portrait;
    __weak GPSDashboardViewController* weakSelf = self;

    UIButton* back = LKButton(text::back, @"chevron.left", LKButtonSecondary, m.iconButton,
                              ^{ [weakSelf dismissViewControllerAnimated:YES completion:nil]; });
    _dot = LKDot(LauncherColor.muted, 8);
    _state = LKValue(@"");
    UIView* top = LKRow(@[back, LKSpacer(), LKRow(@[_dot, _state], 8)], 12);

    _dial = [GPSDial new];
    _accuracy = LKValue(text::unknown);
    _altitude = LKValue(text::unknown);
    _course = LKValue(text::unknown);
    _position = LKValue(text::unknown);
    LKCard* values = LKGroup(@[LKListRow(text::gps_accuracy, nil, _accuracy, m.row, NO, LauncherColor.ink2),
                               LKListRow(text::gps_altitude, nil, _altitude, m.row, NO, LauncherColor.ink2),
                               LKListRow(text::gps_course, nil, _course, m.row, NO, LauncherColor.ink2),
                               LKListRow(text::gps_position, nil, _position, m.row, NO, LauncherColor.ink2)]);
    UIButton* map = LKButton(_navigationTitle, @"map", LKButtonPrimary, m.button, ^{
        GPSDashboardViewController* strongSelf = weakSelf;
        if (strongSelf && strongSelf->_onNavigation) strongSelf->_onNavigation();
    });

    // The dial stays round and as large as the room left for it allows.
    UIView* dialRoom = [UIView new];
    _dial.translatesAutoresizingMaskIntoConstraints = NO;
    [dialRoom addSubview:_dial];
    NSLayoutConstraint* fillWidth = [_dial.widthAnchor constraintEqualToAnchor:dialRoom.widthAnchor];
    NSLayoutConstraint* fillHeight = [_dial.heightAnchor constraintEqualToAnchor:dialRoom.heightAnchor];
    fillWidth.priority = fillHeight.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
        [_dial.widthAnchor constraintEqualToAnchor:_dial.heightAnchor],
        [_dial.widthAnchor constraintLessThanOrEqualToAnchor:dialRoom.widthAnchor],
        [_dial.heightAnchor constraintLessThanOrEqualToAnchor:dialRoom.heightAnchor],
        [_dial.centerXAnchor constraintEqualToAnchor:dialRoom.centerXAnchor],
        [_dial.centerYAnchor constraintEqualToAnchor:dialRoom.centerYAnchor],
        fillWidth, fillHeight,
    ]];
    [dialRoom setContentHuggingPriority:1 forAxis:UILayoutConstraintAxisVertical];
    [dialRoom setContentHuggingPriority:1 forAxis:UILayoutConstraintAxisHorizontal];
    [dialRoom setContentCompressionResistancePriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisVertical];

    UIView* body;
    if (_builtPortrait) {
        body = LKColumn(@[dialRoom, values, map], m.gap + 8);
    } else {
        UIStackView* side = LKColumn(@[values, LKSpacer(), map], m.gap);
        LKSize(side, m.startColumn + 40, 0);
        UIStackView* row = LKRow(@[dialRoom, side], 32);
        row.alignment = UIStackViewAlignmentFill;
        body = row;
    }

    _content = LKColumn(@[top, body], m.gap + 4);
    _content.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:_content];
    UILayoutGuide* safe = self.view.safeAreaLayoutGuide;
    const CGFloat inset = m.container.width > 0 ? 40 : 20;
    [NSLayoutConstraint activateConstraints:@[
        [_content.topAnchor constraintEqualToAnchor:safe.topAnchor constant:16],
        [_content.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-16],
        [_content.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:inset],
        [_content.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-inset],
    ]];
    [self refresh];
}

- (void)refresh {
    if (!_state) return;
    const CLAuthorizationStatus authorization = _manager.authorizationStatus;
    const BOOL denied = authorization == kCLAuthorizationStatusDenied || authorization == kCLAuthorizationStatusRestricted;
    const BOOL fresh = _last && -_last.timestamp.timeIntervalSinceNow < stale_after && _last.horizontalAccuracy >= 0;
    _state.text = denied ? text::gps_denied : fresh ? text::gps_fix : text::gps_searching;
    _dot.backgroundColor = denied ? LauncherColor.negative : fresh ? LauncherColor.positive : LauncherColor.muted;
    if (!_last || denied) {
        _dial.speed = -1;
        return;
    }
    CLLocation* fix = _last;
    _dial.speed = fresh && fix.speed >= 0 ? fix.speed * 3.6 : -1;
    _accuracy.text = [NSString stringWithFormat:@"±%ld m", std::lround(fix.horizontalAccuracy)];
    _altitude.text = fix.verticalAccuracy >= 0 ? [NSString stringWithFormat:@"%ld m", std::lround(fix.altitude)] : text::unknown;
    _course.text = fix.course >= 0 ? [NSString stringWithFormat:@"%@ %ld°", compass(fix.course), std::lround(fix.course) % 360]
                                   : text::unknown;
    _position.text = [NSString stringWithFormat:@"%.5f, %.5f", fix.coordinate.latitude, fix.coordinate.longitude];
}

#pragma mark CLLocationManagerDelegate

- (void)locationManager:(CLLocationManager*)manager didUpdateLocations:(NSArray<CLLocation*>*)locations {
    (void)manager;
    if (CLLocation* fix = locations.lastObject) _last = fix;
    [self refresh];
}

- (void)locationManager:(CLLocationManager*)manager didFailWithError:(NSError*)error {
    (void)manager;
    (void)error;
    [self refresh];
}

- (void)locationManagerDidChangeAuthorization:(CLLocationManager*)manager {
    const CLAuthorizationStatus status = manager.authorizationStatus;
    if (status == kCLAuthorizationStatusAuthorizedWhenInUse || status == kCLAuthorizationStatusAuthorizedAlways)
        [manager startUpdatingLocation];
    [self refresh];
}
@end
