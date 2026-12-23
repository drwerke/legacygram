/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLCallAudio.h"
#import "TGLAudio.h"
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#include "tgl_callaudio.h"
#include "tgl_resample.h"
#include "tgl_tone.h"

NSString *const TGLCallAudioDidChangeNotification = @"TGLCallAudioDidChange";

#define IO_MAX 4096               /* most frames a render or input callback may be asked for (the system uses 256 to 1024) */
#define FIFO_CAP 8192

/* Everything the callbacks touch: plain C, allocated once, never freed (the app has one call at a time and one device). */
typedef struct {
    AudioUnit unit;
    void *engine;                 /* tgl_callaudio *; NULL = produce silence, drop the microphone */
    int engine_rate, hw_rate;
    tgl_resampler *rs_in, *rs_out;
    int16_t mic[IO_MAX], conv[IO_MAX * 2], pull[IO_MAX], fifo[FIFO_CAP];
    int fifo_n;
    volatile int32_t frames_seen, nonzero_seen;
    int32_t ringback;             /* atomic */
    int tone_on;                  /* render callback only */
    tgl_tone tone;
} TGLCallIO;

static OSStatus TGLInputCallback(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts, UInt32 bus, UInt32 frames, AudioBufferList *unused)
{
    TGLCallIO *io = (TGLCallIO *)ref;
    AudioBufferList bl;
    void *engine = io->engine;
    OSStatus st;
    UInt32 i;
    if (frames > IO_MAX) return noErr;
    bl.mNumberBuffers = 1;
    bl.mBuffers[0].mNumberChannels = 1;
    bl.mBuffers[0].mDataByteSize = frames * 2;
    bl.mBuffers[0].mData = io->mic;
    st = AudioUnitRender(io->unit, flags, ts, 1, frames, &bl);
    if (st != noErr || !engine) return st;
    if (io->frames_seen < 0x7fffff00) io->frames_seen += (int32_t)frames;
    if (!io->nonzero_seen) for (i = 0; i < frames; i++) if (io->mic[i]) { io->nonzero_seen = 1; break; }
    if (io->rs_in) {
        int n = tgl_resampler_process(io->rs_in, io->mic, (int)frames, io->conv, IO_MAX * 2);
        if (n > 0) tgl_callaudio_capture((tgl_callaudio *)engine, io->conv, n);
    } else {
        tgl_callaudio_capture((tgl_callaudio *)engine, io->mic, (int)frames);
    }
    return noErr;
}

static OSStatus TGLRenderCallback(void *ref, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *ts, UInt32 bus, UInt32 frames, AudioBufferList *bl)
{
    TGLCallIO *io = (TGLCallIO *)ref;
    int16_t *out = (int16_t *)bl->mBuffers[0].mData;
    void *engine = io->engine;
    if (!engine || !out || frames > IO_MAX) {
        if (out) memset(out, 0, bl->mBuffers[0].mDataByteSize);
        if (flags) *flags |= kAudioUnitRenderAction_OutputIsSilence;
        return noErr;
    }
    if (__atomic_load_n(&io->ringback, __ATOMIC_ACQUIRE)) {         /* nobody has answered: there is no voice to play yet */
        if (!io->tone_on || io->tone.rate != io->hw_rate) { tgl_tone_init(&io->tone, io->hw_rate); io->tone_on = 1; }
        tgl_tone_render(&io->tone, out, (int)frames);
        return noErr;
    }
    io->tone_on = 0;
    if (!io->rs_out) {
        tgl_callaudio_render((tgl_callaudio *)engine, out, (int)frames);
    } else {                                                        /* pull 10 ms chunks of engine audio until a whole callback is there */
        int chunk = io->engine_rate / 100, guard = 0;
        while (io->fifo_n < (int)frames && guard++ < 64) {
            int n;
            tgl_callaudio_render((tgl_callaudio *)engine, io->pull, chunk);
            n = tgl_resampler_process(io->rs_out, io->pull, chunk, io->fifo + io->fifo_n, FIFO_CAP - io->fifo_n);
            if (n <= 0) break;
            io->fifo_n += n;
        }
        if (io->fifo_n >= (int)frames) {
            memcpy(out, io->fifo, frames * 2);
            io->fifo_n -= (int)frames;
            memmove(io->fifo, io->fifo + frames, (size_t)io->fifo_n * 2);
        } else {
            memset(out, 0, frames * 2);
        }
    }
    return noErr;
}

@implementation TGLCallAudio {
    TGLCallIO *_io;
    BOOL _running, _interrupted;               /* audio queue */
    BOOL _speaker;                             /* any thread: read on the audio queue, set under it */
    BOOL _external;
}

+ (TGLCallAudio *)shared
{
    static TGLCallAudio *a;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ a = [[TGLCallAudio alloc] init]; });
    return a;
}

- (id)init
{
    self = [super init];
    if (self) {
        _io = (TGLCallIO *)calloc(1, sizeof(TGLCallIO));
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(interruption:) name:AVAudioSessionInterruptionNotification object:nil];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(routeChanged:) name:AVAudioSessionRouteChangeNotification object:nil];
    }
    return self;
}

