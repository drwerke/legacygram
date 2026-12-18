/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLVideoPlayer.h"
#import "TGLVideoViewController.h"
#import "TGLVoicePlayer.h"
#import "TGLImages.h"
#import "TGLImagesInternal.h"
#import "TGLAudio.h"
#import "TGLClient.h"
#include "tgl_common.h"
#include "tgl_mp4.h"
#include <sys/sysctl.h>

NSString *const TGLVideoPlayerDidChangeNotification = @"TGLVideoPlayerDidChange";
NSString *const TGLVideoPlayerTickNotification = @"TGLVideoPlayerTick";
NSString *const TGLVideoPlayerFailedNotification = @"TGLVideoPlayerFailed";

static NSString *const kScheme = @"tglvideo";
static NSString *const kTmpPrefix = @"tglvideo-";
static void *kStatusContext = &kStatusContext;

/* The decoder class of this device, from the hardware name: 3GS and iPod touch 3 decode Baseline 3.0 up to 640x480, the A4 devices
 * (iPhone 4, iPod touch 4, iPad) Main 3.1 up to 720p, everything newer (and the simulator) High 4.1 up to 1080p. */
static tgl_vdev TGLVideoDevice(void)
{
    static tgl_vdev d = TGL_VDEV_A5;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        char name[64];
        size_t n = sizeof name - 1;
        memset(name, 0, sizeof name);
        if (sysctlbyname("hw.machine", name, &n, NULL, 0) == 0) {
            NSString *m = [NSString stringWithUTF8String:name];
            if ([m hasPrefix:@"iPhone1,"] || [m hasPrefix:@"iPhone2,"] || [m hasPrefix:@"iPod1,"] || [m hasPrefix:@"iPod2,"] ||
                [m hasPrefix:@"iPod3,"]) d = TGL_VDEV_3GS;
            else if ([m hasPrefix:@"iPhone3,"] || [m hasPrefix:@"iPod4,"] || [m isEqualToString:@"iPad1,1"]) d = TGL_VDEV_A4;
        }
    });
    return d;
}

/* ---- the bytes for AVFoundation, from memory ------------------------------------------------------------ */

/* Serves the downloaded file to AVAssetResourceLoader. The delegate is called on `queue`; the data is immutable.
 *
 * WHY THIS IS ONLY USED FROM iOS 7: the byte-range part of the resource loader (contentInformationRequest, dataRequest, finishLoading)
 * was added in iOS 7.0; iOS 6.0 has the loader class but only the whole-response call (finishLoadingWithResponse:data:redirect:), which
 * AVFoundation honours for keys and redirects, not for media. So on iOS 6 (the 3GS, iPhone 4) the player takes the documented
 * fallback: a temporary file with NSFileProtectionComplete, removed on stop, on background and at launch. The runtime check is the
 * existence of AVAssetResourceLoadingDataRequest; the pragma below is only for the compiler, the code never runs on iOS 6. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability"
@interface TGLVideoSource : NSObject <AVAssetResourceLoaderDelegate>
@property (nonatomic, readonly) dispatch_queue_t queue;
- (id)initWithData:(NSData *)data mov:(BOOL)mov;
@end

@implementation TGLVideoSource {
    NSData *_data;
    BOOL _mov;
    dispatch_queue_t _queue;
}
@synthesize queue = _queue;

- (id)initWithData:(NSData *)data mov:(BOOL)mov
{
    self = [super init];
    if (self) {
        _data = data;
        _mov = mov;
        _queue = dispatch_queue_create("org.legacygram.video.source", DISPATCH_QUEUE_SERIAL);
    }
    return self;
}

- (BOOL)resourceLoader:(AVAssetResourceLoader *)loader shouldWaitForLoadingOfRequestedResource:(AVAssetResourceLoadingRequest *)req
{
    long long len = (long long)[_data length];
    AVAssetResourceLoadingContentInformationRequest *ci = req.contentInformationRequest;
    AVAssetResourceLoadingDataRequest *dr = req.dataRequest;
    if (![[[req.request URL] scheme] isEqualToString:kScheme]) return NO;
    if (ci) {
        ci.contentType = _mov ? @"com.apple.quicktime-movie" : @"public.mpeg-4";
        ci.contentLength = len;
        ci.byteRangeAccessSupported = YES;
    }
    if (dr) {
        long long off = dr.requestedOffset, want = dr.requestedLength, end;
        if (off < 0 || off > len) {
            [req finishLoadingWithError:[NSError errorWithDomain:@"TGLVideo" code:1 userInfo:nil]];
            return YES;
        }
        end = (want <= 0 || want > len - off) ? len : off + want;
        /* in slices, so that a request for the whole file never makes a second copy of it */
        while (off < end) {
            long long n = MIN(end - off, 256LL << 10);
            [dr respondWithData:[_data subdataWithRange:NSMakeRange((NSUInteger)off, (NSUInteger)n)]];
            off += n;
        }
    }
    [req finishLoading];
    return YES;
}
#pragma clang diagnostic pop
@end

