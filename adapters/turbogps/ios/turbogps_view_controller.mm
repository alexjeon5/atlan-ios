// SPDX-License-Identifier: GPL-2.0-or-later
#import "turbogps_view_controller.h"
#import "android_screen.h"
#import <CoreLocation/CoreLocation.h>
#include "adapters/turbogps/turbogps_logic.hpp"
#include "adapters/turbogps/turbogps_package.hpp"
#include "shell/input.hpp"
#include <cmath>
#include <memory>
#include <string>

namespace logic = atlan::turbogps;

namespace {
// MessageToAtlan / MessageFromAtlan ids (the units' common library).
constexpr std::uint32_t rec_screen_size = 0x3e8, rec_nip_start = 0x3ef, rec_nip_end = 0x3f0, rec_func_app_btn = 0x42a;
constexpr std::uint32_t snd_display_comp = 0x13, snd_tbt_info = 0x64, snd_safe_info = 0x65;
constexpr std::int32_t function_turbogps = 10;  // FunctionInfo.TURBOGPS

// MainFragment.byteArrayToString: the text up to the first NUL.
NSString* text_of(NSData* data) {
    const auto* bytes = static_cast<const char*>(data.bytes);
    std::size_t length = 0;
    while (length < data.length && bytes[length] != 0) ++length;
    return [[NSString alloc] initWithBytes:bytes length:length encoding:NSUTF8StringEncoding];
}
}

@interface TurboGPSViewController () <CLLocationManagerDelegate>
@end

@implementation TurboGPSViewController {
    std::unique_ptr<atlan::turbogps::Package> _package;
    __weak id<TurboGPSHost> _host;
    AndroidScreen* _screen;
    // MainActivity
    BOOL _playFlag;           // mPlayFlag
    NSString* _screenMode;    // mScreenMode: "301" full, "300" hidden
    NSString* _modelName;     // Utils.getModelName
    // MainFragment
    int _curSpeed;            // mnCurSpeed
    BOOL _gpsFixed;           // mIsGpsFixed
    int _curAniType;          // mnCurAniType
    BOOL _useObd;             // mUseObd: no OBD reader reaches this device
    BOOL _isMetrics;          // mIsMetrics
    CLLocationManager* _locationManager;  // mLocationManager
    CLLocation* _lastFix;
    NSTimer* _gpsStatusTimer;  // GpsStatus.Listener: the system reports satellite changes; here once a second
    NSTimer* _hdopTimer;       // mHDOPLCODETimer
    BOOL _layoutDone;          // MainFragment$9 ran
    std::int32_t _tbtParam, _safeParam;
    NSData* _tbtData;
    NSData* _safeData;
    // View ids (R.id), looked up by name so either version of the package fits.
    std::uint32_t _idActivityMain, _idContainer, _idTopBar, _idBottomBar, _idFlipper;
    std::uint32_t _idBg, _idSpeedBg, _idNeedle, _idGpsAni, _idSpeed, _idGpsState, _idAni;
    std::uint32_t _idTbtImage, _idTbtFrame, _idSafeImage, _idTbtText, _idSafeText, _idSafeMemory, _idSafeFile, _idHdop;
    std::uint32_t _idBtnAtlan, _idBtnMini, _idBtnHalf, _idBtnFull, _idBtnHelp, _idBtnExit, _idTitle, _idTopPip;
    std::uint32_t _idHome, _idMap, _idVoice, _idMenu, _idVolMinus, _idVolMute, _idVolPlus, _idMusic, _idAmPm, _idClock;
    std::uint32_t _idBottomPip, _idSignal;
    NSTimer* _clockTimer;
}