- (BOOL)running { return _running; }
- (BOOL)externalRoute { return _external; }
- (BOOL)speakerOn { return _speaker; }
- (BOOL)inputLooksDead
{
    TGLCallIO *io = _io;
    return _running && io->hw_rate > 0 && io->frames_seen > io->hw_rate * 3 && !io->nonzero_seen;
}

- (void)post:(TGLCallAudioEvent)e
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLCallAudioDidChangeNotification object:self
                                                          userInfo:[NSDictionary dictionaryWithObject:[NSNumber numberWithInteger:e] forKey:@"event"]];
    });
}

/* ---- the session (audio queue) ---- */

- (void)configureSession
{
    AVAudioSession *s = [AVAudioSession sharedInstance];
    NSError *e = nil;
    if ([s respondsToSelector:@selector(setCategory:withOptions:error:)])
        [s setCategory:AVAudioSessionCategoryPlayAndRecord withOptions:AVAudioSessionCategoryOptionAllowBluetooth error:&e];
    else
        [s setCategory:AVAudioSessionCategoryPlayAndRecord error:&e];
    if ([s respondsToSelector:@selector(setMode:error:)]) [s setMode:AVAudioSessionModeVoiceChat error:&e];   /* echo cancellation tuning, receiver by default */
    if ([s respondsToSelector:@selector(setPreferredSampleRate:error:)]) [s setPreferredSampleRate:16000 error:&e];
    [s setPreferredIOBufferDuration:0.02 error:&e];
    [s setActive:YES error:&e];
    [self applySpeaker];
    _external = TGLAudioRouteIsExternal();
}

- (void)applySpeaker
{
    AVAudioSession *s = [AVAudioSession sharedInstance];
    NSError *e = nil;
    BOOL loud = _speaker;
    if (![s respondsToSelector:@selector(overrideOutputAudioPort:error:)]) return;
    if (!TGLAudioHasEarpiece()) {
        /* Nothing to choose here, but the route must be said: left alone, voice chat mode looks for an earpiece that is not there.
         * The override also beats headphones, so it is lifted first to see whether any are connected. */
        [s overrideOutputAudioPort:AVAudioSessionPortOverrideNone error:&e];
        loud = !TGLAudioRouteIsExternal();
    }
    [s overrideOutputAudioPort:loud ? AVAudioSessionPortOverrideSpeaker : AVAudioSessionPortOverrideNone error:&e];
}

- (void)setSpeakerOn:(BOOL)on
{
    dispatch_async(TGLAudioQueue(), ^{
        _speaker = on;
        if (_running) [self applySpeaker];
        _external = TGLAudioRouteIsExternal();
    });
    _speaker = on;                              /* the getter answers at once; the route follows on the queue */
}

/* ---- the unit (audio queue) ---- */

- (void)disposeUnit
{
    TGLCallIO *io = _io;
    if (io->unit) {
        AudioOutputUnitStop(io->unit);
        AudioUnitUninitialize(io->unit);
        AudioComponentInstanceDispose(io->unit);
        io->unit = NULL;
    }
    if (io->rs_in) { tgl_resampler_free(io->rs_in); io->rs_in = NULL; }
    if (io->rs_out) { tgl_resampler_free(io->rs_out); io->rs_out = NULL; }
    io->fifo_n = 0;
}

