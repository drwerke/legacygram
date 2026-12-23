/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLGifPlayer.h"
#import "TGLGifView.h"
#import "TGLVideoPlayer.h"
#import "TGLVoicePlayer.h"
#import "TGLCalls.h"
#import "TGLShared.h"
#import "TGLImages.h"
#import "TGLImagesInternal.h"
#import "TGLClient.h"
#import <ImageIO/ImageIO.h>
#include "tgl_common.h"
#include "tgl_gif.h"
#include "tgl_mp4.h"

NSString *const TGLGifDidChangeNotification = @"TGLGifDidChange";
NSString *const TGLGifFrameNotification = @"TGLGifFrame";
NSString *const TGLGifFailedNotification = @"TGLGifFailed";

static NSString *const kAutoplayKey = @"org.legacygram.gif.autoplay";
/* The "tglvideo-" prefix: TGLVideoPlayer removes what a kill left in tmp at launch. */
static NSString *const kTmpPrefix = @"tglvideo-gif-";
static void *kGifStatus = &kGifStatus;
enum { kSlowLoops = 3, kPrepareSeconds = 8 };

static BOOL TGLGifFast(void) { return TGLVideoDevice() == TGL_VDEV_A5; }

/* ---- frames of an image/gif ----------------------------------------------------------------------------- */

@interface TGLGifFrame : NSObject
@property (nonatomic, strong) UIImage *image;
@property (nonatomic) int delayMs;
@property (nonatomic) int index;
@end
@implementation TGLGifFrame
@synthesize image, delayMs, index;
@end

/* A bounded window of decoded frames. Main thread API; the image source is touched only on the queue. */
@interface TGLGifFrames : NSObject
@property (nonatomic, readonly) int count;
@property (nonatomic) BOOL cancelled;
- (id)initWithData:(NSData *)data;
- (TGLGifFrame *)take;                  /* nil: not decoded yet */
- (BOOL)failed;
@end

static dispatch_queue_t TGLGifQueue(void)
{
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        q = dispatch_queue_create("org.legacygram.gif", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(q, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW, 0));
    });
    return q;
}

static TGLGifFrame *TGLGifDecodeFrame(CGImageSourceRef src, int index, int maxSide)
{
    NSDictionary *opts = [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:NO] forKey:(__bridge id)kCGImageSourceShouldCache];
    CGImageRef full = CGImageSourceCreateImageAtIndex(src, (size_t)index, (__bridge CFDictionaryRef)opts), small = NULL;
    CFDictionaryRef props;
    CGColorSpaceRef cs;
    CGContextRef c;
    TGLGifFrame *f = nil;
    double delay = 0;
    int w, h, dw, dh;
    if (!full) return nil;
    w = (int)CGImageGetWidth(full); h = (int)CGImageGetHeight(full);
    if (w <= 0 || h <= 0 || w > TGL_GIF_MAX_SIDE || h > TGL_GIF_MAX_SIDE) { CGImageRelease(full); return nil; }
    tgl_gif_fit(w, h, maxSide, &dw, &dh);
    cs = CGColorSpaceCreateDeviceRGB();
    c = CGBitmapContextCreate(NULL, (size_t)dw, (size_t)dh, 8, 0, cs, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(cs);
    if (c) {
        CGContextDrawImage(c, CGRectMake(0, 0, dw, dh), full);          /* decodes here, off the main thread */
        small = CGBitmapContextCreateImage(c);
        CGContextRelease(c);
    }
    CGImageRelease(full);
    if (!small) return nil;
    props = CGImageSourceCopyPropertiesAtIndex(src, (size_t)index, NULL);
    if (props) {
        NSDictionary *g = [(__bridge NSDictionary *)props objectForKey:(__bridge id)kCGImagePropertyGIFDictionary];
        NSNumber *n = [g objectForKey:(__bridge id)kCGImagePropertyGIFUnclampedDelayTime];
        if (![n doubleValue]) n = [g objectForKey:(__bridge id)kCGImagePropertyGIFDelayTime];
        delay = [n doubleValue];
        CFRelease(props);
    }
    f = [[TGLGifFrame alloc] init];
    f.image = [UIImage imageWithCGImage:small];
    f.delayMs = tgl_gif_delay_ms(delay);
    f.index = index;
    CGImageRelease(small);
    return f;
}

