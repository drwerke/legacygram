/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLRoundRecorder.h"
#import "TGLSendFiles.h"
#import "TGLAudio.h"
#import "TGLDiagnostics.h"
#import "TGLSplitViewController.h"
#import "TGLVideoPlayer.h"
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/message.h>
#include "tgl_chats.h"
#include "tgl_video.h"
#include <libkern/OSAtomic.h>
#include <mach/mach.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

/* One core (3GS, iPhone 4, iPad 1): whatever the screen redraws while recording is taken from the pictures. There the live picture is
 * a plain square under a still cover with a round hole (no round masks, which are drawn apart for every frame), the background is
 * solid, the ring moves once a second and nothing is animated. Seen on a 3GS before: 368 ms to make one small picture. */
static BOOL slow_screen(void) { return TGLVideoDevice() != TGL_VDEV_A5; }

/* Processor time so far: the whole device (busy and all ticks) and this app (seconds). */
static void processor(unsigned *busy, unsigned *all, double *app)
{
    host_cpu_load_info_data_t h;
    struct rusage ru;
    mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
    mach_port_t host = mach_host_self();
    *busy = *all = 0;
    *app = 0;
    if (host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&h, &n) == KERN_SUCCESS) {
        *busy = h.cpu_ticks[CPU_STATE_USER] + h.cpu_ticks[CPU_STATE_SYSTEM] + h.cpu_ticks[CPU_STATE_NICE];
        *all = *busy + h.cpu_ticks[CPU_STATE_IDLE];
    }
    mach_port_deallocate(mach_task_self(), host);
    if (getrusage(RUSAGE_SELF, &ru) == 0)
        *app = ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
}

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
    if (!slow_screen()) self.layer.cornerRadius = self.video.cornerRadius = self.bounds.size.width / 2;
    if (self.video.connection.supportsVideoOrientation)
        self.video.connection.videoOrientation = TGLIsPad() ? (AVCaptureVideoOrientation)[UIApplication sharedApplication].statusBarOrientation
                                                            : AVCaptureVideoOrientationPortrait;
    [CATransaction commit];
}
@end

typedef NS_ENUM(NSInteger, TGLRoundState) { TGLRoundIdle, TGLRoundAsking, TGLRoundRunning, TGLRoundStopping };

/* One recording. HOW THE PICTURES TRAVEL (measured on a 3GS: 1.6 pictures a second reached the file when the camera's own buffers went
 * straight to the writer, which had to turn, cut and scale them; the camera has few buffers and waits for them to come back):
 *   camera -> `pictures` queue: cut, scaled and turned by us into a small buffer of our own, the camera's goes back at once
 *          -> `samples` queue: the writer, touched on this queue only; the microphone delivers here too. */
@interface TGLRoundTake : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate, AVCaptureAudioDataOutputSampleBufferDelegate> {
@public
    AVCaptureSession *session;
    AVCaptureDeviceInput *camera;
    AVCaptureVideoDataOutput *videoOut;
    AVCaptureAudioDataOutput *audioOut;
    AVAssetWriter *writer;
    AVAssetWriterInput *videoIn, *audioIn;
    AVAssetWriterInputPixelBufferAdaptor *adaptor;
    dispatch_queue_t samples, pictures;
    NSString *path, *prevCategory;
    CMTime first;
    volatile NSInteger ms;
    volatile BOOL closed, failed;
    volatile int rotation;      /* degrees from the sensor to upright */
    volatile int32_t side;      /* of the square picture; 0 until the writer is open */
    volatile int32_t pending;   /* pictures between the two queues */
    BOOL opening;               /* pictures queue */
    BOOL began;
    void (^started)(void);
    /* the start (see picture:at:) and what it cost */
    BOOL heard;                 /* the microphone delivers */
    int fresh;                  /* pictures since the writer is open */
    double openedAt;
    NSMutableArray *waiting;    /* sound the writer had no room for yet */
    CMTime last;
    int openMs, waitMs, gapStartMs, gapLaterMs, written, appendMaxMs;
    volatile int32_t offered, late, busy;
    double scaleSecs, copySecs, cpuSecs;                /* pictures queue: wall clock of all, of reading the camera's memory; processor time of all */
    uint8_t *copy;                                      /* pictures queue: the camera picture in ordinary memory */
    size_t copySize;
    unsigned busy0, all0;
    double app0, wall0;
    int scaled;
}
- (void)feedSound;
- (void)report;
@end

