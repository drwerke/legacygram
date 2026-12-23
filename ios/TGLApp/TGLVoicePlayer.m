/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLVoicePlayer.m. See the header for the behaviour; the rules of the threads are:
 *   main thread        : every property, the state machine, notifications, UIDevice;
 *   TGLAudioQueue()    : AVAudioSession, Audio Queue calls, the decoder (tgl_voice_dec_* are never called anywhere else);
 *   audio callback     : counts played frames and hands the returned buffer to TGLAudioQueue() to be refilled. Nothing else. */
#import "TGLVoicePlayer.h"
#import "TGLShared.h"
#import "TGLAudio.h"
#import "TGLVideoPlayer.h"
#import "TGLClient.h"
#import "TGLImages.h"
#import "TGLImagesInternal.h"
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <UIKit/UIKit.h>
#include "tgl_voice.h"

#define kPlayBufs 6
#define kPlayFrames 800                  /* 50 ms at 16 kHz: 1600 bytes per buffer, 9.6 KB in flight in all */

NSString *const TGLVoicePlayerDidChangeNotification = @"TGLVoicePlayerDidChange";
NSString *const TGLVoicePlayerTickNotification = @"TGLVoicePlayerTick";
NSString *const TGLVoicePlayerFailedNotification = @"TGLVoicePlayerFailed";

/* Owns one decoder. Only TGLAudioQueue() uses `dec`; the box is released wherever the last reference goes, when nobody uses it. */
@interface TGLDecoderBox : NSObject {
@public
    tgl_voice_dec *dec;
    int durationMs;
    __unsafe_unretained id owner;                 /* audio queue: the run that may read it (a stale run must not move the decoder) */
}
@end
@implementation TGLDecoderBox
- (void)dealloc { if (dec) tgl_voice_dec_free(dec); }
@end

/* One run of the output queue (from a play/resume/seek to the next pause/stop/end). */
@interface TGLPlayCtx : NSObject {
@public
    AudioQueueRef queue;                          /* audio queue */
    TGLDecoderBox *box;
    int baseMs;                                   /* position of the first frame of this run */
    volatile int32_t playedFrames, pending, flags;
    BOOL counted;                                 /* audio queue: this run holds the session active */
}
@end
enum { kPlayStopped = 1, kPlayEOF = 2, kPlayFinishSent = 4, kPlayError = 8 };
@implementation TGLPlayCtx
@end

static void TGLPlayFinished(TGLPlayCtx *c);      /* defined below the class */

/* Fills `buf` from the decoder and queues it again; AUDIO QUEUE THREAD (TGLAudioQueue()). */
static void TGLPlayRefill(TGLPlayCtx *c, AudioQueueBufferRef buf)
{
    int n = 0;
    if (!(c->flags & kPlayStopped) && c->queue && c->box->owner == c) {
        if (!(c->flags & kPlayEOF)) n = tgl_voice_dec_read(c->box->dec, (int16_t *)buf->mAudioData, kPlayFrames);
        if (n > 0) {
            buf->mAudioDataByteSize = (UInt32)n * 2;
            __sync_add_and_fetch(&c->pending, 1);
            if (AudioQueueEnqueueBuffer(c->queue, buf, 0, NULL) != noErr) __sync_sub_and_fetch(&c->pending, 1);
            return;
        }
        __sync_fetch_and_or(&c->flags, kPlayEOF | (n < 0 ? kPlayError : 0));
    }
    if ((c->flags & kPlayEOF) && c->pending == 0 && !(c->flags & (kPlayStopped | kPlayFinishSent))) {
        __sync_fetch_and_or(&c->flags, kPlayFinishSent);
        TGLPlayFinished(c);
    }
}

/* AUDIO THREAD: one buffer has been played completely. */
static void TGLPlayOut(void *ud, AudioQueueRef aq, AudioQueueBufferRef buf)
{
    @autoreleasepool {
        TGLPlayCtx *c = (__bridge TGLPlayCtx *)ud;
        if (c->flags & kPlayStopped) return;
        __sync_add_and_fetch(&c->playedFrames, (int32_t)(buf->mAudioDataByteSize / 2));
        __sync_sub_and_fetch(&c->pending, 1);
        dispatch_async(TGLAudioQueue(), ^{ TGLPlayRefill(c, buf); });
    }
}