@implementation TGLGifFrames {
    CGImageSourceRef _src;
    NSMutableArray *_ready;
    int _count, _next, _window, _maxSide;
    BOOL _busy, _failed, _cancelled;
}
@synthesize count = _count, cancelled = _cancelled;

- (id)initWithData:(NSData *)data
{
    tgl_gif_info info;
    int dw, dh;
    self = [super init];
    if (!self || tgl_gif_scan([data bytes], [data length], &info) != TGL_OK) return nil;     /* refused before ImageIO sees it */
    _src = CGImageSourceCreateWithData((__bridge CFDataRef)data, NULL);
    if (!_src) return nil;
    _count = (int)CGImageSourceGetCount(_src);
    if (_count < 1 || _count > TGL_GIF_MAX_FRAMES) return nil;
    _maxSide = TGLGifFast() ? 480 : 256;
    tgl_gif_fit(info.width, info.height, _maxSide, &dw, &dh);
    _window = tgl_gif_window(dw, dh, TGLGifFast() ? 6 << 20 : 2 << 20);
    if (_count < _window) _window = _count;
    _ready = [NSMutableArray array];
    [self fill];
    return self;
}

- (void)dealloc { if (_src) CFRelease(_src); }
- (BOOL)failed { return _failed; }

- (void)fill
{
    CGImageSourceRef src = _src;
    int index = _next, side = _maxSide;
    if (_busy || _failed || _cancelled || (int)[_ready count] >= _window) return;
    _busy = YES;
    dispatch_async(TGLGifQueue(), ^{
        TGLGifFrame *f;
        @autoreleasepool { f = TGLGifDecodeFrame(src, index, side); }
        dispatch_async(dispatch_get_main_queue(), ^{            /* the blocks keep self, so the source, alive */
            self->_busy = NO;
            if (self->_cancelled) return;
            if (!f) { self->_failed = YES; return; }
            [self->_ready addObject:f];
            self->_next = (self->_next + 1) % self->_count;
            [self fill];
        });
    });
}

- (TGLGifFrame *)take
{
    TGLGifFrame *f = nil;
    if ([_ready count]) {
        f = [_ready objectAtIndex:0];
        [_ready removeObjectAtIndex:0];
        if (_count > 1) [self fill];                             /* a still picture is decoded once */
    }
    return f;
}
@end

/* ---- the player ------------------------------------------------------------------------------------------ */

@implementation TGLGifPlayer {
    NSString *_key;
    TGLPeer *_peer;
    TGLGifState _state;
    int _maxLoops, _loops;                   /* 0 = forever */
    BOOL _byUser;
    NSUInteger _gen;
    float _fraction;
    TGLVideoToken *_fetch;
    NSData *_lastData;                       /* memory only: a second start needs no download */
    NSString *_lastKey;
    AVPlayer *_player;
    AVPlayerItem *_item;
    NSString *_tmpPath;
    TGLGifFrames *_frames;
    UIImage *_frame;
    NSTimer *_frameTimer;
    int _shownIndex;
    NSMutableSet *_unplayable, *_done;       /* done: stopped by the user or finished, until it leaves the screen */
}
@synthesize currentKey = _key, player = _player, frame = _frame;

+ (TGLGifPlayer *)sharedPlayer
{
    static TGLGifPlayer *p;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ p = [[TGLGifPlayer alloc] init]; });
    return p;
}

+ (BOOL)autoplay
{
    NSNumber *n = [[NSUserDefaults standardUserDefaults] objectForKey:kAutoplayKey];
    return n ? [n boolValue] : TGLGifFast();
}

+ (void)setAutoplay:(BOOL)on
{
    [[NSUserDefaults standardUserDefaults] setBool:on forKey:kAutoplayKey];
    if (!on) [[TGLGifPlayer sharedPlayer] stop];
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _unplayable = [NSMutableSet set];
        _done = [NSMutableSet set];
        [nc addObserver:self selector:@selector(leftForeground) name:UIApplicationDidEnterBackgroundNotification object:nil];
        [nc addObserver:self selector:@selector(stop) name:UIApplicationWillResignActiveNotification object:nil];
        [nc addObserver:self selector:@selector(leftForeground) name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged) name:TGLClientEnvironmentDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(yield) name:TGLVoicePlayerDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(yield) name:TGLVideoPlayerDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(yield) name:TGLCallDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(chatChanged) name:TGLChatsMessagesDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(itemEnded:) name:AVPlayerItemDidPlayToEndTimeNotification object:nil];
    }
    return self;
}

