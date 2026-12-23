/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLRoundRecorder.h"
#import "TGLSendFiles.h"
#import "TGLAudio.h"
#import "TGLSplitViewController.h"
#import "TGLVideoPlayer.h"
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/message.h>
#include "tgl_chats.h"

/* The preview layer fills its round view. */
@interface TGLRoundPreview : UIView
@property (nonatomic, strong) AVCaptureVideoPreviewLayer *video;
@end
@implementation TGLRoundPreview
@synthesize video;
- (void)layoutSubviews
{
    [super layoutSubviews];
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    self.video.frame = self.bounds;
    self.layer.cornerRadius = self.video.cornerRadius = self.bounds.size.width / 2;
    if (self.video.connection.supportsVideoOrientation)
        self.video.connection.videoOrientation = TGLIsPad() ? (AVCaptureVideoOrientation)[UIApplication sharedApplication].statusBarOrientation
                                                            : AVCaptureVideoOrientationPortrait;
    [CATransaction commit];
}
@end

typedef NS_ENUM(NSInteger, TGLRoundState) { TGLRoundIdle, TGLRoundAsking, TGLRoundRunning, TGLRoundStopping };

/* One recording. The writer is touched on the sample queue only. */
@interface TGLRoundTake : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate, AVCaptureAudioDataOutputSampleBufferDelegate> {
@public
    AVCaptureSession *session;
    AVCaptureDeviceInput *camera;
    AVCaptureVideoDataOutput *videoOut;
    AVCaptureAudioDataOutput *audioOut;
    AVAssetWriter *writer;
    AVAssetWriterInput *videoIn, *audioIn;
    dispatch_queue_t samples;
    NSString *path, *prevCategory;
    CMTime first;
    volatile NSInteger ms;
    volatile BOOL closed, failed;
    BOOL turn;                  /* the connection cannot turn the buffers: the file says how to */
    BOOL began;
    void (^started)(void);
}
@end

@implementation TGLRoundTake

/* The largest square the encoder takes, never larger than the camera picture. */
- (BOOL)openWriterForShortSide:(size_t)shortSide
{
    static const int small[] = { 320, 240 }, large[] = { 400, 384, 320, 240 };
    BOOL old = TGLVideoDevice() == TGL_VDEV_3GS;
    const int *sides = old ? small : large;
    int n = old ? 2 : 4, i;
    AudioChannelLayout layout;
    NSDictionary *video = nil, *audio;
    writer = [[AVAssetWriter alloc] initWithURL:[NSURL fileURLWithPath:path] fileType:AVFileTypeMPEG4 error:NULL];
    if (!writer) return NO;
    writer.shouldOptimizeForNetworkUse = YES;
    for (i = 0; i < n; i++) {
        NSDictionary *c, *d;
        if ((size_t)sides[i] > shortSide && i + 1 < n) continue;
        c = [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInt:old ? 600000 : 900000], AVVideoAverageBitRateKey,
             AVVideoProfileLevelH264Baseline30, AVVideoProfileLevelKey, [NSNumber numberWithInt:30], AVVideoMaxKeyFrameIntervalKey, nil];
        d = [NSDictionary dictionaryWithObjectsAndKeys:AVVideoCodecH264, AVVideoCodecKey, [NSNumber numberWithInt:sides[i]], AVVideoWidthKey,
             [NSNumber numberWithInt:sides[i]], AVVideoHeightKey, AVVideoScalingModeResizeAspectFill, AVVideoScalingModeKey,
             c, AVVideoCompressionPropertiesKey, nil];
        if ([writer canApplyOutputSettings:d forMediaType:AVMediaTypeVideo]) { video = d; break; }
    }
    if (!video) return NO;
    videoIn = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:video];
    videoIn.expectsMediaDataInRealTime = YES;
    if (turn) videoIn.transform = CGAffineTransformMakeRotation((CGFloat)M_PI_2);
    if (![writer canAddInput:videoIn]) return NO;
    [writer addInput:videoIn];
    memset(&layout, 0, sizeof layout);
    layout.mChannelLayoutTag = kAudioChannelLayoutTag_Mono;
    audio = [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInt:kAudioFormatMPEG4AAC], AVFormatIDKey,
             [NSNumber numberWithInt:1], AVNumberOfChannelsKey, [NSNumber numberWithFloat:44100], AVSampleRateKey,
             [NSNumber numberWithInt:48000], AVEncoderBitRateKey, [NSData dataWithBytes:&layout length:sizeof layout], AVChannelLayoutKey, nil];
    if (audioOut && [writer canApplyOutputSettings:audio forMediaType:AVMediaTypeAudio]) {
        audioIn = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:audio];
        audioIn.expectsMediaDataInRealTime = YES;
        if ([writer canAddInput:audioIn]) [writer addInput:audioIn];
        else audioIn = nil;
    }
    return [writer startWriting];
}

- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection *)connection
{
    CMTime at;
    double t;
    if (closed || failed || !CMSampleBufferDataIsReady(sample)) return;
    at = CMSampleBufferGetPresentationTimeStamp(sample);
    if (output == videoOut) {
        if (!writer) {
            CVImageBufferRef px = CMSampleBufferGetImageBuffer(sample);
            if (!px || ![self openWriterForShortSide:MIN(CVPixelBufferGetWidth(px), CVPixelBufferGetHeight(px))]) {
                failed = YES;
                return;
            }
            [TGLSendFiles protect:path];
            first = at;
            [writer startSessionAtSourceTime:at];
            began = YES;
            if (started) dispatch_async(dispatch_get_main_queue(), started);
        }
        t = CMTimeGetSeconds(CMTimeSubtract(at, first));
        if (t * 1000 >= TGL_ROUND_MAX_MS) { ms = TGL_ROUND_MAX_MS; return; }
        if (videoIn.readyForMoreMediaData && [videoIn appendSampleBuffer:sample]) ms = (NSInteger)(t * 1000);
    } else if (began && ms < TGL_ROUND_MAX_MS && audioIn.readyForMoreMediaData && CMTimeCompare(at, first) >= 0) {
        (void)[audioIn appendSampleBuffer:sample];
    }
    if (writer.status == AVAssetWriterStatusFailed) failed = YES;
}

@end

@implementation TGLRoundRecorder {
    TGLRoundState _state;
    TGLRoundTake *_take;
    TGLRoundPreview *_preview;
    dispatch_queue_t _control;
    BOOL _back;
}
@synthesize delegate = _delegate, preview = _preview;

+ (TGLRoundRecorder *)sharedRecorder
{
    static TGLRoundRecorder *r;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ r = [[TGLRoundRecorder alloc] init]; });
    return r;
}

/* Before iOS 7 a capture session with a microphone runs an audio session of its own, which interrupts the application's
 * (AVCaptureSession.h, usesApplicationAudioSession). There ours must be off, and its interruption means nothing. */
static BOOL captureHasOwnAudio(void)
{
    return ![AVCaptureSession instancesRespondToSelector:NSSelectorFromString(@"setUsesApplicationAudioSession:")];
}

+ (NSInteger)cameraCount { return (NSInteger)[[AVCaptureDevice devicesWithMediaType:AVMediaTypeVideo] count]; }

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _control = dispatch_queue_create("org.legacygram.round.control", DISPATCH_QUEUE_SERIAL);      /* startRunning blocks */
        [nc addObserver:self selector:@selector(interrupted:) name:UIApplicationWillResignActiveNotification object:nil];
        [nc addObserver:self selector:@selector(interrupted:) name:UIApplicationDidEnterBackgroundNotification object:nil];
        [nc addObserver:self selector:@selector(interrupted:) name:AVAudioSessionInterruptionNotification object:nil];
        [nc addObserver:self selector:@selector(interrupted:) name:AVAudioSessionMediaServicesWereResetNotification object:nil];
        [nc addObserver:self selector:@selector(interrupted:) name:AVCaptureSessionWasInterruptedNotification object:nil];
        [nc addObserver:self selector:@selector(interrupted:) name:AVCaptureSessionRuntimeErrorNotification object:nil];
    }
    return self;
}

- (BOOL)busy { return _state != TGLRoundIdle; }
- (NSInteger)elapsedMs { return _take ? _take->ms : 0; }
- (BOOL)limitReached { return _take && _take->ms >= TGL_ROUND_MAX_MS; }