/* ---- the player -------------------------------------------------------------------------------------------- */

@implementation TGLVideoPlayer {
    NSString *_key;
    TGLVideoState _state;
    BOOL _round;
    TGLPeer *_peer;
    TGLMessage *_message;
    TGLVideoToken *_fetch;
    float _dl;
    NSUInteger _gen;                         /* bumps on every start / stop: late answers of older work are dropped */
    AVPlayer *_player;
    AVPlayerItem *_item;
    TGLVideoSource *_source;
    NSString *_tmpPath;
    BOOL _triedFile;
    NSData *_data;                           /* the file being played */
    NSData *_lastData;                       /* the last file, kept (memory only) so that a second look needs no download */
    NSString *_lastKey;
    NSMutableSet *_unplayable;
    NSTimer *_timer;
    __weak UIViewController *_presenter;
    TGLVideoViewController *_viewer;
    BOOL _sessionActive;                     /* audio queue only */
}
@synthesize currentKey = _key, player = _player;

+ (TGLVideoPlayer *)sharedPlayer
{
    static TGLVideoPlayer *p;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ p = [[TGLVideoPlayer alloc] init]; });
    return p;
}

+ (NSString *)keyForPeer:(TGLPeer *)peer messageID:(int32_t)messageID
{
    return [NSString stringWithFormat:@"%ld:%lld:%d", (long)peer.type, (long long)peer.peerID, (int)messageID];
}

+ (void)removeTemporaryFiles
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *dir = NSTemporaryDirectory();
    for (NSString *n in [fm contentsOfDirectoryAtPath:dir error:NULL])
        if ([n hasPrefix:kTmpPrefix]) [fm removeItemAtPath:[dir stringByAppendingPathComponent:n] error:NULL];
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _unplayable = [NSMutableSet set];
        _dl = -1;
        [nc addObserver:self selector:@selector(interruption:) name:AVAudioSessionInterruptionNotification object:nil];
        [nc addObserver:self selector:@selector(routeChanged:) name:AVAudioSessionRouteChangeNotification object:nil];
        [nc addObserver:self selector:@selector(mediaReset:) name:AVAudioSessionMediaServicesWereResetNotification object:nil];
        [nc addObserver:self selector:@selector(enteredBackground:) name:UIApplicationDidEnterBackgroundNotification object:nil];
        [nc addObserver:self selector:@selector(memoryWarning:) name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
        [nc addObserver:self selector:@selector(chatChanged:) name:TGLChatsMessagesDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged:) name:TGLClientEnvironmentDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged:) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(itemEnded:) name:AVPlayerItemDidPlayToEndTimeNotification object:nil];
        [nc addObserver:self selector:@selector(itemFailedToEnd:) name:AVPlayerItemFailedToPlayToEndTimeNotification object:nil];
    }
    return self;
}

- (BOOL)currentIsRound { return _round; }
- (TGLVideoState)stateForKey:(NSString *)key { return (key && _key && [key isEqualToString:_key]) ? _state : TGLVideoStateIdle; }
- (float)downloadFractionForKey:(NSString *)key { return [self stateForKey:key] == TGLVideoStateDownloading ? _dl : -1; }
- (BOOL)isUnplayableKey:(NSString *)key { return key && [_unplayable containsObject:key]; }

- (NSTimeInterval)durationForKey:(NSString *)key
{
    double d;
    if (!key || !_key || ![key isEqualToString:_key]) return 0;
    d = _item ? CMTimeGetSeconds(_item.duration) : 0;
    return (d > 0 && d < 86400) ? d : (NSTimeInterval)_message.videoDuration;
}

