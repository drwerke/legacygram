/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLVoiceRecorder.m. See the header for the threading and privacy rules. */
#import "TGLVoiceRecorder.h"
#import "TGLAudio.h"
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <UIKit/UIKit.h>
#import <objc/message.h>
#include "tgl_voice.h"

#define kBufCount 3
#define kBufFrames 1600                 /* 100 ms per buffer: 10 callbacks a second */
#define kMaxOutstanding 80              /* chunks waiting for the encoder: 8 s; it is far faster than real time, this only bounds memory */
#define kMinMs 1000                     /* shorter than this is not sent */
enum { kFlagNoReenqueue = 1, kFlagDiscard = 2, kFlagLimit = 4 };

/* Everything one recording owns. Created on the main thread; the fields marked "queue" belong to TGLAudioQueue(); the counters are
 * atomic and read by the main thread. The audio callback holds it through the userData pointer, which stays valid because the
 * teardown block (which retains it) disposes the queue, synchronously, before the object can go away. */
@interface TGLRecCtx : NSObject {
@public
    AudioQueueRef queue;                      /* queue */
    tgl_voice_enc *enc;                       /* queue */
    volatile int32_t outstanding, samples, level, flags;
    BOOL sessionActive, catChanged;           /* queue */
    NSString *prevCategory;                   /* queue */
}
@end
@implementation TGLRecCtx
- (void)dealloc { if (enc) tgl_voice_enc_free(enc); }       /* never reached with a live encoder in normal use; keeps the audio wiped */
@end

/* AUDIO THREAD: copies the samples and hands them over; no encoding, no locks, no Objective-C messaging beyond the block. */
static void TGLRecInput(void *ud, AudioQueueRef aq, AudioQueueBufferRef buf, const AudioTimeStamp *t, UInt32 npk,
                        const AudioStreamPacketDescription *d)
{
    @autoreleasepool {
        TGLRecCtx *c = (__bridge TGLRecCtx *)ud;
        UInt32 bytes = buf->mAudioDataByteSize;
        if (bytes >= 2 && !(c->flags & kFlagDiscard)) {
            if (__sync_add_and_fetch(&c->outstanding, 1) > kMaxOutstanding) {
                __sync_sub_and_fetch(&c->outstanding, 1);               /* the encoder is stuck: drop this chunk rather than grow */
            } else {
                void *copy = malloc(bytes);
                if (copy) {
                    memcpy(copy, buf->mAudioData, bytes);
                    __sync_add_and_fetch(&c->samples, (int32_t)(bytes / 2));
                    dispatch_async(TGLAudioQueue(), ^{
                        if (c->enc && !(c->flags & kFlagDiscard)) {
                            int rc = tgl_voice_enc_feed(c->enc, (const int16_t *)copy, bytes / 2);
                            c->level = tgl_voice_enc_peak(c->enc);
                            if (rc == TGL_VOICE_ERR_LIMIT) __sync_fetch_and_or(&c->flags, kFlagLimit);
                        }
                        memset(copy, 0, bytes);
                        free(copy);
                        __sync_sub_and_fetch(&c->outstanding, 1);
                    });
                } else {
                    __sync_sub_and_fetch(&c->outstanding, 1);
                }
            }
        }
        if (!(c->flags & kFlagNoReenqueue)) AudioQueueEnqueueBuffer(aq, buf, 0, NULL);
    }
}

typedef NS_ENUM(NSInteger, TGLRecState) { TGLRecIdle = 0, TGLRecAsking, TGLRecSettingUp, TGLRecRecording, TGLRecStopping };

@implementation TGLVoiceRecorder {
    TGLRecState _state;
    TGLRecCtx *_ctx;
    NSUInteger _gen;
    __weak id<TGLVoiceRecorderDelegate> _delegate;
}
@synthesize delegate = _delegate;

+ (TGLVoiceRecorder *)sharedRecorder
{
    static TGLVoiceRecorder *r;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ r = [[TGLVoiceRecorder alloc] init]; });
    return r;
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserver:self selector:@selector(interrupted:) name:AVAudioSessionInterruptionNotification object:nil];
        [nc addObserver:self selector:@selector(interrupted:) name:AVAudioSessionMediaServicesWereResetNotification object:nil];
        [nc addObserver:self selector:@selector(interrupted:) name:UIApplicationWillResignActiveNotification object:nil];
        [nc addObserver:self selector:@selector(interrupted:) name:UIApplicationDidEnterBackgroundNotification object:nil];
    }
    return self;
}

- (BOOL)busy { return _state != TGLRecIdle; }
- (NSInteger)elapsedMs { return _ctx ? _ctx->samples / (TGL_VOICE_RATE / 1000) : 0; }
- (float)level { return _ctx ? MIN(_ctx->level / 16384.0f, 1.0f) : 0; }
- (BOOL)limitReached { return _ctx && (_ctx->flags & kFlagLimit); }

/* A call, the lock button, another app, the home button, a reset of the audio server: the recording is thrown away. Never keep
 * the microphone open when the app may not be in front. */