- (instancetype)initWithPackagePath:(NSString*)path host:(id<TurboGPSHost>)host {
    std::unique_ptr<atlan::turbogps::Package> package;
    try {
        package = atlan::turbogps::Package::open(path.UTF8String);
    } catch (const std::exception&) {
        return nil;
    }
    if ((self = [super initWithNibName:nil bundle:nil])) {
        _package = std::move(package);
        _host = host;
        _screenMode = @"301";
        _curAniType = 0x100;
        _isMetrics = YES;
        // The unit's model (Utils.getModelName reads the system's model property): its firmware image beside the
        // App folder names it (MON5.img on the 5-inch units).
        NSString* root = path.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent;
        _modelName = @"";
        for (NSString* name in [NSFileManager.defaultManager contentsOfDirectoryAtPath:root error:nil])
            if ([name.pathExtension.lowercaseString isEqualToString:@"img"] && [name.uppercaseString hasPrefix:@"MON"])
                _modelName = name.stringByDeletingPathExtension.uppercaseString;
        self.modalPresentationStyle = UIModalPresentationFullScreen;
        self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    }
    return self;
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
    return _landscapeOnly ? UIInterfaceOrientationMaskLandscape : UIInterfaceOrientationMaskAll;
}
- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }

- (std::uint32_t)rid:(NSString*)name { return [_screen resourceId:name]; }

- (void)lookUpIds {
    _idActivityMain = [self rid:@"id/activity_main"];
    _idContainer = [self rid:@"id/containerMain"];
    _idTopBar = [self rid:@"id/topBarView1"];
    _idBottomBar = [self rid:@"id/bottomBarView1"];
    _idFlipper = [self rid:@"id/flipper"];
    _idBg = [self rid:@"id/turbogps_bg"];
    _idSpeedBg = [self rid:@"id/imageViewSpeedBg"];
    _idNeedle = [self rid:@"id/imageViewNeedle"];
    _idGpsAni = [self rid:@"id/imageViewGPSAni"];
    _idSpeed = [self rid:@"id/textViewSpeed"];
    _idGpsState = [self rid:@"id/imageViewGpsStateOn"];
    _idAni = [self rid:@"id/imageViewAni"];
    _idTbtImage = [self rid:@"id/imageViewTBTINFO"];
    _idTbtFrame = [self rid:@"id/frameLayoutTBTINFO"];
    _idSafeImage = [self rid:@"id/imageViewSAFEINFO"];
    _idTbtText = [self rid:@"id/textViewTBTINFO"];
    _idSafeText = [self rid:@"id/textViewSAFEINFO"];
    _idSafeMemory = [self rid:@"id/imageViewSafeDriveInfoMemory"];
    _idSafeFile = [self rid:@"id/imageViewSafeDriveInfoFile"];
    _idHdop = [self rid:@"id/textViewHDOPLCODE"];
    _idBtnAtlan = [self rid:@"id/btnAtlan"];
    _idBtnMini = [self rid:@"id/btnMini"];
    _idBtnHalf = [self rid:@"id/btnHalf"];
    _idBtnFull = [self rid:@"id/btnFull"];
    _idBtnHelp = [self rid:@"id/btnHelp"];
    _idBtnExit = [self rid:@"id/btnExit"];
    _idTitle = [self rid:@"id/textViewTitle"];
    _idTopPip = [self rid:@"id/relativeBottomPip"];
    _idHome = [self rid:@"id/buttonHome"];
    _idMap = [self rid:@"id/buttonMap"];
    _idVoice = [self rid:@"id/buttonVoice"];
    _idMenu = [self rid:@"id/buttonMenu"];
    _idVolMinus = [self rid:@"id/buttonVolMinus"];
    _idVolMute = [self rid:@"id/buttonVolMute"];
    _idVolPlus = [self rid:@"id/buttonVolPlus"];
    _idMusic = [self rid:@"id/buttonMusicControl"];
    _idAmPm = [self rid:@"id/tv_am_pm"];
    _idClock = [self rid:@"id/tv_clock"];
    _idBottomPip = [self rid:@"id/linearLayoutBottombarPip"];
    _idSignal = [self rid:@"id/iv_signal"];
}

#pragma mark MainActivity