- (void)interrupted:(NSNotification *)n
{
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self interrupted:n]; }); return; }
    if ([[n name] isEqualToString:AVAudioSessionInterruptionNotification]) {
        NSNumber *type = [[n userInfo] objectForKey:AVAudioSessionInterruptionTypeKey];
        if (captureHasOwnAudio()) return;            /* our own recording did it; a phone call interrupts the capture session and the app too */
        if (type && [type unsignedIntegerValue] != AVAudioSessionInterruptionTypeBegan) return;
    }
    /* the system's own permission question also makes the app resign active */
    if (_state == TGLRoundRunning || _state == TGLRoundStopping) [self cancelWithReason:TGLVoiceEndInterrupted];
}

- (BOOL)start
{
    TGLRoundTake *take;
    SEL ask = NSSelectorFromString(@"requestAccessForMediaType:completionHandler:");
    if (_state != TGLRoundIdle) return NO;
    _state = TGLRoundAsking;
    take = _take = [[TGLRoundTake alloc] init];
    TGLAudioRequestRecordPermission(^(BOOL mic) {
        void (^camera)(BOOL) = ^(BOOL cam) {
            dispatch_async(dispatch_get_main_queue(), ^{ [self open:take allowed:mic && cam]; });
        };
        if ([AVCaptureDevice respondsToSelector:ask])            /* iOS 7 and later ask for the camera too */
            ((void (*)(id, SEL, NSString *, void (^)(BOOL)))objc_msgSend)([AVCaptureDevice class], ask, AVMediaTypeVideo, camera);
        else
            camera(YES);
    });
    return YES;
}

- (void)end:(TGLVoiceRecorderEnd)reason
{
    id<TGLRoundRecorderDelegate> d = _delegate;
    _state = TGLRoundIdle;
    _take = nil;
    [_preview removeFromSuperview];
    _preview = nil;
    [d roundRecorder:self didEndWithReason:reason];
}