- (TGLGifState)stateForKey:(NSString *)key { return (key && _key && [key isEqualToString:_key]) ? _state : TGLGifStateIdle; }
- (float)fractionForKey:(NSString *)key { return [self stateForKey:key] == TGLGifStateLoading && _fetch ? _fraction : -1; }
- (BOOL)isUnplayableKey:(NSString *)key { return key && [_unplayable containsObject:key]; }
- (void)postChange { [[NSNotificationCenter defaultCenter] postNotificationName:TGLGifDidChangeNotification object:self]; }

/* Somebody else is using the screen or the speaker. */
- (BOOL)blocked
{
    TGLVoicePlayer *voice = [TGLVoicePlayer sharedPlayer];
    TGLVideoPlayer *video = [TGLVideoPlayer sharedPlayer];
    TGLVoiceState vs = voice.currentKey ? [voice stateForKey:voice.currentKey] : TGLVoiceStateIdle;
    TGLVideoState ws = video.currentKey ? [video stateForKey:video.currentKey] : TGLVideoStateIdle;
    return [UIApplication sharedApplication].applicationState != UIApplicationStateActive || [TGLCalls shared].inCall ||
           vs == TGLVoiceStatePlaying || vs == TGLVoiceStateLoading ||
           ws == TGLVideoStatePlaying || ws == TGLVideoStateDownloading || ws == TGLVideoStatePreparing;
}

- (void)stop
{
    if (!_key) return;
    _gen++;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(prepareTimedOut) object:nil];
    [[TGLImages sharedImages] cancelVideo:_fetch];
    _fetch = nil;
    [_frameTimer invalidate];
    _frameTimer = nil;
    _frames.cancelled = YES;
    _frames = nil;
    _frame = nil;
    if (_item) {
        [_item removeObserver:self forKeyPath:@"status" context:kGifStatus];
        _item = nil;
    }
    [_player pause];
    _player = nil;
    if (_tmpPath) {
        [[NSFileManager defaultManager] removeItemAtPath:_tmpPath error:NULL];
        _tmpPath = nil;
    }
    _key = nil;
    _peer = nil;
    _state = TGLGifStateIdle;
    [self postChange];
}

- (BOOL)holdsTemporaryFile { return _key != nil; }
- (void)stopForPeer:(TGLPeer *)peer { if (_peer && [_peer isEqual:peer]) [self stop]; }
- (void)leftForeground { [self stop]; _lastData = nil; _lastKey = nil; }
- (void)worldChanged { [self leftForeground]; [_unplayable removeAllObjects]; [_done removeAllObjects]; }
- (void)yield { if (_key && [self blocked]) [self stop]; }

- (void)chatChanged
{
    TGLPeer *open = [TGLChats sharedChats].openPeer;
    if (_peer && (!open || ![open isEqual:_peer]) && ![TGLSharedSession isShowingPeer:_peer]) [self stop];
}

- (void)stopByUser
{
    if (_key) [_done addObject:_key];
    [self stop];
}

- (void)noteVisibleKeys:(NSSet *)keys
{
    for (NSString *k in [_done allObjects])
        if (![keys containsObject:k]) [_done removeObject:k];
}

- (void)fail:(NSString *)textKey unplayable:(BOOL)unplayable
{
    BOOL tell = _byUser;
    if (_key) [(unplayable ? _unplayable : _done) addObject:_key];         /* no retry loop for an automatic start */
    [self stop];
    if (tell)
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLGifFailedNotification object:self
                                     userInfo:[NSDictionary dictionaryWithObject:NSLocalizedString(textKey, nil) forKey:@"text"]];
}