// MainActivity.onCreate
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.blackColor;
    _screen = [[AndroidScreen alloc] initWithPackage:_package.get()];
    _screen.customLayouts = @{
        @"com.finedigital.commonui.TopBarView": @"layout/top_bar",
        @"com.finedigital.commonui.BottomBarView": @"layout/bottom_bar",
    };
    _screen.frame = self.view.bounds;
    _screen.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:_screen];
    [_screen setContentLayout:@"layout/activity_main"];  // setContentView(R.layout.activity_main)
    [self lookUpIds];
    // findViewById(R.id.activity_main).setBackgroundResource(TopBarView.getBackgroundResourceId(TYPE_FULL))
    [_screen setBackgroundResource:[self topBarBackground] ofView:_idActivityMain];
    [self appStart];
    [self initTopBar];
    [self initBottomBar];
    [self initComponent];
    // The fragment (FragmentTransaction.add(R.id.containerMain, mMainFragment)).
    [_screen addLayout:@"layout/fragment_main" toView:_idContainer];
    [self lookUpIds];
    [self fragmentCreateView];
    if (!_playFlag) _playFlag = YES;  // the Atlan and common receivers: messages reach atlanMessage:
}

// MainActivity.appStart / appDestroy tell the unit's other apps; none exist here.
- (void)appStart {}
- (void)appDestroy {}

// MainActivity.initComponent
- (void)initComponent {
    [self setBottomButton:_idMenu enabled:NO];  // mBottomBarView.setEnableButton(MENU, false)
    // CommonHelpInfo.isHelpHTML("TurboGPS"): the help pages live on the unit's own storage, so help stays off.
}

// MainActivity.onResume
- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    if ([_host turboGPSAtlanRunning]) {
        [_host turboGPSSendToAtlan:rec_screen_size param:2];
        [_host turboGPSSendToAtlan:rec_nip_start param:2];
    }
    [self setFucFull];
    [self fragmentResume];
}

// MainActivity.onPause
- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    __weak TurboGPSViewController* weakSelf = self;
    // MainActivity$4, half a second later: Atlan's app button becomes Turbo GPS's.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        TurboGPSViewController* strongSelf = weakSelf;
        if (strongSelf && strongSelf->_playFlag) [strongSelf->_host turboGPSSendToAtlan:rec_func_app_btn param:function_turbogps];
    });
    if ([_host turboGPSAtlanRunning]) [_host turboGPSSendToAtlan:rec_nip_end param:1];
}

- (void)viewDidDisappear:(BOOL)animated {
    [super viewDidDisappear:animated];
    [self fragmentPause];
}

// MainActivity.onDestroy (after closeApp): Atlan's app button goes back to nothing.
- (void)destroy {
    [_host turboGPSSendToAtlan:rec_func_app_btn param:0];
    _playFlag = NO;
    [self fragmentDestroyView];
}

- (void)setFucFull { _screenMode = @"301"; }
- (void)setFucHide { _screenMode = @"300"; }

// MainActivity.onTopBarClick
- (void)topBarClick:(NSString*)type {
    if ([type isEqualToString:@"TYPE_ATLAN"]) {
        if ([_host turboGPSAtlanRunning]) [_host turboGPSSendToAtlan:rec_screen_size param:0];
        [self setFucHide];
        [_host turboGPSShowAtlan];
    } else if ([type isEqualToString:@"TYPE_CLOSE"]) {
        if ([_host turboGPSAtlanRunning]) {
            [_host turboGPSSendToAtlan:rec_func_app_btn param:0];
            [_host turboGPSSendToAtlan:rec_screen_size param:0];
            [self closeApp:@"ATLAN"];
        } else {
            [self closeApp:@"HOME"];
        }
    }
    // TYPE_HELP: HelpView shows the unit's help pages, which this device does not have.
}

// MainActivity.onBottomBarClick
- (void)bottomBarClick:(NSString*)type {
    if ([type isEqualToString:@"HOME"]) {
        [self setFucHide];
        [_host turboGPSShowHome];  // MainActivity$6/$7: zoom out to the unit's home screen
    } else if ([type isEqualToString:@"ATLAN"]) {
        if ([_host turboGPSAtlanRunning]) [_host turboGPSSendToAtlan:rec_screen_size param:0];
        [self setFucHide];
        [_host turboGPSShowAtlan];
    }
    // MENU is disabled by initComponent.
}

