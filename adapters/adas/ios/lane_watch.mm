// SPDX-License-Identifier: GPL-2.0-or-later
#import "lane_watch.h"
#import <AVFoundation/AVFoundation.h>
#import <Accelerate/Accelerate.h>
#include "adapters/adas/lane_departure.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace {
constexpr double start_kmh = 40, stop_kmh = 30, alarm_kmh = 60;  // the app calibrates at 40 and warns from 60
constexpr double slow_seconds = 10;     // below stop_kmh this long before the camera is switched off
constexpr double alarm_gap_seconds = 2;
constexpr double report_seconds = 30;
constexpr double warning_seconds = 3;  // the panel shows a departure this long, as the ADAS app did
// REC_LDWSINFO params the ADAS app sent the navigation (its lane panel, ObETC::ManageLDWS).
constexpr std::uint32_t panel_hidden = 0, panel_tracking = 0x30000, panel_waiting = 0x40000;
constexpr std::uint32_t panel_left = 0x10005, panel_right = 0x20005;

// A short tone as a WAV file in memory: two 120 ms beeps at `hz`.
NSData* tone(double hz) {
    constexpr int rate = 22050;
    std::vector<std::int16_t> samples;
    for (int beep = 0; beep < 2; ++beep) {
        for (int i = 0; i < rate * 12 / 100; ++i) {
            const double t = static_cast<double>(i) / rate, edge = std::min(1.0, std::min(t, 0.12 - t) / 0.01);
            samples.push_back(static_cast<std::int16_t>(12000 * edge * std::sin(2 * M_PI * hz * t)));
        }
        samples.insert(samples.end(), rate * 8 / 100, 0);
    }
    const std::uint32_t data = static_cast<std::uint32_t>(samples.size() * 2);
    NSMutableData* wav = [NSMutableData dataWithCapacity:44 + data];
    const auto put32 = [&](std::uint32_t v) { [wav appendBytes:&v length:4]; };
    const auto put16 = [&](std::uint16_t v) { [wav appendBytes:&v length:2]; };
    [wav appendBytes:"RIFF" length:4]; put32(36 + data); [wav appendBytes:"WAVEfmt " length:8];
    put32(16); put16(1); put16(1); put32(rate); put32(rate * 2); put16(2); put16(16);
    [wav appendBytes:"data" length:4]; put32(data);
    [wav appendBytes:samples.data() length:data];
    return wav;
}
int pressure_rank(NSInteger thermal) {
    switch (thermal) {
    case NSProcessInfoThermalStateFair: return 1;
    case NSProcessInfoThermalStateSerious: return 2;
    case NSProcessInfoThermalStateCritical: return 3;
    default: return 0;
    }
}
int pressure_rank(AVCaptureSystemPressureLevel level) {
    if ([level isEqualToString:AVCaptureSystemPressureLevelFair]) return 1;
    if ([level isEqualToString:AVCaptureSystemPressureLevelSerious]) return 2;
    if ([level isEqualToString:AVCaptureSystemPressureLevelCritical] || [level isEqualToString:AVCaptureSystemPressureLevelShutdown]) return 3;
    return 0;
}
}

@interface LaneWatch () <AVCaptureVideoDataOutputSampleBufferDelegate>
@end

@implementation LaneWatch {
    NSString* _package;
    void (^_log)(NSString*);
    dispatch_queue_t _queue;  // camera configuration, frames and the lane library: all here
    std::unique_ptr<atlan::adas::LaneDeparture> _lanes;
    std::vector<std::uint8_t> _frame;
    AVCaptureSession* _session;
    AVCaptureDevice* _device;
    AVCaptureConnection* _connection;
    AVAudioPlayer* _left;
    AVAudioPlayer* _right;
    std::atomic<double> _speed;
    BOOL _wanted;      // started and not stopped
    BOOL _failed;      // the library could not be used; nothing more is tried
    BOOL _capturing;
    int _fps;
    CFAbsoluteTime _slowSince, _lastAlarm, _reportSince;
    std::uint64_t _frames, _instructions, _skipped;
    double _hostSeconds;
    int _alarms;
    std::uint32_t _panel;
    CFAbsoluteTime _warningUntil;
}

+ (uint32_t)panelMessage { return 0x430; }

// On _queue.
- (void)showPanel:(std::uint32_t)param {
    if (param == _panel) return;
    _panel = param;
    if (_panelHandler) _panelHandler(param);
}