- (void)startMessage:(TGLMessage *)m peer:(TGLPeer *)peer byUser:(BOOL)byUser loops:(int)loops
{
    __weak TGLGifPlayer *weak = self;
    NSString *key;
    NSUInteger gen;
    BOOL image = m.gifImage;
    if (!m.hasGif || !peer || m.messageID <= 0 || [self blocked]) return;
    key = [TGLVideoPlayer keyForPeer:peer messageID:m.messageID];
    [self stop];
    if (byUser) [_done removeObject:key];
    _byUser = byUser;
    _key = [key copy];
    if (!m.gifDownload) { [self fail:image ? @"file.image.too_big" : @"video.err.device" unplayable:YES]; return; }
    if ([_unplayable containsObject:key]) { [self fail:@"video.err.device" unplayable:YES]; return; }
    _peer = peer;
    _maxLoops = loops;
    _loops = 0;
    _fraction = 0;
    _state = TGLGifStateLoading;
    gen = ++_gen;
    if (_lastData && [_lastKey isEqualToString:key]) {
        [self postChange];
        [self playData:_lastData image:image];
        return;
    }
    void (^progress)(float) = ^(float f) {
        TGLGifPlayer *s = weak;
        if (!s || s->_gen != gen) return;
        s->_fraction = f;
        [s postChange];
    };
    void (^done)(NSData *, TGLMediaStatus) = ^(NSData *file, TGLMediaStatus st) {
        TGLGifPlayer *s = weak;
        if (!s || s->_gen != gen) return;
        s->_fetch = nil;
        if (!file) {
            if (st == TGLMediaStatusAborted) [s stop];
            else [s fail:st == TGLMediaStatusNet ? @"video.err.net" : @"video.err.fail" unplayable:NO];
            return;
        }
        s->_lastData = file;
        s->_lastKey = [s->_key copy];
        [s playData:file image:image];
    };
    _fetch = image ? [[TGLImages sharedImages] fetchImageFilePeerType:peer.type peerID:peer.peerID messageID:m.messageID progress:progress completion:done]
                   : [[TGLImages sharedImages] fetchVideoPeerType:peer.type peerID:peer.peerID messageID:m.messageID round:NO
                                                         progress:progress completion:done];
    [self postChange];
}

- (void)playData:(NSData *)data image:(BOOL)image
{
    if (image) {
        _frames = [[TGLGifFrames alloc] initWithData:data];
        if (!_frames) { [self fail:@"video.err.device" unplayable:YES]; return; }
        _shownIndex = -1;
        [self scheduleFrame:0];
    } else {
        [self prepareMovie:data];
    }
}

- (void)scheduleFrame:(NSTimeInterval)delay
{
    [_frameTimer invalidate];
    _frameTimer = [NSTimer timerWithTimeInterval:delay target:self selector:@selector(frameDue:) userInfo:nil repeats:NO];
    [[NSRunLoop mainRunLoop] addTimer:_frameTimer forMode:NSRunLoopCommonModes];          /* keeps moving under the finger */
}

- (void)frameDue:(NSTimer *)t
{
    TGLGifFrame *f;
    _frameTimer = nil;
    if (_shownIndex >= 0 && _shownIndex == _frames.count - 1) {          /* the last frame had its time: one loop */
        _shownIndex = -1;
        if (_maxLoops && ++_loops >= _maxLoops) { [self stopByUser]; return; }
    }
    if (_frames.failed) { [self fail:@"video.err.fail" unplayable:YES]; return; }
    f = [_frames take];
    if (!f) { [self scheduleFrame:0.02]; return; }
    _frame = f.image;
    _shownIndex = f.index;
    if (_state != TGLGifStatePlaying) {
        _state = TGLGifStatePlaying;
        [self postChange];
    }
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLGifFrameNotification object:self];
    if (_frames.count > 1) [self scheduleFrame:f.delayMs / 1000.0];
}

/* AVPlayer on iOS 6 reads a file, not memory: a protected temporary one, removed on stop. The MP4 is hostile until the box reader
 * and the decoder limits say otherwise. */
- (void)prepareMovie:(NSData *)data
{
    tgl_mp4_info info;
    NSUInteger gen = _gen;
    NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:
                      [NSString stringWithFormat:@"%@%08x.mp4", kTmpPrefix, arc4random()]];
    BOOL sound;
    if (tgl_mp4_probe([data bytes], [data length], &info) != TGL_OK || tgl_video_verdict(&info, TGLVideoDevice()) == TGL_VTRY_NEVER) {
        [self fail:@"video.err.device" unplayable:YES];
        return;
    }
    sound = info.has_audio != 0;
    [self performSelector:@selector(prepareTimedOut) withObject:nil afterDelay:kPrepareSeconds];
    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
        BOOL ok = [data writeToFile:path options:NSDataWritingFileProtectionComplete error:NULL];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (gen != self->_gen) { [[NSFileManager defaultManager] removeItemAtPath:path error:NULL]; return; }
            if (!ok) { [self fail:@"video.err.fail" unplayable:NO]; return; }
            self->_tmpPath = path;
            [self makePlayerWithSound:sound];
        });
    });
}