- (NSTimeInterval)positionForKey:(NSString *)key
{
    double p;
    if (!key || !_key || ![key isEqualToString:_key] || !_player) return 0;
    p = CMTimeGetSeconds(_player.currentTime);
    return p > 0 && p < 86400 ? p : 0;
}

- (void)postChange { [[NSNotificationCenter defaultCenter] postNotificationName:TGLVideoPlayerDidChangeNotification object:self]; }

- (void)updateTimer
{
    BOOL want = _state == TGLVideoStatePlaying;
    if (want && !_timer) _timer = [NSTimer scheduledTimerWithTimeInterval:0.25 target:self selector:@selector(timerFired:) userInfo:nil repeats:YES];
    if (!want && _timer) { [_timer invalidate]; _timer = nil; }
}
- (void)timerFired:(NSTimer *)t { [[NSNotificationCenter defaultCenter] postNotificationName:TGLVideoPlayerTickNotification object:self]; }

/* ---- audio session (the audio queue, like the voice player) ---- */

- (void)activateSession
{
    dispatch_async(TGLAudioQueue(), ^{
        AVAudioSession *s = [AVAudioSession sharedInstance];
        if ([s setCategory:AVAudioSessionCategoryPlayback error:NULL] && [s setActive:YES error:NULL]) _sessionActive = YES;
    });
}

- (void)releaseSession
{
    dispatch_async(TGLAudioQueue(), ^{
        if (_sessionActive) {
            [[AVAudioSession sharedInstance] setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:NULL];
            _sessionActive = NO;
        }
    });
}

/* ---- life cycle ---- */

- (void)stop
{
    BOOL had = _key != nil || _player != nil;
    TGLVideoViewController *v = _viewer;
    _gen++;
    [[TGLImages sharedImages] cancelVideo:_fetch];
    _fetch = nil;
    [self dropPlayer];
    _viewer = nil;
    if (v) [v dismissViewControllerAnimated:YES completion:nil];
    _key = nil; _peer = nil; _message = nil; _data = nil;
    _state = TGLVideoStateIdle;
    _dl = -1;
    [self updateTimer];
    if (had) {
        [self releaseSession];
        [self postChange];
    }
}

- (void)stopForPeer:(TGLPeer *)peer { if (_peer && [_peer isEqual:peer]) [self stop]; }

- (void)dropPlayer
{
    if (_item) {
        [_item removeObserver:self forKeyPath:@"status" context:kStatusContext];
        _item = nil;
    }
    [_player pause];
    _player = nil;
    _source = nil;
    if (_tmpPath) {
        [[NSFileManager defaultManager] removeItemAtPath:_tmpPath error:NULL];
        _tmpPath = nil;
    }
    _triedFile = NO;
}

- (void)failWithText:(NSString *)text unplayable:(BOOL)unplayable
{
    if (unplayable && _key) [_unplayable addObject:_key];
    [self stop];
    if ([text length])
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLVideoPlayerFailedNotification object:self
                                                          userInfo:[NSDictionary dictionaryWithObject:text forKey:@"text"]];
}

