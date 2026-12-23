/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLCallCamera.h"
#import "TGLClient.h"
#import "TGLSplitViewController.h"
#import "TGLVideoPlayer.h"
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>
#include <mach/mach_time.h>
#include "tgl_video.h"

/* The preview layer follows its view. */
@interface TGLPreviewView : UIView
@property (nonatomic, strong) AVCaptureVideoPreviewLayer *layerPreview;
@end
@implementation TGLPreviewView
- (void)layoutSubviews
{
    [super layoutSubviews];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.layerPreview.frame = self.bounds;
    [CATransaction commit];
    {
        AVCaptureConnection *c = self.layerPreview.connection;
        if (c.supportsVideoOrientation)
            c.videoOrientation = TGLIsPad() ? (AVCaptureVideoOrientation)[UIApplication sharedApplication].statusBarOrientation
                                            : AVCaptureVideoOrientationPortrait;
    }
}
@end

@interface TGLCallCamera () <AVCaptureVideoDataOutputSampleBufferDelegate>
@end

@implementation TGLCallCamera {
    AVCaptureSession *_session;
    AVCaptureDeviceInput *_input;
    TGLPreviewView *_preview;
    dispatch_queue_t _queue, _control;
    BOOL _front, _wantBack, _orienting;
    volatile int _rotation;
    volatile BOOL _frontNow;
}

+ (TGLCallCamera *)shared
{
    static TGLCallCamera *c;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ c = [[TGLCallCamera alloc] init]; });
    return c;
}

+ (NSInteger)cameraCount { return (NSInteger)[[AVCaptureDevice devicesWithMediaType:AVMediaTypeVideo] count]; }

- (id)init
{
    self = [super init];
    if (self) {
        _queue = dispatch_queue_create("org.legacygram.camera", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(_queue, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0));    /* a few ms a picture; the voice has a thread of higher priority */
        _control = dispatch_queue_create("org.legacygram.camera.control", DISPATCH_QUEUE_SERIAL);      /* startRunning blocks */
        _rotation = 90;
    }
    return self;
}

- (BOOL)running { return _session != nil; }
- (UIView *)preview { return _preview; }
- (int)rotation { return _rotation; }

- (AVCaptureDevice *)device
{
    AVCaptureDevicePosition want = _wantBack ? AVCaptureDevicePositionBack : AVCaptureDevicePositionFront;
    for (AVCaptureDevice *d in [AVCaptureDevice devicesWithMediaType:AVMediaTypeVideo])
        if (d.position == want) return d;
    return [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];      /* one camera: the rear one */
}

- (BOOL)addInput
{
    AVCaptureDevice *d = [self device];
    AVCaptureDeviceInput *in = d ? [AVCaptureDeviceInput deviceInputWithDevice:d error:NULL] : nil;
    if (!in || ![_session canAddInput:in]) return NO;
    [_session addInput:in];
    _input = in;
    _frontNow = d.position == AVCaptureDevicePositionFront;
    return YES;
}

- (void)setRate
{
    for (AVCaptureOutput *o in _session.outputs) {
        AVCaptureConnection *c = [o connectionWithMediaType:AVMediaTypeVideo];
        int fps = TGLVideoDevice() == TGL_VDEV_3GS ? 12 : 20;                       /* the engine drops what it does not want */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        if (c.supportsVideoMinFrameDuration) c.videoMinFrameDuration = CMTimeMake(1, fps);    /* iOS 6 has no device-side setting */
#pragma clang diagnostic pop
    }
}