// MainActivity.closeApp: the animation towards Atlan or home, then finish() and appDestroy().
- (void)closeApp:(NSString*)type {
    [self destroy];
    [self appDestroy];
    [_host turboGPSFinished];
    if ([type isEqualToString:@"ATLAN"]) [_host turboGPSShowAtlan];
    else [_host turboGPSShowHome];
}

#pragma mark TopBarView (com.finedigital.commonui)

// TopBarView.getBackgroundResourceId(TYPE_FULL): full_img_bg (full_img_bg_blue only with the unit's FineMap).
- (std::uint32_t)topBarBackground { return [self rid:@"drawable/full_img_bg"]; }

// TopBarView.init + setAttributeData for the layout's TopBarView (title, type, atlan/mini/half attributes).
- (void)initTopBar {
    [_screen setBackgroundResource:[self rid:@"drawable/selector_btn_top_atlan"] ofView:_idBtnAtlan];
    [_screen setVisibility:8 ofView:_idTopPip];
    if ([_modelName caseInsensitiveCompare:@"MON5"] == NSOrderedSame) [_screen setVisibility:8 ofView:_idBtnHelp];
    if (NSString* title = [_screen attribute:@"title" ofView:_idTopBar]) [_screen setText:title ofView:_idTitle];
    // type 0 = TYPE_CLOSE: the exit button shows the close picture.
    if ([_screen integerAttribute:@"type" ofView:_idTopBar fallback:0] == 0)
        [_screen setImageResource:[self rid:@"drawable/selector_btn_top_close"] ofView:_idBtnExit];
    if ([_screen integerAttribute:@"atlan" ofView:_idTopBar fallback:0] == 0) [_screen setVisibility:8 ofView:_idBtnAtlan];
    if ([_screen integerAttribute:@"mini" ofView:_idTopBar fallback:0] == 0) [_screen setVisibility:8 ofView:_idBtnMini];
    if ([_screen integerAttribute:@"half" ofView:_idTopBar fallback:0] == 0) [_screen setVisibility:8 ofView:_idBtnHalf];
    if ([_screen integerAttribute:@"icon_full" ofView:_idTopBar fallback:0] != 0) {
        [_screen setVisibility:8 ofView:_idBtnHalf];
        [_screen setVisibility:0 ofView:_idBtnFull];
    }
    __weak TurboGPSViewController* weakSelf = self;
    [_screen setOnClick:^{ [weakSelf topBarClick:@"TYPE_ATLAN"]; } ofView:_idBtnAtlan];
    [_screen setOnClick:^{ [weakSelf topBarClick:@"TYPE_CLOSE"]; } ofView:_idBtnExit];
    [_screen setOnClick:^{ [weakSelf topBarClick:@"TYPE_HELP"]; } ofView:_idBtnHelp];
}

#pragma mark BottomBarView (com.finedigital.commonui)

// BottomBarView.init: the full-size bar (the PIP bar hidden), its buttons and the clock.
- (void)initBottomBar {
    [_screen setVisibility:8 ofView:_idBottomPip];
    __weak TurboGPSViewController* weakSelf = self;
    [_screen setOnClick:^{ [weakSelf bottomBarClick:@"HOME"]; } ofView:_idHome];
    [_screen setOnClick:^{ [weakSelf bottomBarClick:@"ATLAN"]; } ofView:_idMap];
    [_screen setOnClick:^{ [weakSelf bottomBarClick:@"MENU"]; } ofView:_idMenu];
    // Voice search, the unit's volume and its music player are services of the unit that this device does not
    // run; their buttons stay as drawn and do nothing.
    [self updateClock];
    _clockTimer = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*) { [weakSelf updateClock]; }];
}