- (void)tapMessage:(TGLMessage *)m peer:(TGLPeer *)peer presenter:(UIViewController *)presenter
{
    NSString *key;
    __weak TGLVideoPlayer *weak = self;
    NSUInteger gen;
    if (!m || !peer || !m.hasVideo || m.messageID <= 0) return;
    key = [TGLVideoPlayer keyForPeer:peer messageID:m.messageID];
    if (_key && [key isEqualToString:_key]) {
        switch (_state) {
        case TGLVideoStateDownloading:
        case TGLVideoStatePreparing: [self stop]; return;                    /* the second tap cancels */
        case TGLVideoStatePlaying:   if (_round) [self togglePause]; return;
        case TGLVideoStatePaused:    if (_round) [self togglePause]; return;
        default: break;
        }
    }
    [[TGLVoicePlayer sharedPlayer] stop];                                   /* one sound at a time */
    [self stop];
    if ([_unplayable containsObject:key] || m.videoMime == 3 ||
        tgl_video_size_ok((int)m.videoWidth, (int)m.videoHeight, TGLVideoDevice()) != TGL_VPLAY_OK) {
        _key = [key copy];                                                   /* fail() needs it to remember the verdict */
        [self failWithText:NSLocalizedString(@"video.err.device", nil) unplayable:YES];
        return;
    }
    _key = [key copy];
    _peer = peer;
    _message = m;
    _round = m.videoRound;
    _presenter = presenter;
    _dl = -1;
    gen = ++_gen;
    if (_lastData && [_lastKey isEqualToString:key]) {
        _state = TGLVideoStatePreparing;
        [self postChange];
        [self prepareData:_lastData];
        return;
    }
    _state = TGLVideoStateDownloading;
    [self postChange];
    _fetch = [[TGLImages sharedImages] fetchVideoPeerType:peer.type peerID:peer.peerID messageID:m.messageID round:m.videoRound
        progress:^(float f) {
            TGLVideoPlayer *s = weak;
            if (!s || s->_gen != gen || s->_state != TGLVideoStateDownloading) return;
            s->_dl = f;
            [s postChange];
        }
        completion:^(NSData *file, TGLMediaStatus st) {
            TGLVideoPlayer *s = weak;
            if (!s || s->_gen != gen) return;
            s->_fetch = nil;
            if (!file) {
                if (st == TGLMediaStatusAborted) { [s stop]; return; }
                [s failWithText:st == TGLMediaStatusNet ? NSLocalizedString(@"video.err.net", nil) : NSLocalizedString(@"video.err.fail", nil)
                     unplayable:NO];
                return;
            }
            s->_state = TGLVideoStatePreparing;
            [s postChange];
            [s prepareData:file];
        }];
}

/* The file is hostile until the box reader and the device policy say otherwise. */
- (void)prepareData:(NSData *)file
{
    tgl_mp4_info info;
    BOOL mov;
    if (tgl_mp4_probe([file bytes], [file length], &info) != TGL_OK || tgl_video_can_play(&info, TGLVideoDevice()) != TGL_VPLAY_OK) {
        [self failWithText:NSLocalizedString(@"video.err.device", nil) unplayable:YES];
        return;
    }
    mov = info.brand == TGL_MP4_FOURCC('q', 't', ' ', ' ');
    _data = file;
    _lastData = file;
    _lastKey = [_key copy];
    _source = [[TGLVideoSource alloc] initWithData:file mov:mov];
    [self activateSession];
    [self makeItemFromAsset:nil];
}

- (void)makeItemFromAsset:(AVURLAsset *)given
{
    AVURLAsset *asset = given;
    if (!asset) {
        asset = [AVURLAsset URLAssetWithURL:[NSURL URLWithString:[kScheme stringByAppendingString:@"://local/video.mp4"]] options:nil];
        if (!NSClassFromString(@"AVAssetResourceLoadingDataRequest") || ![asset respondsToSelector:@selector(resourceLoader)]) {
            [self makeItemFromTemporaryFile];
            return;
        }
        [asset.resourceLoader setDelegate:_source queue:_source.queue];
    }
    _item = [AVPlayerItem playerItemWithAsset:asset];
    [_item addObserver:self forKeyPath:@"status" options:0 context:kStatusContext];
    _player = [AVPlayer playerWithPlayerItem:_item];
    _player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
    [self postChange];
}

/* The one fallback: AVFoundation did not accept the in-memory source. The file is protected, in tmp, and removed by dropPlayer. */
- (void)makeItemFromTemporaryFile
{
    NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:
                      [NSString stringWithFormat:@"%@%08x.mp4", kTmpPrefix, arc4random()]];
    if (_triedFile || ![_data writeToFile:path options:NSDataWritingFileProtectionComplete error:NULL]) {
        [self failWithText:NSLocalizedString(@"video.err.device", nil) unplayable:YES];
        return;
    }
    _triedFile = YES;
    _tmpPath = path;
    (void)[[NSURL fileURLWithPath:path] setResourceValue:[NSNumber numberWithBool:YES] forKey:NSURLIsExcludedFromBackupKey error:NULL];
    _source = nil;
    [self makeItemFromAsset:[AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path] options:nil]];
}

- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)object change:(NSDictionary *)change context:(void *)context
{
    if (context != kStatusContext) { [super observeValueForKeyPath:path ofObject:object change:change context:context]; return; }
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self itemStatusChanged:object]; }); return; }
    [self itemStatusChanged:object];
}