- (void)start
{
    AVCaptureVideoDataOutput *out;
    NSString *preset;
    if (_session) return;
    _session = [[AVCaptureSession alloc] init];
    preset = TGLVideoDevice() == TGL_VDEV_A5 ? AVCaptureSessionPreset640x480 : AVCaptureSessionPresetMedium;
    if (![self addInput]) { _session = nil; return; }
    if ([_session canSetSessionPreset:preset]) _session.sessionPreset = preset;
    out = [[AVCaptureVideoDataOutput alloc] init];
    out.videoSettings = [NSDictionary dictionaryWithObject:[NSNumber numberWithUnsignedInt:kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange]
                                                    forKey:(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey];
    out.alwaysDiscardsLateVideoFrames = YES;
    [out setSampleBufferDelegate:self queue:_queue];
    if (![_session canAddOutput:out]) { _session = nil; _input = nil; return; }
    [_session addOutput:out];
    [self setRate];
    _preview = [[TGLPreviewView alloc] initWithFrame:CGRectZero];
    _preview.clipsToBounds = YES;
    _preview.backgroundColor = [UIColor blackColor];
    _preview.layerPreview = [AVCaptureVideoPreviewLayer layerWithSession:_session];
    _preview.layerPreview.videoGravity = AVLayerVideoGravityResizeAspectFill;
    [_preview.layer addSublayer:_preview.layerPreview];
    if (!_orienting) {
        _orienting = YES;
        [[UIDevice currentDevice] beginGeneratingDeviceOrientationNotifications];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(orientationChanged)
                                                     name:UIDeviceOrientationDidChangeNotification object:nil];
    }
    [self orientationChanged];
    {
        AVCaptureSession *s = _session;
        dispatch_async(_control, ^{ [s startRunning]; });
    }
}

- (void)stop
{
    AVCaptureSession *s = _session;
    if (!s) return;
    for (AVCaptureVideoDataOutput *o in s.outputs) [o setSampleBufferDelegate:nil queue:NULL];
    _session = nil;
    _input = nil;
    [_preview removeFromSuperview];
    _preview = nil;
    if (_orienting) {
        _orienting = NO;
        [[NSNotificationCenter defaultCenter] removeObserver:self name:UIDeviceOrientationDidChangeNotification object:nil];
        [[UIDevice currentDevice] endGeneratingDeviceOrientationNotifications];
    }
    dispatch_async(_control, ^{ [s stopRunning]; });
}

- (void)switchCamera
{
    if (!_session || [TGLCallCamera cameraCount] < 2) return;
    _wantBack = !_wantBack;
    [_session beginConfiguration];
    if (_input) [_session removeInput:_input];
    _input = nil;
    if (![self addInput]) { _wantBack = !_wantBack; (void)[self addInput]; }
    [self setRate];
    [_session commitConfiguration];
    [self orientationChanged];
    [_preview setNeedsLayout];
}

/* The sensors are mounted in landscape. ASSUMPTION (the usual iOS table, to be confirmed with a real call): portrait needs 90
 * degrees; with the home button on the right the rear camera is upright and the front one upside down. */
- (void)orientationChanged
{
    UIDeviceOrientation o = [UIDevice currentDevice].orientation;
    int r;
    switch (o) {
    case UIDeviceOrientationPortrait:           r = 90; break;
    case UIDeviceOrientationPortraitUpsideDown: r = 270; break;
    case UIDeviceOrientationLandscapeLeft:      r = _frontNow ? 180 : 0; break;
    case UIDeviceOrientationLandscapeRight:     r = _frontNow ? 0 : 180; break;
    default: return;                                                      /* flat on a table: keep what we had */
    }
    if (r == _rotation) return;
    _rotation = r;
    if (self.rotationChanged) self.rotationChanged(r);
}

- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection *)connection
{
    CVImageBufferRef px = CMSampleBufferGetImageBuffer(sample);
    static mach_timebase_info_data_t tb;
    int64_t now;
    int rotation = _rotation;
    if (!px || CVPixelBufferLockBaseAddress(px, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return;
    if (!tb.denom) mach_timebase_info(&tb);
    now = (int64_t)mach_absolute_time();
    now = (now / tb.denom * tb.numer + now % tb.denom * tb.numer / tb.denom) / 1000000;
    if (CVPixelBufferGetPlaneCount(px) == 2) {
        const uint8_t *y = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(px, 0), *uv = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(px, 1);
        int w = (int)CVPixelBufferGetWidth(px), h = (int)CVPixelBufferGetHeight(px);
        int sy = (int)CVPixelBufferGetBytesPerRowOfPlane(px, 0), suv = (int)CVPixelBufferGetBytesPerRowOfPlane(px, 1);
        [[TGLClient sharedClient] withCallVideo:^(void *v) { tgl_video_capture_picture((tgl_video *)v, px, y, sy, uv, suv, w, h, rotation, now); }];
    }
    CVPixelBufferUnlockBaseAddress(px, kCVPixelBufferLock_ReadOnly);
}

@end