- (void)setBottomButton:(std::uint32_t)viewId enabled:(BOOL)enabled {
    [_screen setEnabled:enabled ofView:viewId];
}

// The bar's TextClocks: the time in 12-hour form and the half of the day.
- (void)updateClock {
    NSDateFormatter* time = [NSDateFormatter new];
    time.dateFormat = @"h:mm";
    NSDateFormatter* half = [NSDateFormatter new];
    half.locale = [NSLocale localeWithLocaleIdentifier:@"ko_KR"];
    half.dateFormat = @"a";
    NSDate* now = [NSDate date];
    [_screen setText:[time stringFromDate:now] ofView:_idClock];
    [_screen setText:[half stringFromDate:now] ofView:_idAmPm];
}

#pragma mark MainFragment

// MainFragment.onCreateView
- (void)fragmentCreateView {
    [_screen setImageResource:[self topBarBackground] ofView:_idBg];
    [self initGPS];
    [self initNIP];
    [self setSafeInfo];
    // mHDOPLCODETimer.schedule(task, 100, 1000)
    __weak TurboGPSViewController* weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.1 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        TurboGPSViewController* strongSelf = weakSelf;
        if (!strongSelf || !strongSelf->_playFlag) return;
        [strongSelf getHDOPLCODE];
        strongSelf->_hdopTimer = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*) { [weakSelf getHDOPLCODE]; }];
    });
    // MainFragment$ObdTask reads the unit's OBD module; none reaches this device, so mUseObd stays false.
    _useObd = NO;
}

// MainFragment.initGPS
- (void)initGPS {
    _curSpeed = 0;
    // mImageViewNeedle.setScaleType(MATRIX): the picture at the view's origin, turned by the matrix.
    [_screen setImageRotation:0 ofView:_idNeedle];
    _locationManager = [CLLocationManager new];  // getSystemService("location")
    _locationManager.delegate = self;
    _locationManager.desiredAccuracy = kCLLocationAccuracyBestForNavigation;
    _locationManager.activityType = CLActivityTypeAutomotiveNavigation;
    // addGpsStatusListener: iOS reports no satellites, so the status is looked at once a second (gpsStatusChanged).
    [self showAutonomyStatusAni];
    // MainFragment$9 (onGlobalLayout): the needle at 0 km/h, then location updates.
    dispatch_async(dispatch_get_main_queue(), ^{ [self globalLayout]; });
}

- (void)globalLayout {
    if (_layoutDone) return;
    _layoutDone = YES;
    [_screen setImageRotation:logic::speed_to_angle(0) ofView:_idNeedle];
    if (_locationManager.authorizationStatus == kCLAuthorizationStatusNotDetermined) [_locationManager requestWhenInUseAuthorization];
    [_locationManager startUpdatingLocation];  // requestLocationUpdates("gps", 0, 0, this)
}

- (void)fragmentResume {
    if (_layoutDone) [_locationManager startUpdatingLocation];
    [_gpsStatusTimer invalidate];
    __weak TurboGPSViewController* weakSelf = self;
    _gpsStatusTimer = [NSTimer scheduledTimerWithTimeInterval:1 repeats:YES block:^(NSTimer*) { [weakSelf gpsStatusChanged]; }];
}

- (void)fragmentPause {
    [_locationManager stopUpdatingLocation];
    [_gpsStatusTimer invalidate];
    _gpsStatusTimer = nil;
}

// MainFragment.onDestroyView
- (void)fragmentDestroyView {
    [_locationManager stopUpdatingLocation];  // removeUpdates(this)
    [_hdopTimer invalidate];
    _hdopTimer = nil;
    [_clockTimer invalidate];
    _clockTimer = nil;
    [_gpsStatusTimer invalidate];
    _gpsStatusTimer = nil;
}

// MainFragment.initNIP: the views are looked up by id when used.
- (void)initNIP {}