- (void)itemStatusChanged:(AVPlayerItem *)item
{
    if (item != _item || _state != TGLVideoStatePreparing) return;
    if (item.status == AVPlayerItemStatusReadyToPlay) {
        _state = TGLVideoStatePlaying;
        [_player play];
        [self updateTimer];
        [self postChange];
        if (!_round) {
            UIViewController *p = _presenter;
            if (p) {
                _viewer = [[TGLVideoViewController alloc] init];
                [p presentViewController:_viewer animated:YES completion:nil];
            } else {
                [self stop];
            }
        }
    } else if (item.status == AVPlayerItemStatusFailed) {
        if (!_triedFile && _data) {                       /* memory source refused: the temporary file, once */
            AVPlayerItem *old = _item;
            [old removeObserver:self forKeyPath:@"status" context:kStatusContext];
            _item = nil;
            [_player pause];
            _player = nil;
            [self makeItemFromTemporaryFile];
        } else {
            [self failWithText:NSLocalizedString(@"video.err.device", nil) unplayable:YES];
        }
    }
}

- (void)itemEnded:(NSNotification *)n
{
    if (!_item || [n object] != _item) return;
    if (_round) { [self stop]; return; }                  /* back to the thumbnail */
    [_player seekToTime:kCMTimeZero];
    _state = TGLVideoStatePaused;
    [self updateTimer];
    [self postChange];
}

- (void)itemFailedToEnd:(NSNotification *)n
{
    if (_item && [n object] == _item) [self failWithText:NSLocalizedString(@"video.err.fail", nil) unplayable:NO];
}

/* ---- controls ---- */

- (void)togglePause
{
    if (!_player) return;
    if (_state == TGLVideoStatePlaying) {
        [_player pause];
        _state = TGLVideoStatePaused;
    } else if (_state == TGLVideoStatePaused) {
        [self activateSession];
        [_player play];
        _state = TGLVideoStatePlaying;
    } else {
        return;
    }
    [self updateTimer];
    [self postChange];
}

- (void)seekToFraction:(float)f
{
    double d = [self durationForKey:_key];
    if (!_player || d <= 0) return;
    f = f < 0 ? 0 : (f > 1 ? 1 : f);
    [_player seekToTime:CMTimeMakeWithSeconds(d * f, 600)];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLVideoPlayerTickNotification object:self];
}

/* ---- the world around ---- */

/* Audio session notifications may arrive on any thread: everything here runs on the main one. */
- (void)interruption:(NSNotification *)n
{
    NSNumber *type;
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self interruption:n]; }); return; }
    type = [[n userInfo] objectForKey:AVAudioSessionInterruptionTypeKey];
    if (type && [type unsignedIntegerValue] == AVAudioSessionInterruptionTypeBegan && _state == TGLVideoStatePlaying) [self togglePause];
}

- (void)routeChanged:(NSNotification *)n
{
    NSDictionary *u;
    NSUInteger reason;
    AVAudioSessionRouteDescription *prev;
    BOOL wasExternal = NO;
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self routeChanged:n]; }); return; }
    u = [n userInfo];
    reason = [[u objectForKey:AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue];
    prev = [u objectForKey:AVAudioSessionRouteChangePreviousRouteKey];
    if (reason != AVAudioSessionRouteChangeReasonOldDeviceUnavailable || _state != TGLVideoStatePlaying) return;
    for (AVAudioSessionPortDescription *p in prev.outputs) {
        NSString *t = p.portType;
        if (![t isEqualToString:AVAudioSessionPortBuiltInSpeaker] && ![t isEqualToString:AVAudioSessionPortBuiltInReceiver]) wasExternal = YES;
    }
    if (wasExternal) [self togglePause];                  /* unplugged headphones: never blast the loudspeaker */
}

- (void)mediaReset:(NSNotification *)n
{
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self mediaReset:n]; }); return; }
    [self stop];
}

- (void)enteredBackground:(NSNotification *)n
{
    [self stop];                                          /* no background audio mode; also removes the temporary file */
    _lastData = nil; _lastKey = nil;
}

- (void)memoryWarning:(NSNotification *)n
{
    if (_state == TGLVideoStateIdle) { _lastData = nil; _lastKey = nil; }
}

- (void)chatChanged:(NSNotification *)n
{
    TGLPeer *open = [TGLChats sharedChats].openPeer;
    if (_peer && (!open || ![open isEqual:_peer])) [self stop];
}

- (void)worldChanged:(NSNotification *)n { [self stop]; _lastData = nil; _lastKey = nil; [_unplayable removeAllObjects]; }

@end