- (void)interrupted:(NSNotification *)n
{
    if (![NSThread isMainThread]) { dispatch_async(dispatch_get_main_queue(), ^{ [self interrupted:n]; }); return; }
    if ([[n name] isEqualToString:AVAudioSessionInterruptionNotification]) {
        NSNumber *type = [[n userInfo] objectForKey:AVAudioSessionInterruptionTypeKey];
        if (type && [type unsignedIntegerValue] != AVAudioSessionInterruptionTypeBegan) return;
    }
    /* While the system's own permission question is on screen the app may report that it resigned active: that is not a reason to
     * give up (the answer arrives later, and permission: checks that the app is really in front before opening anything). */
    if (_state != TGLRecIdle && _state != TGLRecAsking) [self cancelWithReason:TGLVoiceEndInterrupted];
}

- (void)endNow:(TGLVoiceRecorderEnd)reason
{
    id<TGLVoiceRecorderDelegate> d = _delegate;
    _state = TGLRecIdle;
    _ctx = nil;
    _gen++;
    [d voiceRecorder:self didEndWithReason:reason];
}

- (BOOL)start
{
    id session;
    SEL sel;
    NSUInteger gen;
    if (_state != TGLRecIdle) return NO;
    _state = TGLRecAsking;
    _ctx = [[TGLRecCtx alloc] init];
    gen = ++_gen;
    /* iOS 7 and later have a permission question of their own (asked through the runtime: not in the iOS 6 SDK). On iOS 6 the
     * system asks when the queue starts, and an unanswered or refused question gives silence, which the user hears about. */
    session = [AVAudioSession sharedInstance];
    sel = NSSelectorFromString(@"requestRecordPermission:");
    if ([session respondsToSelector:sel]) {
        void (^cb)(BOOL) = ^(BOOL granted) {
            dispatch_async(dispatch_get_main_queue(), ^{ [self permission:granted generation:gen]; });
        };
        ((void (*)(id, SEL, void (^)(BOOL)))objc_msgSend)(session, sel, cb);
    } else {
        dispatch_async(dispatch_get_main_queue(), ^{ [self permission:YES generation:gen]; });
    }
    return YES;
}

- (void)permission:(BOOL)granted generation:(NSUInteger)gen
{
    TGLRecCtx *c = _ctx;
    if (gen != _gen || _state != TGLRecAsking || !c) return;           /* released or cancelled meanwhile */
    if (!granted) { [self endNow:TGLVoiceEndDenied]; return; }
    if ([UIApplication sharedApplication].applicationState != UIApplicationStateActive) { [self endNow:TGLVoiceEndInterrupted]; return; }
    _state = TGLRecSettingUp;
    dispatch_async(TGLAudioQueue(), ^{
        TGLVoiceRecorderEnd reason = TGLVoiceEndFailed;
        BOOL ok = [self setUp:c reason:&reason];
        dispatch_async(dispatch_get_main_queue(), ^{ [self setupDone:c ok:ok reason:reason generation:gen]; });
    });
}

/* AUDIO QUEUE: session, input queue, encoder. On failure the caller tears down (which gives the session back). */
- (BOOL)setUp:(TGLRecCtx *)c reason:(TGLVoiceRecorderEnd *)reason
{
    AVAudioSession *s = [AVAudioSession sharedInstance];
    AudioStreamBasicDescription f;
    int i;
    c->prevCategory = [s category];
    if (![s setCategory:AVAudioSessionCategoryRecord error:NULL]) return NO;
    c->catChanged = YES;
    if (![s setActive:YES error:NULL]) return NO;
    c->sessionActive = YES;
    if (!s.inputAvailable) { *reason = TGLVoiceEndNoMicrophone; return NO; }       /* only meaningful once the category is set */
    memset(&f, 0, sizeof f);
    f.mSampleRate = TGL_VOICE_RATE;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    f.mChannelsPerFrame = 1;
    f.mBitsPerChannel = 16;
    f.mBytesPerFrame = 2;
    f.mFramesPerPacket = 1;
    f.mBytesPerPacket = 2;
    c->enc = tgl_voice_enc_new(0, 0);
    if (!c->enc) return NO;
    if (AudioQueueNewInput(&f, TGLRecInput, (__bridge void *)c, NULL, NULL, 0, &c->queue) != noErr) { c->queue = NULL; return NO; }
    for (i = 0; i < kBufCount; i++) {
        AudioQueueBufferRef b = NULL;
        if (AudioQueueAllocateBuffer(c->queue, kBufFrames * 2, &b) != noErr || !b) return NO;
        if (AudioQueueEnqueueBuffer(c->queue, b, 0, NULL) != noErr) return NO;
    }
    if (AudioQueueStart(c->queue, NULL) != noErr) return NO;
    return YES;
}