- (instancetype)initWithPackage:(NSString*)package log:(void (^)(NSString*))log {
    if (!(self = [super init])) return nil;
    _package = [package copy];
    _log = [log copy];
    _queue = dispatch_queue_create("lane-watch", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_UTILITY, 0));
    _speed.store(-1);
    _orientation = UIInterfaceOrientationLandscapeRight;
    _left = [[AVAudioPlayer alloc] initWithData:tone(880) error:nil];
    _right = [[AVAudioPlayer alloc] initWithData:tone(1175) error:nil];
    _left.pan = -1;
    _right.pan = 1;
    [_left prepareToPlay];
    [_right prepareToPlay];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(pressureChanged)
        name:NSProcessInfoThermalStateDidChangeNotification object:nil];
    return self;
}

- (void)dealloc {
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [_device removeObserver:self forKeyPath:@"systemPressureState"];
}

- (void)start {
    dispatch_async(_queue, ^{
        self->_wanted = YES;
        [self updateCapture];
    });
}

- (void)stop {
    dispatch_async(_queue, ^{
        self->_wanted = NO;
        [self updateCapture];
    });
}

- (void)updateSpeed:(double)kmh {
    _speed.store(kmh);
    dispatch_async(_queue, ^{ [self updateCapture]; });
}

- (void)setOrientation:(UIInterfaceOrientation)orientation {
    _orientation = orientation;
    dispatch_async(_queue, ^{ [self applyOrientation]; });
}

// On _queue. The camera runs while wanted and fast enough; below stop_kmh for slow_seconds it goes off.
- (void)updateCapture {
    const double speed = _speed.load();
    const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    bool run = _capturing;
    if (!_wanted || _failed || speed < 0) run = false;
    else if (speed >= start_kmh) { run = true; _slowSince = 0; }
    else if (speed < stop_kmh && _capturing) {
        if (_slowSince == 0) _slowSince = now;
        if (now - _slowSince >= slow_seconds) run = false;
    }
    if (!_wanted || _failed) [self showPanel:panel_hidden];
    else if (!run) [self showPanel:panel_waiting];
    if (run == _capturing) return;
    if (run && ![self prepare]) return;
    _capturing = run;
    if (run) {
        [self applyPressure];
        [_session startRunning];
        _reportSince = now;
        _log(@"lane watch: camera on");
    } else {
        [_session stopRunning];
        _log(@"lane watch: camera off");
    }
}

// On _queue: the library and the camera, once.
- (BOOL)prepare {
    if (_session) return YES;
    if (!_lanes) {
        NSData* data = [NSData dataWithContentsOfFile:_package options:NSDataReadingMappedIfSafe error:nil];
        try {
            if (!data) throw std::runtime_error("ADAS package unreadable");
            const auto* bytes = static_cast<const std::byte*>(data.bytes);
            _lanes = std::make_unique<atlan::adas::LaneDeparture>(std::span<const std::byte>(bytes, data.length));
            _frame.assign(atlan::adas::lane_frame_width * atlan::adas::lane_frame_height, 0);
        } catch (const std::exception& error) {
            _failed = YES;
            _log([NSString stringWithFormat:@"lane watch: %s", error.what()]);
            return NO;
        }
    }
    if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo] == AVAuthorizationStatusNotDetermined) {
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL granted) {
            (void)granted;
            dispatch_async(self->_queue, ^{ [self updateCapture]; });
        }];
        return NO;
    }
    if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo] != AVAuthorizationStatusAuthorized) {
        _failed = YES;
        _log(@"lane watch: no camera permission");
        return NO;
    }
    AVCaptureDevice* device = [AVCaptureDevice defaultDeviceWithDeviceType:AVCaptureDeviceTypeBuiltInWideAngleCamera
                                                                 mediaType:AVMediaTypeVideo position:AVCaptureDevicePositionBack];
    AVCaptureDeviceInput* input = device ? [AVCaptureDeviceInput deviceInputWithDevice:device error:nil] : nil;
    AVCaptureSession* session = [AVCaptureSession new];
    // 4:3 like the unit's 704 x 480 camera, and small: the library takes luma only.
    if ([session canSetSessionPreset:AVCaptureSessionPreset640x480]) session.sessionPreset = AVCaptureSessionPreset640x480;
    AVCaptureVideoDataOutput* output = [AVCaptureVideoDataOutput new];
    output.videoSettings = @{(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)};
    output.alwaysDiscardsLateVideoFrames = YES;
    [output setSampleBufferDelegate:self queue:_queue];
    if (!input || ![session canAddInput:input] || ![session canAddOutput:output]) {
        _failed = YES;
        _log(@"lane watch: no back camera");
        return NO;
    }
    [session addInput:input];
    [session addOutput:output];
    _session = session;
    _device = device;
    _connection = [output connectionWithMediaType:AVMediaTypeVideo];
    [_device addObserver:self forKeyPath:@"systemPressureState" options:0 context:nil];
    [self applyOrientation];
    return YES;
}