@interface TGLVoicePlayer ()
- (void)playFinishedCtx:(TGLPlayCtx *)c error:(BOOL)error;
@end
static void TGLPlayFinished(TGLPlayCtx *c)
{
    BOOL err = (c->flags & kPlayError) != 0;
    dispatch_async(dispatch_get_main_queue(), ^{ [[TGLVoicePlayer sharedPlayer] playFinishedCtx:c error:err]; });
}

@implementation TGLVoicePlayer {
    /* main thread */
    TGLVoiceState _state;
    NSString *_key;
    TGLPeer *_peer;
    TGLMessage *_message;
    BOOL _listenedSent, _scrubbing, _scrubWasPlaying;
    int _posMs, _durationMs;                      /* position while paused / scrubbing; announced duration until the file is open */
    TGLDecoderBox *_box;
    TGLPlayCtx *_ctx;                             /* the running queue, nil when not playing */
    NSUInteger _gen;                              /* bumps on every start / stop: late answers of older work are dropped */
    TGLVoiceToken *_fetch;
    NSTimer *_timer;
    BOOL _proximityOn, _near;
    /* audio queue only */
    NSString *_prevCategory;
    BOOL _sessionActive;
    int _runs;
}

+ (TGLVoicePlayer *)sharedPlayer
{
    static TGLVoicePlayer *p;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ p = [[TGLVoicePlayer alloc] init]; });
    return p;
}

+ (NSString *)keyForPeer:(TGLPeer *)peer messageID:(int32_t)messageID
{
    return [NSString stringWithFormat:@"%ld:%lld:%d", (long)peer.type, (long long)peer.peerID, (int)messageID];
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserver:self selector:@selector(interruption:) name:AVAudioSessionInterruptionNotification object:nil];
        [nc addObserver:self selector:@selector(routeChanged:) name:AVAudioSessionRouteChangeNotification object:nil];
        [nc addObserver:self selector:@selector(mediaReset:) name:AVAudioSessionMediaServicesWereResetNotification object:nil];
        [nc addObserver:self selector:@selector(enteredBackground:) name:UIApplicationDidEnterBackgroundNotification object:nil];
        [nc addObserver:self selector:@selector(memoryWarning:) name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
        [nc addObserver:self selector:@selector(proximityChanged:) name:UIDeviceProximityStateDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(chatChanged:) name:TGLChatsMessagesDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged:) name:TGLClientEnvironmentDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(worldChanged:) name:TGLClientLoggedOutNotification object:nil];
    }
    return self;
}

- (NSString *)currentKey { return _key; }

- (TGLVoiceState)stateForKey:(NSString *)key
{
    return (key && _key && [key isEqualToString:_key]) ? _state : TGLVoiceStateIdle;
}

- (int)currentPositionMs
{
    TGLPlayCtx *c = _ctx;
    int p = c ? c->baseMs + (int)((int64_t)c->playedFrames * 1000 / TGL_VOICE_RATE) : _posMs;
    int d = _box ? _box->durationMs : _durationMs;
    if (d > 0 && p > d) p = d;
    return p < 0 ? 0 : p;
}

- (float)fractionForKey:(NSString *)key
{
    int d = _box ? _box->durationMs : _durationMs;
    if (![self isCurrentKey:key] || d <= 0 || _state == TGLVoiceStateIdle) return 0;
    return (float)[self currentPositionMs] / (float)d;
}

- (NSTimeInterval)positionForKey:(NSString *)key
{
    if (![self isCurrentKey:key] || _state == TGLVoiceStateIdle) return 0;
    return [self currentPositionMs] / 1000.0;
}

- (BOOL)isCurrentKey:(NSString *)key { return key && _key && [key isEqualToString:_key]; }

- (void)postChange { [[NSNotificationCenter defaultCenter] postNotificationName:TGLVoicePlayerDidChangeNotification object:self]; }

/* ---- timer and proximity (main) ---- */

- (void)timerFired:(NSTimer *)t { [[NSNotificationCenter defaultCenter] postNotificationName:TGLVoicePlayerTickNotification object:self]; }

- (void)updateTimer
{
    BOOL want = (_state == TGLVoiceStateLoading || _state == TGLVoiceStatePlaying);
    if (want && !_timer) _timer = [NSTimer scheduledTimerWithTimeInterval:0.1 target:self selector:@selector(timerFired:) userInfo:nil repeats:YES];
    if (!want && _timer) { [_timer invalidate]; _timer = nil; }
}