@implementation TGLRoundTake

- (void)dealloc { free(copy); }

/* The largest square the encoder takes, never larger than the camera picture. */
- (BOOL)openWriterForShortSide:(size_t)shortSide
{
    static const int sides[] = { 384, 320, 240 };
    tgl_vdev dev = TGLVideoDevice();
    int i = dev == TGL_VDEV_3GS ? 2 : dev == TGL_VDEV_A4 ? 1 : 0, chosen = 0;
    AudioChannelLayout layout;
    NSDictionary *video = nil, *audio;
    writer = [[AVAssetWriter alloc] initWithURL:[NSURL fileURLWithPath:path] fileType:AVFileTypeMPEG4 error:NULL];
    if (!writer) return NO;
    writer.shouldOptimizeForNetworkUse = YES;
    for (; i < 3; i++) {
        NSDictionary *c, *d;
        if ((size_t)sides[i] > shortSide && i < 2) continue;
        c = [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInt:sides[i] <= 240 ? 500000 : 900000], AVVideoAverageBitRateKey,
             AVVideoProfileLevelH264Baseline30, AVVideoProfileLevelKey, [NSNumber numberWithInt:30], AVVideoMaxKeyFrameIntervalKey, nil];
        d = [NSDictionary dictionaryWithObjectsAndKeys:AVVideoCodecH264, AVVideoCodecKey, [NSNumber numberWithInt:sides[i]], AVVideoWidthKey,
             [NSNumber numberWithInt:sides[i]], AVVideoHeightKey, c, AVVideoCompressionPropertiesKey, nil];
        if ([writer canApplyOutputSettings:d forMediaType:AVMediaTypeVideo]) { video = d; chosen = sides[i]; break; }
    }
    if (!video) return NO;
    videoIn = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:video];
    videoIn.expectsMediaDataInRealTime = YES;
    adaptor = [AVAssetWriterInputPixelBufferAdaptor assetWriterInputPixelBufferAdaptorWithAssetWriterInput:videoIn sourcePixelBufferAttributes:
               @{ (__bridge id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
                  (__bridge id)kCVPixelBufferWidthKey: @(chosen), (__bridge id)kCVPixelBufferHeightKey: @(chosen) }];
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
    if (![writer startWriting]) return NO;
    OSMemoryBarrier();                                                   /* the pictures queue takes buffers from the adaptor once it sees the side */
    side = chosen;
    return YES;
}

/* Sound is never thrown away while the writer is busy: it interleaves, and without sound it stops taking pictures too. */
- (void)feedSound
{
    while ([waiting count] && audioIn.readyForMoreMediaData) {
        (void)[audioIn appendSampleBuffer:(__bridge CMSampleBufferRef)[waiting objectAtIndex:0]];
        [waiting removeObjectAtIndex:0];
    }
    while ([waiting count] > 100) [waiting removeObjectAtIndex:0];       /* about 2 s: something is wrong, keep the memory */
}

/* Pictures queue. The camera picture, cut to a square, upright, in a buffer of the writer's pool (the caller's reference). It is copied
 * whole first: the camera's memory may not be cached, and turning reads it in columns, four pixels for one. */