// MainFragment.setSafeInfo: the safety-data gauges from the shared values "sdimemory" and "sdifile" that the unit's
// update service writes; nothing writes them here, so both read 0 (FineSharedMemory.getInt(..., 0)).
- (void)setSafeInfo {
    const int memory = logic::safe_info_memory_index(0), file = logic::safe_info_file_index(0);
    [_screen setImageResource:[self rid:[NSString stringWithFormat:@"drawable/img_safe_info_%02d", std::min(memory, 25)]] ofView:_idSafeMemory];
    [_screen setImageResource:[self rid:[NSString stringWithFormat:@"drawable/img_data_save_%02d", std::min(file, 25)]] ofView:_idSafeFile];
}

// MainFragment.showAutonomyStatusAni
- (void)showAutonomyStatusAni {
    const int level = logic::level_value();
    [_screen setBackgroundResource:[self rid:[NSString stringWithFormat:@"drawable/turbo_ani_auto_lvl%d", level]] ofView:_idAni];
    [_screen startAnimationOfView:_idAni];
}

// MainFragment.changeGpsAniType
- (void)changeGpsAniType:(int)type {
    if (_curAniType == type) return;
    if (type == 5) {
        [_screen setVisibility:8 ofView:_idGpsAni];
        [_screen setVisibility:0 ofView:_idSpeed];
        [_screen setVisibility:0 ofView:_idSpeedBg];
        [_screen setVisibility:0 ofView:_idNeedle];
        [_screen setImageResource:[self rid:@"drawable/img_gps_on"] ofView:_idGpsState];
    } else if (type == 1 || type == 2) {
        [_screen setVisibility:0 ofView:_idGpsAni];
        [_screen setVisibility:8 ofView:_idSpeed];
        [_screen setVisibility:8 ofView:_idSpeedBg];
        [_screen setVisibility:8 ofView:_idNeedle];
        [_screen setBackgroundResource:[self rid:@"drawable/turbo_ani_gps_auto"] ofView:_idGpsAni];
    } else if (type == 0) {
        if (_curAniType != 5) {
            [_screen setVisibility:0 ofView:_idGpsAni];
            [_screen setVisibility:8 ofView:_idSpeed];
            [_screen setVisibility:8 ofView:_idSpeedBg];
            [_screen setVisibility:8 ofView:_idNeedle];
            [_screen setBackgroundResource:[self rid:@"drawable/turbo_ani_gps_not_received"] ofView:_idGpsAni];
        } else {
            [_screen setImageResource:[self rid:@"drawable/img_gps_off"] ofView:_idGpsState];
        }
    }
    _curAniType = type;
    if (type != 5) [_screen startAnimationOfView:_idGpsAni];  // MainFragment$6
}

// MainFragment$4.onGpsStatusChanged(GPS_EVENT_SATELLITE_STATUS): more than two satellites used in the fix shows the
// speed; else the shared "finegpxstate" (0 here). The satellites in use are taken as the location service's own
// accuracy implies them, as the navigation's GPS sentences do (shell/input.hpp sky_for).
- (void)gpsStatusChanged {
    int used = 0;
    if (CLLocation* fix = _lastFix; fix && -fix.timestamp.timeIntervalSinceNow < 3) {
        atlan::shell::LocationFix f{};
        f.accuracy_m = fix.horizontalAccuracy;
        used = atlan::shell::sky_for(f).used();
    }
    const int state = logic::gps_state(used, 0);
    [self changeGpsAniType:state];
    _gpsFixed = state == 5;
}

// MainFragment.onLocationChanged
- (void)locationManager:(CLLocationManager*)manager didUpdateLocations:(NSArray<CLLocation*>*)locations {
    (void)manager;
    CLLocation* fix = locations.lastObject;
    if (!fix) return;
    _lastFix = fix;
    if (_useObd) return;
    if (fix.speed < 0) return;  // hasSpeed()
    [self setTurbogpsSpeed:static_cast<int>(logic::transform_speed(fix.speed, _isMetrics))];
}