/* The sensor is on only while something plays, and ALWAYS switched off by every way out (pause, stop, end, background). */
- (void)setProximity:(BOOL)on
{
    UIDevice *d = [UIDevice currentDevice];
    if (on == _proximityOn) return;
    _proximityOn = on;
    d.proximityMonitoringEnabled = on;
    _near = on && d.proximityState;
}

- (void)proximityChanged:(NSNotification *)n
{
    BOOL near = [UIDevice currentDevice].proximityState;
    if (!_proximityOn || near == _near) return;
    _near = near;
    if (_ctx) [self routeToReceiver:near];
}

- (void)routeToReceiver:(BOOL)near
{
    dispatch_async(TGLAudioQueue(), ^{
        AVAudioSession *s = [AVAudioSession sharedInstance];
        if (!_sessionActive || TGLAudioRouteIsExternal()) return;              /* headphones and the like are never overridden */
        [s setCategory:(near ? AVAudioSessionCategoryPlayAndRecord : AVAudioSessionCategoryPlayback) error:NULL];
    });
}

/* ---- ending a run (main) ---- */

/* Stops the output queue and gives the session back (queued on the audio queue, in order). Position is read BEFORE, by the caller. */
- (void)tearDownRun:(TGLPlayCtx *)c
{
    __sync_fetch_and_or(&c->flags, kPlayStopped);
    dispatch_async(TGLAudioQueue(), ^{
        if (c->queue) {
            AudioQueueStop(c->queue, true);
            AudioQueueDispose(c->queue, true);                 /* synchronous: no callback after this */
            c->queue = NULL;
        }
        if (c->counted) { c->counted = NO; _runs--; }
        [self deactivateSessionIfIdle];
    });
}

/* AUDIO QUEUE: only when no run is left (a newer run may already have started behind a stale one). */
- (void)deactivateSessionIfIdle
{
    AVAudioSession *s = [AVAudioSession sharedInstance];
    if (_runs > 0) return;
    if (_sessionActive) {
        [s setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:NULL];
        _sessionActive = NO;
    }
    if (_prevCategory) { [s setCategory:_prevCategory error:NULL]; _prevCategory = nil; }
}

- (void)pauseNow
{
    TGLPlayCtx *c = _ctx;
    if (_state != TGLVoiceStatePlaying) return;
    _posMs = [self currentPositionMs];
    _ctx = nil;
    _gen++;
    _state = TGLVoiceStatePaused;
    [self setProximity:NO];
    [self tearDownRun:c];
    [self updateTimer];
    [self postChange];
}

- (void)stop
{
    TGLPlayCtx *c = _ctx;
    BOOL had = _key != nil;
    _gen++;
    [[TGLImages sharedImages] cancelVoice:_fetch];
    _fetch = nil;
    _ctx = nil;
    _box = nil;
    _key = nil;
    _peer = nil;
    _message = nil;
    _state = TGLVoiceStateIdle;
    _posMs = 0;
    _durationMs = 0;
    _scrubbing = NO;
    _listenedSent = NO;
    [self setProximity:NO];
    if (c) [self tearDownRun:c];
    [self updateTimer];
    if (had) [self postChange];
}

- (void)stopForPeer:(TGLPeer *)peer
{
    if (_peer && peer && [_peer isEqual:peer]) [self stop];
}

- (void)failWithText:(NSString *)text
{
    [self stop];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLVoicePlayerFailedNotification object:self
                                                      userInfo:[NSDictionary dictionaryWithObject:text forKey:@"text"]];
}

/* ---- the button ---- */

- (void)toggleMessage:(TGLMessage *)m peer:(TGLPeer *)peer
{
    NSString *key;
    if (!m || !peer || !m.hasVoice || m.messageID <= 0) return;
    key = [TGLVoicePlayer keyForPeer:peer messageID:m.messageID];
    if ([self isCurrentKey:key]) {
        switch (_state) {
        case TGLVoiceStatePlaying: [self pauseNow]; return;
        case TGLVoiceStateLoading: [self stop]; return;             /* the second tap cancels the download */
        case TGLVoiceStatePaused:  if (!_scrubbing) [self resume]; return;
        default: break;
        }
    }
    [self stop];
    [[TGLVideoPlayer sharedPlayer] stop];                           /* one sound at a time */
    _key = [key copy];
    _peer = peer;
    _message = m;
    _durationMs = (int)m.voiceDuration * 1000;
    _posMs = 0;
    [self resume];
}