- (BOOL)buildUnit
{
    TGLCallIO *io = _io;
    AudioComponentDescription d;
    AudioComponent comp;
    AudioStreamBasicDescription f;
    AURenderCallbackStruct cb;
    UInt32 one = 1;
    static const Float64 tries[] = { 16000, 48000, 44100, 8000 };
    Float64 rate = 0;
    size_t i;
    [self disposeUnit];
    memset(&d, 0, sizeof d);
    d.componentType = kAudioUnitType_Output;
    d.componentSubType = kAudioUnitSubType_VoiceProcessingIO;               /* since iOS 3: echo cancellation, noise suppression, gain control */
    d.componentManufacturer = kAudioUnitManufacturer_Apple;
    comp = AudioComponentFindNext(NULL, &d);
    if (!comp) { d.componentSubType = kAudioUnitSubType_RemoteIO; comp = AudioComponentFindNext(NULL, &d); }
    if (!comp || AudioComponentInstanceNew(comp, &io->unit) != noErr) { io->unit = NULL; return NO; }
    AudioUnitSetProperty(io->unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &one, sizeof one);
    AudioUnitSetProperty(io->unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &one, sizeof one);
    memset(&f, 0, sizeof f);
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    f.mChannelsPerFrame = 1; f.mBitsPerChannel = 16; f.mBytesPerFrame = 2; f.mFramesPerPacket = 1; f.mBytesPerPacket = 2;
    for (i = 0; i < sizeof tries / sizeof tries[0] && rate == 0; i++) {
        f.mSampleRate = tries[i];
        if (AudioUnitSetProperty(io->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &f, sizeof f) == noErr &&
            AudioUnitSetProperty(io->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) == noErr)
            rate = tries[i];
    }
    if (rate == 0) {                                                        /* whatever the hardware side says */
        UInt32 sz = sizeof f;
        AudioStreamBasicDescription hw;
        if (AudioUnitGetProperty(io->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &hw, &sz) == noErr && hw.mSampleRate >= 8000 && hw.mSampleRate <= 48000) {
            f.mSampleRate = hw.mSampleRate;
            if (AudioUnitSetProperty(io->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &f, sizeof f) == noErr &&
                AudioUnitSetProperty(io->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) == noErr)
                rate = hw.mSampleRate;
        }
    }
    if (rate == 0) { [self disposeUnit]; return NO; }
    io->hw_rate = (int)rate;
    if (io->hw_rate != io->engine_rate) {
        io->rs_in = tgl_resampler_new(io->hw_rate, io->engine_rate);
        io->rs_out = tgl_resampler_new(io->engine_rate, io->hw_rate);
        if (!io->rs_in || !io->rs_out) { [self disposeUnit]; return NO; }
    }
    memset(&cb, 0, sizeof cb);
    cb.inputProc = TGLInputCallback; cb.inputProcRefCon = io;
    AudioUnitSetProperty(io->unit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, &cb, sizeof cb);
    cb.inputProc = TGLRenderCallback;
    AudioUnitSetProperty(io->unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
    if (AudioUnitInitialize(io->unit) != noErr) { [self disposeUnit]; return NO; }
    if (AudioOutputUnitStart(io->unit) != noErr) { [self disposeUnit]; return NO; }
    return YES;
}

- (void)startOnQueue
{
    TGLCallIO *io = _io;
    io->frames_seen = 0; io->nonzero_seen = 0;
    [self configureSession];
    if ([self buildUnit]) { _running = YES; _interrupted = NO; }
    else { _running = NO; [self post:TGLCallAudioEventFailed]; }
    if (_running && !TGLAudioHasEarpiece()) [self applySpeaker];       /* starting the unit may have moved the route */
}

- (void)startWithEngine:(void *)engine rate:(int)rate
{
    dispatch_async(TGLAudioQueue(), ^{
        TGLCallIO *io = _io;
        if (_running && io->engine == engine) return;
        [self disposeUnit];
        io->engine = engine; io->engine_rate = rate;
        [self startOnQueue];
    });
}

- (void)setRingback:(BOOL)on { __atomic_store_n(&_io->ringback, on ? 1 : 0, __ATOMIC_RELEASE); }

- (void)teardownOnQueue
{
    TGLCallIO *io = _io;
    [self setRingback:NO];
    io->engine = NULL;                                    /* the callbacks go quiet first */
    [self disposeUnit];
    if (_running || _interrupted) {
        AVAudioSession *s = [AVAudioSession sharedInstance];
        NSError *e = nil;
        if ([s respondsToSelector:@selector(setActive:withOptions:error:)])
            [s setActive:NO withOptions:AVAudioSessionSetActiveOptionNotifyOthersOnDeactivation error:&e];
        else [s setActive:NO error:&e];
    }
    _running = NO; _interrupted = NO; _speaker = NO;
}

- (void)stop { dispatch_async(TGLAudioQueue(), ^{ [self teardownOnQueue]; }); }
- (void)stopAndWait { dispatch_sync(TGLAudioQueue(), ^{ [self teardownOnQueue]; }); }

- (void)resume
{
    dispatch_async(TGLAudioQueue(), ^{
        if (!_interrupted || !_io->engine) return;
        [self startOnQueue];
    });
}

/* ---- notifications (main thread) ---- */

- (void)interruption:(NSNotification *)n
{
    NSUInteger type = [[[n userInfo] objectForKey:AVAudioSessionInterruptionTypeKey] unsignedIntegerValue];
    NSUInteger opts = [[[n userInfo] objectForKey:AVAudioSessionInterruptionOptionKey] unsignedIntegerValue];
    if (type == AVAudioSessionInterruptionTypeBegan) {
        dispatch_async(TGLAudioQueue(), ^{
            if (!_running) return;
            [self disposeUnit];
            _running = NO; _interrupted = YES;
        });
        [self post:TGLCallAudioEventInterruptionBegan];
    } else {
        [self post:(opts & AVAudioSessionInterruptionOptionShouldResume) ? TGLCallAudioEventInterruptionEndedResume : TGLCallAudioEventInterruptionEndedNoResume];
    }
}

- (void)routeChanged:(NSNotification *)n
{
    NSUInteger reason = [[[n userInfo] objectForKey:AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue];
    if (reason != AVAudioSessionRouteChangeReasonNewDeviceAvailable && reason != AVAudioSessionRouteChangeReasonOldDeviceUnavailable) return;
    dispatch_async(TGLAudioQueue(), ^{
        TGLCallIO *io = _io;
        if (!_running || !io->engine) return;
        _external = TGLAudioRouteIsExternal();
        [self applySpeaker];
        [self buildUnit];                                  /* the hardware rate may have changed (Bluetooth: 8 or 16 kHz) */
        _running = io->unit != NULL;
        [self post:_running ? TGLCallAudioEventRouteChanged : TGLCallAudioEventFailed];
    });
}

@end