- (CVPixelBufferRef)squareOf:(CVImageBufferRef)px side:(int)d
{
    CVPixelBufferRef b = NULL;
    double from = CACurrentMediaTime();
    int64_t cpu = tgl_thread_cpu_us();
    size_t sy, suv, ny, nuv, w, h;
    CVPixelBufferPoolRef pool = adaptor.pixelBufferPool;
    if (CVPixelBufferGetPlaneCount(px) != 2) return NULL;
    if (CVPixelBufferLockBaseAddress(px, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return NULL;
    w = CVPixelBufferGetWidth(px); h = CVPixelBufferGetHeight(px);
    sy = CVPixelBufferGetBytesPerRowOfPlane(px, 0); suv = CVPixelBufferGetBytesPerRowOfPlane(px, 1);
    ny = sy * CVPixelBufferGetHeightOfPlane(px, 0); nuv = suv * CVPixelBufferGetHeightOfPlane(px, 1);
    if (copySize < ny + nuv) {
        free(copy);
        copy = malloc(ny + nuv);
        copySize = copy ? ny + nuv : 0;
    }
    if (copy) {
        memcpy(copy, CVPixelBufferGetBaseAddressOfPlane(px, 0), ny);
        memcpy(copy + ny, CVPixelBufferGetBaseAddressOfPlane(px, 1), nuv);
    }
    CVPixelBufferUnlockBaseAddress(px, kCVPixelBufferLock_ReadOnly);
    if (!copy) return NULL;
    copySecs += CACurrentMediaTime() - from;
    if (!pool || CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &b) != kCVReturnSuccess) {
        b = NULL;
        if (CVPixelBufferCreate(NULL, (size_t)d, (size_t)d, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                (__bridge CFDictionaryRef)@{ (__bridge id)kCVPixelBufferIOSurfacePropertiesKey: @{} }, &b) != kCVReturnSuccess) return NULL;
    }
    if (CVPixelBufferLockBaseAddress(b, 0) != kCVReturnSuccess) { CVPixelBufferRelease(b); return NULL; }
    tgl_video_scale_nv12_nv12(copy, (int)sy, copy + ny, (int)suv, (int)w, (int)h, rotation,
                              CVPixelBufferGetBaseAddressOfPlane(b, 0), (int)CVPixelBufferGetBytesPerRowOfPlane(b, 0),
                              CVPixelBufferGetBaseAddressOfPlane(b, 1), (int)CVPixelBufferGetBytesPerRowOfPlane(b, 1), d, d);
    CVPixelBufferUnlockBaseAddress(b, 0);
    scaleSecs += CACurrentMediaTime() - from;
    cpuSecs += (tgl_thread_cpu_us() - cpu) / 1e6;
    scaled++;
    return b;
}

/* Samples queue. THE START: opening the writer sets up the encoder and takes a good part of a second on old devices, and the
 * microphone delivers later than the camera. Pictures lost meanwhile are a still start of the message. So the message begins (and
 * the screen says so) with a picture taken after that, when sound flows too. */
- (void)picture:(CVPixelBufferRef)b at:(CMTime)at
{
    double t, gap, from;
    if (closed || failed) return;
    if (!began) {
        double waited = CACurrentMediaTime() - openedAt;
        if (++fresh < 2 || (audioIn && !heard && waited < 1.5)) return;  /* a microphone that never speaks holds nothing up for long */
        waitMs = (int)(waited * 1000);
        first = last = at;
        [writer startSessionAtSourceTime:at];
        began = YES;
        processor(&busy0, &all0, &app0);
        wall0 = CACurrentMediaTime();
        if (started) dispatch_async(dispatch_get_main_queue(), started);
    }
    t = CMTimeGetSeconds(CMTimeSubtract(at, first));
    if (t * 1000 >= TGL_ROUND_MAX_MS) { ms = TGL_ROUND_MAX_MS; return; }
    [self feedSound];
    from = CACurrentMediaTime();
    if (videoIn.readyForMoreMediaData && [adaptor appendPixelBuffer:b withPresentationTime:at]) {
        int took = (int)((CACurrentMediaTime() - from) * 1000);
        if (took > appendMaxMs) appendMaxMs = took;
        gap = CMTimeGetSeconds(CMTimeSubtract(at, last)) * 1000;
        if (t < 3) { if (gap > gapStartMs) gapStartMs = (int)gap; }
        else if (gap > gapLaterMs) gapLaterMs = (int)gap;
        last = at;
        written++;
        ms = (NSInteger)(t * 1000);
    } else {
        OSAtomicIncrement32(&busy);
    }
    if (writer.status == AVAssetWriterStatusFailed) failed = YES;
}

- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sample fromConnection:(AVCaptureConnection *)connection
{
    CMTime at;
    if (closed || failed || !CMSampleBufferDataIsReady(sample)) return;
    at = CMSampleBufferGetPresentationTimeStamp(sample);
    if (output == videoOut) {                                            /* pictures queue */
        CVImageBufferRef px = CMSampleBufferGetImageBuffer(sample);
        CVPixelBufferRef b;
        if (!px) return;
        if (!opening) {
            size_t shortSide = MIN(CVPixelBufferGetWidth(px), CVPixelBufferGetHeight(px));
            opening = YES;
            dispatch_async(samples, ^{
                double from = CACurrentMediaTime();
                if (closed) return;
                waiting = [NSMutableArray array];
                if (![self openWriterForShortSide:shortSide]) { failed = YES; return; }
                [TGLSendFiles protect:path];
                openedAt = CACurrentMediaTime();
                openMs = (int)((openedAt - from) * 1000);
            });
            return;
        }
        if (!side) return;
        OSAtomicIncrement32(&offered);
        if (pending >= 3) { OSAtomicIncrement32(&late); return; }        /* the writer is behind: the camera must not wait for it */
        b = [self squareOf:px side:side];
        if (!b) { failed = YES; return; }
        OSAtomicIncrement32Barrier(&pending);
        dispatch_async(samples, ^{ @autoreleasepool {
            [self picture:b at:at];
            CVPixelBufferRelease(b);
            OSAtomicDecrement32Barrier(&pending);
        } });
    } else if (output == audioOut && writer) {                           /* samples queue */
        heard = YES;
        if (began && ms < TGL_ROUND_MAX_MS && audioIn && CMTimeCompare(at, first) >= 0) {
            [waiting addObject:(__bridge id)sample];
            [self feedSound];
        }
        if (writer.status == AVAssetWriterStatusFailed) failed = YES;
    }
}

/* Numbers only, for the diagnostics: was the recording smooth, and if not, where were pictures lost? */
- (void)report
{
    TGLDiagnostics *d = [TGLDiagnostics shared];
    unsigned b, all;
    double app, wall = CACurrentMediaTime() - wall0;
    processor(&b, &all, &app);
    if (began && all > all0 && wall > 0.5) {
        [d setNumber:100.0 * (b - busy0) / (all - all0) forKey:@"round.cpu_device_pct"];
        [d setNumber:100.0 * (app - app0) / wall forKey:@"round.cpu_app_pct"];
    }
    [d setNumber:scaled ? copySecs * 1000 / scaled : 0 forKey:@"round.copy_ms"];
    [d setNumber:scaled ? cpuSecs * 1000 / scaled : 0 forKey:@"round.scale_cpu_ms"];
    [d setNumber:side forKey:@"round.side"];
    [d setNumber:openMs forKey:@"round.open_ms"];
    [d setNumber:waitMs forKey:@"round.wait_ms"];
    [d setNumber:gapStartMs forKey:@"round.gap_start_ms"];
    [d setNumber:gapLaterMs forKey:@"round.gap_later_ms"];
    [d setNumber:offered forKey:@"round.offered"];
    [d setNumber:late forKey:@"round.late"];
    [d setNumber:busy forKey:@"round.drops"];
    [d setNumber:written forKey:@"round.written"];
    [d setNumber:appendMaxMs forKey:@"round.append_max_ms"];
    [d setNumber:scaled ? scaleSecs * 1000 / scaled : 0 forKey:@"round.scale_ms"];
    [d setNumber:ms > 0 ? written * 1000.0 / ms : 0 forKey:@"round.fps"];
    [d setNumber:heard forKey:@"round.sound"];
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

/* The connection of a new camera input: as the sensor sees it (the system's own turning is slow on old devices, we turn while
 * scaling), not mirrored (only the preview is, which the system does by itself), and no more pictures than the device can take. */
- (void)orient:(TGLRoundTake *)take
{
    AVCaptureConnection *c = [take->videoOut connectionWithMediaType:AVMediaTypeVideo];
    UIInterfaceOrientation o = TGLIsPad() ? [UIApplication sharedApplication].statusBarOrientation : UIInterfaceOrientationPortrait;
    BOOL front = take->camera.device.position == AVCaptureDevicePositionFront;
    tgl_vdev dev = TGLVideoDevice();
    int fps = dev == TGL_VDEV_3GS ? 15 : dev == TGL_VDEV_A4 ? 24 : 30;
    /* the table of the calls (TGLCallCamera), by interface orientation */
    take->rotation = o == UIInterfaceOrientationLandscapeRight ? (front ? 180 : 0) : o == UIInterfaceOrientationLandscapeLeft ? (front ? 0 : 180) :
                     o == UIInterfaceOrientationPortraitUpsideDown ? 270 : 90;
    if (c.supportsVideoMirroring) c.videoMirrored = NO;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (c.supportsVideoMinFrameDuration) c.videoMinFrameDuration = CMTimeMake(1, fps);        /* iOS 6 has no device-side setting */
#pragma clang diagnostic pop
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
    take->pictures = dispatch_queue_create("org.legacygram.round.pictures", DISPATCH_QUEUE_SERIAL);
    /* above the screen's own work, below the system's sound; a few ms a picture */
    dispatch_set_target_queue(take->samples, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_HIGH, 0));
    dispatch_set_target_queue(take->pictures, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_HIGH, 0));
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
    [take->videoOut setSampleBufferDelegate:take queue:take->pictures];
    [take->audioOut setSampleBufferDelegate:take queue:take->samples];
    _preview = [[TGLRoundPreview alloc] initWithFrame:CGRectZero];
    _preview.backgroundColor = [UIColor blackColor];
    _preview.layer.masksToBounds = YES;      /* the picture is taller than the square; without round corners this is a plain cut and costs little */
    _preview.video = [AVCaptureVideoPreviewLayer layerWithSession:s];
    _preview.video.videoGravity = AVLayerVideoGravityResizeAspectFill;
    _preview.video.masksToBounds = YES;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if (slow_screen() && _preview.video.connection.supportsVideoMinFrameDuration) _preview.video.connection.videoMinFrameDuration = CMTimeMake(1, 15);
#pragma clang diagnostic pop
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
        dispatch_sync(take->pictures, ^{});                  /* the last picture is on its way to the writer */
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
        [take feedSound];
        [take report];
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
    CALayer *_cover;             /* one core: the background with a round hole and the track, over the square picture */
    CGFloat _coverSide;
    NSInteger _shown;
    UIButton *_switch;
}