/* Plays from _posMs: with the decoder at hand at once, else after fetching and opening the file. */
- (void)resume
{
    NSUInteger gen;
    if (!_key) return;
    if (_box) { [self startRunAt:_posMs]; return; }
    _state = TGLVoiceStateLoading;
    gen = ++_gen;
    [self updateTimer];
    [self postChange];
    {
        __weak TGLVoicePlayer *weak = self;
        _fetch = [[TGLImages sharedImages] fetchVoicePeerType:_peer.type peerID:_peer.peerID messageID:_message.messageID
                                                   completion:^(NSData *ogg, TGLMediaStatus st) {
            TGLVoicePlayer *s = weak;
            if (!s || s->_gen != gen) return;
            s->_fetch = nil;
            if (!ogg) {
                [s failWithText:st == TGLMediaStatusNet ? NSLocalizedString(@"chat.voice.offline", nil) : NSLocalizedString(@"chat.voice.playfail", nil)];
                return;
            }
            [s openData:ogg generation:gen];
        }];
    }
}

/* Validates and indexes the file on the audio queue (CRC of every page: not on the main thread). */
- (void)openData:(NSData *)ogg generation:(NSUInteger)gen
{
    dispatch_async(TGLAudioQueue(), ^{
        TGLDecoderBox *b = [[TGLDecoderBox alloc] init];
        int rc = tgl_voice_dec_open((const uint8_t *)[ogg bytes], [ogg length], TGL_VOICE_RATE, &b->dec);
        if (rc == TGL_OK) b->durationMs = tgl_voice_dec_duration_ms(b->dec);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (gen != _gen) return;
            if (rc != TGL_OK) { [self failWithText:NSLocalizedString(@"chat.voice.playfail", nil)]; return; }
            _box = b;
            [self startRunAt:_posMs];
        });
    });
}

/* Starts the output queue at `ms`. Main thread; the work happens on the audio queue. */
- (void)startRunAt:(int)ms
{
    TGLDecoderBox *box = _box;
    NSUInteger gen = ++_gen;
    BOOL wantNear;
    if (!box) return;
    if (ms >= box->durationMs - 50) ms = 0;                     /* at the end: from the start again */
    _state = TGLVoiceStateLoading;                              /* until the queue really runs: the button shows the wait */
    [self setProximity:YES];
    wantNear = _near;
    [self updateTimer];
    [self postChange];
    dispatch_async(TGLAudioQueue(), ^{
        TGLPlayCtx *c = [[TGLPlayCtx alloc] init];
        BOOL ok = [self setUpRun:c box:box at:ms near:wantNear];
        dispatch_async(dispatch_get_main_queue(), ^{
            if (gen != _gen) {                                   /* stopped or replaced while it was starting */
                [self tearDownRun:c];
                return;
            }
            if (!ok) {
                [self tearDownRun:c];
                [self failWithText:NSLocalizedString(@"chat.voice.playfail", nil)];
                return;
            }
            _ctx = c;
            _state = TGLVoiceStatePlaying;
            _posMs = ms;
            if (!_listenedSent) {                               /* "listened": once, when the sound really starts */
                _listenedSent = YES;
                [[TGLChats sharedChats] voiceListenedForMessage:_message];
            }
            [self updateTimer];
            [self postChange];
        });
    });
}

/* AUDIO QUEUE: session, seek, output queue primed with audio, start. */
- (BOOL)setUpRun:(TGLPlayCtx *)c box:(TGLDecoderBox *)box at:(int)ms near:(BOOL)near
{
    AVAudioSession *s = [AVAudioSession sharedInstance];
    AudioStreamBasicDescription f;
    int i;
    if (!_prevCategory) _prevCategory = [s category];
    near = near && !TGLAudioRouteIsExternal();
    if (![s setCategory:(near ? AVAudioSessionCategoryPlayAndRecord : AVAudioSessionCategoryPlayback) error:NULL]) return NO;
    if (![s setActive:YES error:NULL]) return NO;
    _sessionActive = YES;
    c->counted = YES;
    _runs++;
    c->box = box;
    box->owner = c;
    c->baseMs = ms;
    tgl_voice_dec_seek_ms(box->dec, ms);
    memset(&f, 0, sizeof f);
    f.mSampleRate = TGL_VOICE_RATE;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    f.mChannelsPerFrame = 1;
    f.mBitsPerChannel = 16;
    f.mBytesPerFrame = 2;
    f.mFramesPerPacket = 1;
    f.mBytesPerPacket = 2;
    if (AudioQueueNewOutput(&f, TGLPlayOut, (__bridge void *)c, NULL, NULL, 0, &c->queue) != noErr) { c->queue = NULL; return NO; }
    for (i = 0; i < kPlayBufs; i++) {
        AudioQueueBufferRef b = NULL;
        if (AudioQueueAllocateBuffer(c->queue, kPlayFrames * 2, &b) != noErr || !b) return NO;
        TGLPlayRefill(c, b);                                     /* decodes and enqueues (or notes the end) */
    }
    if (AudioQueueStart(c->queue, NULL) != noErr) return NO;
    return YES;
}