- (void)makePlayerWithSound:(BOOL)sound
{
    AVURLAsset *file = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:_tmpPath] options:nil];
    AVAsset *asset = file;
    if (sound) {
        /* A player with an audio track would take the audio session and stop the user's music: keep the picture only.
         * (AVPlayer has no mute before iOS 7.) */
        AVMutableComposition *only = [AVMutableComposition composition];
        AVAssetTrack *video = [[file tracksWithMediaType:AVMediaTypeVideo] lastObject];
        AVMutableCompositionTrack *track = [only addMutableTrackWithMediaType:AVMediaTypeVideo preferredTrackID:kCMPersistentTrackID_Invalid];
        if (!video || ![track insertTimeRange:video.timeRange ofTrack:video atTime:kCMTimeZero error:NULL]) {
            [self fail:@"video.err.device" unplayable:YES];
            return;
        }
        asset = only;
    }
    _item = [AVPlayerItem playerItemWithAsset:asset];
    [_item addObserver:self forKeyPath:@"status" options:0 context:kGifStatus];
    _player = [AVPlayer playerWithPlayerItem:_item];
    _player.actionAtItemEnd = AVPlayerActionAtItemEndNone;
    _player.allowsExternalPlayback = NO;                        /* a GIF never takes over AirPlay */
}

- (void)prepareTimedOut
{
    if (_state == TGLGifStateLoading) [self fail:@"video.err.device" unplayable:YES];
}

- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)object change:(NSDictionary *)change context:(void *)context
{
    if (context != kGifStatus) { [super observeValueForKeyPath:path ofObject:object change:change context:context]; return; }
    dispatch_async(dispatch_get_main_queue(), ^{
        if (object != self->_item || self->_state != TGLGifStateLoading) return;
        if (self->_item.status == AVPlayerItemStatusReadyToPlay) {
            [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(prepareTimedOut) object:nil];
            self->_state = TGLGifStatePlaying;
            [self->_player play];
            [self postChange];
        } else if (self->_item.status == AVPlayerItemStatusFailed) {
            [self fail:@"video.err.device" unplayable:YES];
        }
    });
}

- (void)itemEnded:(NSNotification *)n
{
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self itemEnded:n]; }); return; }
    if (!_item || [n object] != _item) return;
    if (_maxLoops && ++_loops >= _maxLoops) { [self stopByUser]; return; }
    [_player seekToTime:kCMTimeZero];
}

- (void)tapMessage:(TGLMessage *)m peer:(TGLPeer *)peer presenter:(UIViewController *)presenter
{
    TGLGifState st = [self stateForKey:[TGLVideoPlayer keyForPeer:peer messageID:m.messageID]];
    if (st == TGLGifStatePlaying && TGLGifFast() && [TGLGifPlayer autoplay]) [self openMessage:m peer:peer presenter:presenter];
    else if (st != TGLGifStateIdle) [self stopByUser];
    else [self startMessage:m peer:peer byUser:YES loops:TGLGifFast() ? 0 : kSlowLoops];
}

- (void)openMessage:(TGLMessage *)m peer:(TGLPeer *)peer presenter:(UIViewController *)presenter
{
    if (!m.hasGif || !peer || presenter.presentedViewController || [TGLCalls shared].inCall) return;
    [self stop];
    [presenter presentViewController:[[TGLGifViewController alloc] initWithMessage:m peer:peer] animated:YES completion:nil];
}

- (void)playFullScreenMessage:(TGLMessage *)m peer:(TGLPeer *)peer
{
    [self startMessage:m peer:peer byUser:YES loops:0];
}

- (void)autoplayMessage:(TGLMessage *)m peer:(TGLPeer *)peer
{
    NSString *key = m ? [TGLVideoPlayer keyForPeer:peer messageID:m.messageID] : nil;
    if (!key || ![TGLGifPlayer autoplay]) return;
    if ((_key && [key isEqualToString:_key]) || [_done containsObject:key] || [_unplayable containsObject:key]) return;
    if (!m.gifDownload || (!([_lastKey isEqualToString:key]) && !tgl_gif_auto_download(m.gifSize))) return;    /* big ones need a tap */
    [self startMessage:m peer:peer byUser:NO loops:TGLGifFast() ? 0 : kSlowLoops];
}
@end