- (void)setupDone:(TGLRecCtx *)c ok:(BOOL)ok reason:(TGLVoiceRecorderEnd)reason generation:(NSUInteger)gen
{
    id<TGLVoiceRecorderDelegate> d = _delegate;
    if (c != _ctx || gen != _gen || _state != TGLRecSettingUp) return;       /* a stop was already queued behind the setup */
    if (!ok) {
        [self stopContext:c deliver:NO reason:reason];
        return;
    }
    _state = TGLRecRecording;
    [d voiceRecorderDidStart:self];
}

- (void)finish
{
    TGLRecCtx *c = _ctx;
    if (_state == TGLRecAsking) { [self endNow:TGLVoiceEndCancelled]; return; }       /* nothing was opened yet */
    if (_state == TGLRecSettingUp || _state == TGLRecRecording) [self stopContext:c deliver:YES reason:TGLVoiceEndDone];
}

- (void)cancelWithReason:(TGLVoiceRecorderEnd)reason
{
    TGLRecCtx *c = _ctx;
    if (_state == TGLRecAsking) { [self endNow:reason]; return; }
    if (_state == TGLRecSettingUp || _state == TGLRecRecording) [self stopContext:c deliver:NO reason:reason];
}

/* MAIN: asks the audio queue to close everything, in order behind whatever it was doing (a setup in flight finishes first). */
- (void)stopContext:(TGLRecCtx *)c deliver:(BOOL)deliver reason:(TGLVoiceRecorderEnd)reason
{
    NSUInteger gen = _gen;
    _state = TGLRecStopping;
    dispatch_async(TGLAudioQueue(), ^{
        if (!deliver) __sync_fetch_and_or(&c->flags, kFlagDiscard);
        __sync_fetch_and_or(&c->flags, kFlagNoReenqueue);
        if (c->queue) {
            AudioQueueStop(c->queue, deliver ? false : true);       /* drains the half-filled buffer when the audio is wanted */
            AudioQueueDispose(c->queue, true);                      /* synchronous: no callback runs after this returns */
            c->queue = NULL;
        }
        /* The last chunks of the callback were queued behind this block: finish after them. */
        dispatch_async(TGLAudioQueue(), ^{ [self closeContext:c deliver:deliver reason:reason generation:gen]; });
    });
}

/* AUDIO QUEUE: encoder finished, session given back. */
- (void)closeContext:(TGLRecCtx *)c deliver:(BOOL)deliver reason:(TGLVoiceRecorderEnd)reason generation:(NSUInteger)gen
{
    NSMutableData *out = nil;
    NSData *wave = nil;
    NSInteger ms = 0;
    TGLVoiceRecorderEnd end = reason;
    if (c->enc) {
        if (deliver) {
            tgl_voice_info info;
            int rc = tgl_voice_enc_finish(c->enc, &info);
            if (rc == TGL_OK && info.duration_ms >= kMinMs) {
                uint8_t *data = NULL;
                size_t len = 0;
                if (tgl_voice_enc_take(c->enc, &data, &len) == TGL_OK && data) {
                    out = [NSMutableData dataWithBytesNoCopy:data length:len freeWhenDone:YES];
                    wave = [NSData dataWithBytes:info.waveform length:TGL_VOICE_WAVE_BYTES];
                    ms = info.duration_ms;
                    end = TGLVoiceEndDone;
                } else {
                    end = TGLVoiceEndFailed;
                }
            } else {
                end = (rc == TGL_OK || rc == TGL_VOICE_ERR_EMPTY) ? TGLVoiceEndTooShort : TGLVoiceEndFailed;
            }
        }
        tgl_voice_enc_free(c->enc);                                 /* wipes whatever audio it still holds */
        c->enc = NULL;
    }
    /* Give the session back: others (music) are told they may resume, and the category we found is restored. */
    {
        AVAudioSession *s = [AVAudioSession sharedInstance];
        if (c->sessionActive) {
            [s setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:NULL];
            c->sessionActive = NO;
        }
        if (c->catChanged && c->prevCategory) [s setCategory:c->prevCategory error:NULL];
        c->catChanged = NO;
    }
    dispatch_async(dispatch_get_main_queue(), ^{ [self ended:c reason:end data:out durationMs:ms waveform:wave generation:gen]; });
}

- (void)ended:(TGLRecCtx *)c reason:(TGLVoiceRecorderEnd)reason data:(NSMutableData *)data durationMs:(NSInteger)ms waveform:(NSData *)wave
   generation:(NSUInteger)gen
{
    id<TGLVoiceRecorderDelegate> d = _delegate;
    if (c != _ctx || gen != _gen) {                                 /* cannot happen; never deliver a file nobody asked for */
        if ([data length]) memset([data mutableBytes], 0, [data length]);
        return;
    }
    _state = TGLRecIdle;
    _ctx = nil;
    _gen++;
    if (reason == TGLVoiceEndDone && data) {
        if (d) [d voiceRecorder:self didFinishWithData:data durationMs:ms waveform:wave];
        else memset([data mutableBytes], 0, [data length]);
    } else {
        if ([data length]) memset([data mutableBytes], 0, [data length]);
        [d voiceRecorder:self didEndWithReason:reason];
    }
}
@end