- (void)applyOrientation {
    if (!_connection.isVideoOrientationSupported) return;
    _connection.videoOrientation = _orientation == UIInterfaceOrientationLandscapeLeft ? AVCaptureVideoOrientationLandscapeLeft
                                                                                      : AVCaptureVideoOrientationLandscapeRight;
}

- (void)observeValueForKeyPath:(NSString*)keyPath ofObject:(id)object change:(NSDictionary*)change context:(void*)context {
    (void)keyPath; (void)object; (void)change; (void)context;
    [self pressureChanged];
}

- (void)pressureChanged {
    dispatch_async(_queue, ^{ [self applyPressure]; });
}

// On _queue. Frames per second by the warmer of the device and the camera: 15, 10, 5, then none.
- (void)applyPressure {
    if (!_device) return;
    const int rank = std::max(pressure_rank(NSProcessInfo.processInfo.thermalState), pressure_rank(_device.systemPressureState.level));
    const int fps = rank >= 3 ? 0 : rank == 2 ? 5 : rank == 1 ? 10 : 15;
    if (fps == _fps) return;
    _fps = fps;
    _log([NSString stringWithFormat:@"lane watch: %d frames per second", fps]);
    if (fps == 0) return;  // frames that still come are dropped in captureOutput
    if ([_device lockForConfiguration:nil]) {
        _device.activeVideoMinFrameDuration = CMTimeMake(1, fps);
        _device.activeVideoMaxFrameDuration = CMTimeMake(1, fps);
        [_device unlockForConfiguration];
    }
}

- (void)captureOutput:(AVCaptureOutput*)output didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
       fromConnection:(AVCaptureConnection*)connection {
    (void)output; (void)connection;
    if (!_lanes || _fps == 0) return;
    CVPixelBufferRef pixels = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!pixels || CVPixelBufferLockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return;
    vImage_Buffer source{CVPixelBufferGetBaseAddressOfPlane(pixels, 0), CVPixelBufferGetHeightOfPlane(pixels, 0),
                         CVPixelBufferGetWidthOfPlane(pixels, 0), CVPixelBufferGetBytesPerRowOfPlane(pixels, 0)};
    vImage_Buffer target{_frame.data(), static_cast<vImagePixelCount>(atlan::adas::lane_frame_height),
                         static_cast<vImagePixelCount>(atlan::adas::lane_frame_width), static_cast<size_t>(atlan::adas::lane_frame_width)};
    const vImage_Error scaled = vImageScale_Planar8(&source, &target, nullptr, kvImageNoFlags);
    CVPixelBufferUnlockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly);
    if (scaled != kvImageNoError) { ++_skipped; return; }
    const CFAbsoluteTime before = CFAbsoluteTimeGetCurrent();
    atlan::adas::LaneResult result;
    try {
        result = _lanes->process(_frame);
    } catch (const std::exception& error) {
        _failed = YES;
        _log([NSString stringWithFormat:@"lane watch: %s", error.what()]);
        dispatch_async(_queue, ^{ [self updateCapture]; });
        return;
    }
    const CFAbsoluteTime after = CFAbsoluteTimeGetCurrent();
    ++_frames;
    _instructions += result.guest_instructions;
    _hostSeconds += after - before;
    const auto alarm = atlan::adas::lane_alarm(result);
    if (after >= _warningUntil) [self showPanel:result.status == 1 ? panel_tracking : panel_waiting];
    if (alarm != atlan::adas::LaneAlarm::none && _speed.load() >= alarm_kmh && after - _lastAlarm >= alarm_gap_seconds) {
        _lastAlarm = after;
        _warningUntil = after + warning_seconds;
        [self showPanel:alarm == atlan::adas::LaneAlarm::left ? panel_left : panel_right];
        ++_alarms;
        AVAudioPlayer* player = alarm == atlan::adas::LaneAlarm::left ? _left : _right;
        dispatch_async(dispatch_get_main_queue(), ^{ player.currentTime = 0; [player play]; });
        _log(alarm == atlan::adas::LaneAlarm::left ? @"lane watch: left departure" : @"lane watch: right departure");
    }
    if (after - _reportSince >= report_seconds && _frames > 0) {
        _log([NSString stringWithFormat:@"lane watch: %llu frames, %.1f M instructions and %.1f ms each, status %d, calibrated %d,%d, alarms %d",
                                        _frames, _instructions / 1e6 / _frames, 1000 * _hostSeconds / _frames, result.status,
                                        result.calibrated_x, result.calibrated_y, _alarms]);
        _reportSince = after;
        _frames = _instructions = 0;
        _hostSeconds = 0;
    }
}
@end