- (AVCaptureDevice *)device
{
    AVCaptureDevicePosition want = _back ? AVCaptureDevicePositionBack : AVCaptureDevicePositionFront;
    for (AVCaptureDevice *d in [AVCaptureDevice devicesWithMediaType:AVMediaTypeVideo])
        if (d.position == want) return d;
    return [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
}

/* The connection of a new camera input: upright, not mirrored (only the preview is, which the system does by itself). */
- (void)orient:(TGLRoundTake *)take
{
    AVCaptureConnection *c = [take->videoOut connectionWithMediaType:AVMediaTypeVideo];
    if (c.supportsVideoOrientation)
        c.videoOrientation = TGLIsPad() ? (AVCaptureVideoOrientation)[UIApplication sharedApplication].statusBarOrientation
                                        : AVCaptureVideoOrientationPortrait;
    else
        take->turn = YES;
    if (c.supportsVideoMirroring) c.videoMirrored = NO;
}

- (BOOL)addCamera:(TGLRoundTake *)take
{
    AVCaptureDevice *d = [self device];
    AVCaptureDeviceInput *in = d ? [AVCaptureDeviceInput deviceInputWithDevice:d error:NULL] : nil;
    if (!in || ![take->session canAddInput:in]) return NO;
    [take->session addInput:in];
    take->camera = in;
    return YES;
}

- (void)open:(TGLRoundTake *)take allowed:(BOOL)allowed
{
    AVAudioSession *a = [AVAudioSession sharedInstance];
    AVCaptureDevice *mic;
    AVCaptureDeviceInput *micIn;
    AVCaptureSession *s;
    NSString *preset;
    __weak TGLRoundRecorder *weak = self;
    __weak TGLRoundTake *weakTake = take;
    if (take != _take || _state != TGLRoundAsking) return;                /* released meanwhile */
    if (!allowed) { [self end:TGLVoiceEndDenied]; return; }
    if ([UIApplication sharedApplication].applicationState != UIApplicationStateActive) { [self end:TGLVoiceEndInterrupted]; return; }
    take->prevCategory = [a category];
    if (captureHasOwnAudio()) {
        [a setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:NULL];
    } else if (![a setCategory:AVAudioSessionCategoryPlayAndRecord error:NULL] || ![a setActive:YES error:NULL]) {
        [self restoreAudio:take];
        [self end:TGLVoiceEndFailed];
        return;
    }
    take->path = [TGLSendFiles newPathWithExtension:@"mp4"];
    take->samples = dispatch_queue_create("org.legacygram.round.samples", DISPATCH_QUEUE_SERIAL);
    take->started = ^{
        TGLRoundRecorder *r = weak;
        if (r && weakTake && r->_take == weakTake && r->_state == TGLRoundRunning) [r->_delegate roundRecorderDidStart:r];
    };
    s = take->session = [[AVCaptureSession alloc] init];
    if (![self addCamera:take]) { [self restoreAudio:take]; [self end:TGLVoiceEndFailed]; return; }
    preset = TGLVideoDevice() == TGL_VDEV_3GS ? AVCaptureSessionPresetMedium : AVCaptureSessionPreset640x480;
    s.sessionPreset = [s canSetSessionPreset:preset] ? preset : AVCaptureSessionPresetMedium;
    mic = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeAudio];
    micIn = mic ? [AVCaptureDeviceInput deviceInputWithDevice:mic error:NULL] : nil;
    if (!micIn || ![s canAddInput:micIn]) { [self restoreAudio:take]; [self end:TGLVoiceEndNoMicrophone]; return; }
    [s addInput:micIn];
    take->videoOut = [[AVCaptureVideoDataOutput alloc] init];
    take->videoOut.videoSettings = [NSDictionary dictionaryWithObject:[NSNumber numberWithUnsignedInt:kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange]
                                                               forKey:(__bridge NSString *)kCVPixelBufferPixelFormatTypeKey];
    take->videoOut.alwaysDiscardsLateVideoFrames = YES;
    take->audioOut = [[AVCaptureAudioDataOutput alloc] init];
    if (![s canAddOutput:take->videoOut] || ![s canAddOutput:take->audioOut]) { [self restoreAudio:take]; [self end:TGLVoiceEndFailed]; return; }
    [s addOutput:take->videoOut];
    [s addOutput:take->audioOut];
    [self orient:take];
    [take->videoOut setSampleBufferDelegate:take queue:take->samples];
    [take->audioOut setSampleBufferDelegate:take queue:take->samples];
    _preview = [[TGLRoundPreview alloc] initWithFrame:CGRectZero];
    _preview.backgroundColor = [UIColor blackColor];
    _preview.layer.masksToBounds = YES;
    _preview.video = [AVCaptureVideoPreviewLayer layerWithSession:s];
    _preview.video.videoGravity = AVLayerVideoGravityResizeAspectFill;
    _preview.video.masksToBounds = YES;
    [_preview.layer addSublayer:_preview.video];
    _state = TGLRoundRunning;
    dispatch_async(_control, ^{ [s startRunning]; });
}

- (void)switchCamera
{
    TGLRoundTake *take = _take;
    if (_state != TGLRoundRunning || [TGLRoundRecorder cameraCount] < 2) return;
    _back = !_back;
    [take->session beginConfiguration];
    if (take->camera) [take->session removeInput:take->camera];
    take->camera = nil;
    if (![self addCamera:take]) { _back = !_back; (void)[self addCamera:take]; }
    [self orient:take];
    [take->session commitConfiguration];
    [_preview setNeedsLayout];
}

- (void)restoreAudio:(TGLRoundTake *)take
{
    AVAudioSession *a = [AVAudioSession sharedInstance];
    [a setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:NULL];
    if (take->prevCategory) [a setCategory:take->prevCategory error:NULL];
}

/* Camera and microphone are closed first; then `done` runs on the sample queue, after the last sample. */
- (void)close:(TGLRoundTake *)take then:(void (^)(void))done
{
    AVCaptureSession *s = take->session;
    dispatch_async(_control, ^{
        [s stopRunning];
        dispatch_async(take->samples, ^{
            take->closed = YES;
            [take->videoOut setSampleBufferDelegate:nil queue:NULL];
            [take->audioOut setSampleBufferDelegate:nil queue:NULL];
            dispatch_async(dispatch_get_main_queue(), ^{ [self restoreAudio:take]; });
            done();
        });
    });
}