/* The last buffer was played. Main thread. */
- (void)playFinishedCtx:(TGLPlayCtx *)c error:(BOOL)error
{
    if (c != _ctx) return;
    if (error) { [self failWithText:NSLocalizedString(@"chat.voice.playfail", nil)]; return; }
    [self stop];                                                 /* back to the start, decoder released */
}

/* ---- scrubbing ---- */

- (BOOL)beginScrubForKey:(NSString *)key
{
    if (![self isCurrentKey:key] || !_box || (_state != TGLVoiceStatePlaying && _state != TGLVoiceStatePaused)) return NO;
    _scrubWasPlaying = _state == TGLVoiceStatePlaying;
    if (_scrubWasPlaying) [self pauseNow];
    _scrubbing = YES;
    return YES;
}

- (void)scrubToFraction:(float)f
{
    if (!_scrubbing || !_box) return;
    f = f < 0 ? 0 : (f > 1 ? 1 : f);
    _posMs = (int)(f * _box->durationMs);
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLVoicePlayerTickNotification object:self];
}

- (void)endScrub
{
    if (!_scrubbing) return;
    _scrubbing = NO;
    if (_scrubWasPlaying) [self resume];
    else [self postChange];
}

/* ---- the world around ---- */

/* Audio session notifications may arrive on any thread: everything here runs on the main one. */
- (void)interruption:(NSNotification *)n
{
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self interruption:n]; }); return; }
    NSNumber *type = [[n userInfo] objectForKey:AVAudioSessionInterruptionTypeKey];
    if (type && [type unsignedIntegerValue] == AVAudioSessionInterruptionTypeBegan) [self interrupted];
}

/* A call, an alarm, another app: pause and keep the position. The user decides to go on; nothing resumes by itself. */
- (void)interrupted
{
    if (_state == TGLVoiceStatePlaying) [self pauseNow];
    else if (_state == TGLVoiceStateLoading) [self stop];
}

- (void)routeChanged:(NSNotification *)n
{
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self routeChanged:n]; }); return; }
    NSDictionary *u = [n userInfo];
    NSUInteger reason = [[u objectForKey:AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue];
    AVAudioSessionRouteDescription *prev = [u objectForKey:AVAudioSessionRouteChangePreviousRouteKey];
    BOOL wasExternal = NO;
    if (reason != AVAudioSessionRouteChangeReasonOldDeviceUnavailable) return;
    for (AVAudioSessionPortDescription *p in prev.outputs) {
        NSString *t = p.portType;
        if (![t isEqualToString:AVAudioSessionPortBuiltInSpeaker] && ![t isEqualToString:AVAudioSessionPortBuiltInReceiver]) wasExternal = YES;
    }
    if (wasExternal && _state == TGLVoiceStatePlaying) [self pauseNow];       /* headphones unplugged: never blast it out loud */
}

- (void)mediaReset:(NSNotification *)n
{
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self mediaReset:n]; }); return; }
    [self stop];
}

/* Not allowed to play in the background (there is no audio background mode): pause, keep the position. */
- (void)enteredBackground:(NSNotification *)n
{
    if (_state == TGLVoiceStatePlaying) [self pauseNow];
    else if (_state == TGLVoiceStateLoading) [self stop];
    [self setProximity:NO];
}

/* A paused message keeps its place but not its decoder: it is opened again (from the sealed cache) when the user continues. */
- (void)memoryWarning:(NSNotification *)n
{
    if (_state == TGLVoiceStatePaused && !_scrubbing) _box = nil;
}

- (void)chatChanged:(NSNotification *)n
{
    TGLPeer *open = [TGLChats sharedChats].openPeer;
    if (_peer && (!open || ![open isEqual:_peer]) && ![TGLSharedSession isShowingPeer:_peer]) [self stop];            /* left the chat, logged out, switched server */
}

- (void)worldChanged:(NSNotification *)n { [self stop]; }

@end