- (void)locationManagerDidChangeAuthorization:(CLLocationManager*)manager {
    const CLAuthorizationStatus status = manager.authorizationStatus;
    if (_layoutDone && (status == kCLAuthorizationStatusAuthorizedWhenInUse || status == kCLAuthorizationStatusAuthorizedAlways))
        [manager startUpdatingLocation];
}

// MainFragment.setTurbogpsSpeed and its handler (MainFragment$5): the needle and the number.
- (void)setTurbogpsSpeed:(int)speed {
    _curSpeed = speed;
    [_screen setImageRotation:logic::speed_to_angle(_curSpeed) ofView:_idNeedle];
    [_screen setText:[NSString stringWithFormat:@"%d", _curSpeed] ofView:_idSpeed];
}

// MainFragment.getHDOPLCODE: the shared "gpscurlocationinfo" line comes from the unit's DMB/GPS service; here its
// HDOP is the one the navigation's GPS sentences carry for the current accuracy, and no location code is known.
- (void)getHDOPLCODE {
    CLLocation* fix = _lastFix;
    if (!fix) return;
    atlan::shell::LocationFix f{};
    f.accuracy_m = fix.horizontalAccuracy;
    const auto sky = atlan::shell::sky_for(f);
    const std::string text = logic::hdop_lcode_text(static_cast<float>(sky.hdop), 0);
    if (!text.empty()) [_screen setText:[NSString stringWithUTF8String:text.c_str()] ofView:_idHdop];
}

#pragma mark Atlan messages (MainFragment$2 and its handler MainFragment$2$1)

- (void)atlanMessage:(std::uint32_t)message param:(std::int32_t)param data:(NSData*)data {
    if (message == snd_tbt_info) {
        _tbtParam = param;
        _tbtData = data;
        if (data.length > 0) [self showTbt];
        else {
            [_screen setVisibility:8 ofView:_idTbtFrame];
            [_screen setVisibility:8 ofView:_idTbtText];
        }
    }
    if (message == snd_safe_info) {
        _safeParam = param;
        _safeData = data;
        if (data.length > 0) [self showSafe];
        else {
            [_screen setVisibility:8 ofView:_idSafeImage];
            [_screen setVisibility:8 ofView:_idSafeText];
        }
    }
    // SND_DISPLAY_COMP: the handler's message 2 has no case.
    (void)snd_display_comp;
}

- (UIImage*)atlanPicture:(NSData*)data {
    NSString* path = [_host turboGPSHostPathForGuestPath:text_of(data)];
    if (!path || ![NSFileManager.defaultManager fileExistsAtPath:path]) return nil;
    return [UIImage imageWithContentsOfFile:path];  // BitmapFactory.decodeFile
}

- (void)showTbt {
    if (UIImage* picture = [self atlanPicture:_tbtData]) {
        [_screen setVisibility:0 ofView:_idTbtFrame];
        [_screen setVisibility:0 ofView:_idTbtText];
        [_screen setImage:picture ofView:_idTbtImage];
    } else {
        [_screen setVisibility:8 ofView:_idTbtFrame];
        [_screen setVisibility:8 ofView:_idTbtText];
    }
    [_screen setText:[NSString stringWithUTF8String:logic::distance_text(_tbtParam, false).c_str()] ofView:_idTbtText];
}

- (void)showSafe {
    if (UIImage* picture = [self atlanPicture:_safeData]) {
        [_screen setVisibility:0 ofView:_idSafeImage];
        [_screen setImage:picture ofView:_idSafeImage];
        [_screen setVisibility:0 ofView:_idSafeText];
    } else {
        [_screen setVisibility:8 ofView:_idSafeText];
        [_screen setVisibility:8 ofView:_idSafeImage];
    }
    const std::string text = logic::distance_text(_safeParam, true);
    if (text.empty()) [_screen setVisibility:8 ofView:_idSafeText];
    else [_screen setText:[NSString stringWithUTF8String:text.c_str()] ofView:_idSafeText];
}

- (void)dealloc {
    [_hdopTimer invalidate];
    [_clockTimer invalidate];
    [_gpsStatusTimer invalidate];
}
@end