- (id)initWithRecorder:(TGLRoundRecorder *)recorder
{
    self = [super initWithFrame:CGRectZero];
    if (self) {
        _recorder = recorder;
        self.backgroundColor = slow_screen() ? [self solid] : [UIColor colorWithWhite:0 alpha:0.75];
        self.opaque = slow_screen();
        _shown = -1;
        _track = [CAShapeLayer layer];
        _ring = [CAShapeLayer layer];
        _track.fillColor = _ring.fillColor = [UIColor clearColor].CGColor;
        _track.strokeColor = [UIColor colorWithWhite:1 alpha:0.25].CGColor;
        _ring.strokeColor = [UIColor whiteColor].CGColor;
        _track.lineWidth = _ring.lineWidth = TGL_RING_W;
        _ring.strokeEnd = 0;
        if (recorder.preview) [self addSubview:recorder.preview];
        if (slow_screen()) {
            _cover = [CALayer layer];
            [self.layer addSublayer:_cover];
        } else {
            [self.layer addSublayer:_track];
        }
        [self.layer addSublayer:_ring];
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

- (UIColor *)solid { return [UIColor colorWithWhite:0.13 alpha:1]; }

- (void)drawCover:(CGFloat)d
{
    CGFloat e = TGL_RING_W * 2, side = d + 2 * e;
    CGRect all = CGRectMake(0, 0, side, side);
    CGContextRef c;
    if (_coverSide == side) return;
    _coverSide = side;
    UIGraphicsBeginImageContextWithOptions(all.size, NO, 0);
    c = UIGraphicsGetCurrentContext();
    [[self solid] setFill];
    CGContextFillRect(c, all);
    [[UIColor colorWithWhite:1 alpha:0.25] setStroke];
    CGContextSetLineWidth(c, TGL_RING_W);
    CGContextStrokeEllipseInRect(c, CGRectInset(all, e - TGL_RING_W, e - TGL_RING_W));
    CGContextSetBlendMode(c, kCGBlendModeClear);
    CGContextFillEllipseInRect(c, CGRectInset(all, e, e));
    _cover.contents = (__bridge id)UIGraphicsGetImageFromCurrentImageContext().CGImage;
    UIGraphicsEndImageContext();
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
    if (_cover) {
        [self drawCover:d];
        _cover.frame = CGRectInset(f, -2 * TGL_RING_W, -2 * TGL_RING_W);
    }
    _track.path = _ring.path = [UIBezierPath bezierPathWithArcCenter:CGPointMake(CGRectGetMidX(f), CGRectGetMidY(f)) radius:r
                                                          startAngle:(CGFloat)-M_PI_2 endAngle:(CGFloat)(3 * M_PI_2) clockwise:YES].CGPath;
    [CATransaction commit];
    _switch.frame = CGRectMake(floor((b.width - 160) / 2), MIN(CGRectGetMaxY(f) + 12, b.height - 36), 160, 32);
}

/* Without the implicit animation, which redraws the ring 60 times a second. */
- (void)setElapsedMs:(NSInteger)ms
{
    NSInteger step = ms / (slow_screen() ? 1000 : 100);
    if (step == _shown) return;
    _shown = step;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _ring.strokeEnd = MIN(1.0, ms / (double)TGL_ROUND_MAX_MS);
    [CATransaction commit];
}

@end