- (void)finish
{
    TGLRoundTake *take = _take;
    if (_state == TGLRoundAsking) { [self end:TGLVoiceEndCancelled]; return; }
    if (_state != TGLRoundRunning) return;
    if (take->ms < 1000 || take->failed) {
        [self cancelWithReason:take->failed ? TGLVoiceEndFailed : TGLVoiceEndTooShort];
        return;
    }
    _state = TGLRoundStopping;
    [_preview removeFromSuperview];
    _preview = nil;
    [self close:take then:^{
        [take->videoIn markAsFinished];
        [take->audioIn markAsFinished];
        [take->writer finishWritingWithCompletionHandler:^{
            TGLOutVideo *v = take->writer.status == AVAssetWriterStatusCompleted ? [TGLVideoPrep finishFile:take->path] : nil;
            if (!v) [TGLSendFiles remove:take->path];
            v.round = YES;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (_take != take) { [TGLSendFiles remove:v.path]; return; }        /* cancelled while being written */
                if (!v) { [self end:TGLVoiceEndFailed]; return; }
                _state = TGLRoundIdle;
                _take = nil;
                [_delegate roundRecorder:self didFinishWithVideo:v];
            });
        }];
    }];
}

- (void)cancelWithReason:(TGLVoiceRecorderEnd)reason
{
    TGLRoundTake *take = _take;
    if (_state == TGLRoundIdle) return;
    if (_state == TGLRoundRunning) {
        [self close:take then:^{
            if (take->writer.status == AVAssetWriterStatusWriting) [take->writer cancelWriting];
            [TGLSendFiles remove:take->path];
        }];
    }
    /* a file that is being written is deleted when it completes: _take differs then */
    [self end:reason];
}

@end

#define TGL_RING_W 4.0

@implementation TGLRoundOverlay {
    TGLRoundRecorder *_recorder;
    CAShapeLayer *_track, *_ring;
    UIButton *_switch;
}

- (id)initWithRecorder:(TGLRoundRecorder *)recorder
{
    self = [super initWithFrame:CGRectZero];
    if (self) {
        _recorder = recorder;
        self.backgroundColor = [UIColor colorWithWhite:0 alpha:0.75];
        _track = [CAShapeLayer layer];
        _ring = [CAShapeLayer layer];
        _track.fillColor = _ring.fillColor = [UIColor clearColor].CGColor;
        _track.strokeColor = [UIColor colorWithWhite:1 alpha:0.25].CGColor;
        _ring.strokeColor = [UIColor whiteColor].CGColor;
        _track.lineWidth = _ring.lineWidth = TGL_RING_W;
        _ring.strokeEnd = 0;
        [self.layer addSublayer:_track];
        [self.layer addSublayer:_ring];
        if (recorder.preview) [self addSubview:recorder.preview];
        if ([TGLRoundRecorder cameraCount] > 1) {
            _switch = [UIButton buttonWithType:UIButtonTypeRoundedRect];
            [_switch setTitle:NSLocalizedString(@"chat.video.switch", nil) forState:UIControlStateNormal];
            _switch.titleLabel.font = [UIFont boldSystemFontOfSize:13];
            [_switch addTarget:recorder action:@selector(switchCamera) forControlEvents:UIControlEventTouchDown];
            [self addSubview:_switch];
        }
    }
    return self;
}

- (void)layoutSubviews
{
    CGSize b = self.bounds.size;
    CGFloat d = floor(MIN(MIN(b.width - 40, b.height - 64), 320)), r;
    CGRect f;
    [super layoutSubviews];
    if (d < 80) d = 80;
    f = CGRectMake(floor((b.width - d) / 2), floor(MAX(8, (b.height - d - 44) / 2)), d, d);
    _recorder.preview.frame = f;
    r = d / 2 + TGL_RING_W;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _track.path = _ring.path = [UIBezierPath bezierPathWithArcCenter:CGPointMake(CGRectGetMidX(f), CGRectGetMidY(f)) radius:r
                                                          startAngle:(CGFloat)-M_PI_2 endAngle:(CGFloat)(3 * M_PI_2) clockwise:YES].CGPath;
    [CATransaction commit];
    _switch.frame = CGRectMake(floor((b.width - 160) / 2), MIN(CGRectGetMaxY(f) + 12, b.height - 36), 160, 32);
}

- (void)setElapsedMs:(NSInteger)ms { _ring.strokeEnd = MIN(1.0, ms / (double)TGL_ROUND_MAX_MS); }

@end
