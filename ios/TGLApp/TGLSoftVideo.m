/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLSoftVideo.h"
#import "TGLAudio.h"
#import "TGLDiagnostics.h"
#import <AudioToolbox/AudioToolbox.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>
#include "tgl_common.h"

enum {
    kQueued = 4,                    /* decoded pictures waiting to be shown (fewer after a memory warning) */
    kAudioBuffers = 3, kAudioPackets = 24, kAudioBytes = 2 * TGL_MP4_MAX_ASAMPLE
};

/* ---- sound --------------------------------------------------------------------------------------------- */

/* One run of an Audio Queue, from one position to the end or until it is thrown away (every seek makes a new one, so a late
 * callback can never meet the wrong queue). Everything but -positionMs runs on TGLAudioQueue(). */
@interface TGLSoftSound : NSObject {
@public
    AudioQueueRef _queue;
    NSData *_data;
    const tgl_mp4_sample *_packets;
    int _count, _next, _inFlight;
    double _rate, _startMs;
    BOOL _dead, _paused;
}
@end

static void TGLSoftFill(TGLSoftSound *s, AudioQueueBufferRef buf);

static void TGLSoftOutput(void *ctx, AudioQueueRef q, AudioQueueBufferRef buf)
{
    TGLSoftSound *s = (__bridge TGLSoftSound *)ctx;       /* alive: disposing of the queue waits for this to return */
    dispatch_async(TGLAudioQueue(), ^{
        if (s->_dead) return;
        s->_inFlight--;
        TGLSoftFill(s, buf);
    });
}

static void TGLSoftFill(TGLSoftSound *s, AudioQueueBufferRef buf)
{
    AudioStreamPacketDescription d[kAudioPackets];
    const uint8_t *file = [s->_data bytes];
    UInt32 n = 0, used = 0;
    while (n < kAudioPackets && s->_next < s->_count) {
        const tgl_mp4_sample *p = &s->_packets[s->_next];
        if (p->size > buf->mAudioDataBytesCapacity - used) break;
        memcpy((uint8_t *)buf->mAudioData + used, file + p->off, p->size);
        d[n].mStartOffset = used;
        d[n].mDataByteSize = p->size;
        d[n].mVariableFramesInPacket = 0;
        used += p->size;
        n++;
        s->_next++;
    }
    if (!n) return;
    buf->mAudioDataByteSize = used;
    if (AudioQueueEnqueueBuffer(s->_queue, buf, n, d) == noErr) s->_inFlight++;
}

@implementation TGLSoftSound

- (BOOL)openWithMovie:(const tgl_mp4_movie *)m data:(NSData *)data from:(double)ms
{
    AudioStreamBasicDescription f;
    AudioQueueBufferRef b;
    AudioQueueRef q = NULL;
    int i;
    memset(&f, 0, sizeof f);
    f.mFormatID = kAudioFormatMPEG4AAC;
    f.mSampleRate = m->audio_rate;
    f.mChannelsPerFrame = (UInt32)m->audio_channels;
    f.mFramesPerPacket = 1024;
    _data = data;
    _packets = m->a;
    _count = m->na;
    _next = tgl_mp4_audio_at(m, (int64_t)ms);
    _rate = f.mSampleRate;
    if (_next >= _count) return NO;
    _startMs = m->a[_next].pts_ms;
    if (AudioQueueNewOutput(&f, TGLSoftOutput, (__bridge void *)self, NULL, NULL, 0, &q) != noErr) return NO;
    (void)AudioQueueSetProperty(q, kAudioQueueProperty_MagicCookie, m->esds, (UInt32)m->nesds);
    @synchronized (self) { _queue = q; }
    for (i = 0; i < kAudioBuffers; i++) {
        if (AudioQueueAllocateBuffer(q, kAudioBytes, &b) != noErr) break;
        TGLSoftFill(self, b);
    }
    if (!_inFlight || AudioQueueStart(q, NULL) != noErr) { [self close]; return NO; }
    return YES;
}

- (void)close
{
    AudioQueueRef q;
    _dead = YES;
    @synchronized (self) { q = _queue; _queue = NULL; }
    if (q) AudioQueueDispose(q, true);                  /* stops at once and frees the buffers */
}

- (double)positionMs
{
    AudioTimeStamp t;
    @synchronized (self) {
        if (!_queue || AudioQueueGetCurrentTime(_queue, NULL, &t, NULL) != noErr ||
            !(t.mFlags & kAudioTimeStampSampleTimeValid) || t.mSampleTime <= 0)
            return -1;
        return _startMs + t.mSampleTime * 1000.0 / _rate;
    }
}

@end

/* ---- the player ---------------------------------------------------------------------------------------- */

@implementation TGLSoftVideo {
    NSData *_data;
    tgl_mp4_movie _movie;
    int _maxMbs;
    NSHashTable *_views;
    CADisplayLink *_link;

    NSCondition *_lock;                  /* guards everything from here to _shown */
    tgl_swframe *_ring[kQueued];
    int _head, _queued, _cap;
    double _baseMs, _baseHost;           /* the clock: position _baseMs at host time _baseHost, moving when _running */
    BOOL _running, _quit, _decodeDone, _broken;
    double _seekMs;                      /* < 0: none */
    unsigned _decoded, _skipped;
    double _decodeSeconds;

    tgl_swframe *_shown;                 /* main thread */
    BOOL _hasShown, _wantPicture, _announced, _endSent, _stopped;

    TGLSoftSound *_sound;                /* audio queue only */
    TGLSoftSound *_clockSound;           /* guarded by @synchronized(self): the run the clock follows */
    unsigned _soundSeq;                  /* guarded by @synchronized(self): only the newest request acts */
    BOOL _soundWanted;                   /* main thread: a run was asked for and not dropped since */
    BOOL _soundOver;                     /* guarded by @synchronized(self) */
    double _soundAskedHost;              /* main thread */
}

- (id)initWithData:(NSData *)file device:(tgl_vdev)device
{
    tgl_mp4_info info;
    int i;
    self = [super init];
    if (!self || !file) return nil;
    if (tgl_mp4_probe([file bytes], [file length], &info) != TGL_OK) return nil;
    if (!tgl_soft_ok(&info, device, 100, 0)) return nil;     /* the picture size alone rules it out: no tables to build */
    if (tgl_mp4_movie_open([file bytes], [file length], &_movie) != TGL_OK) return nil;
    if (!tgl_soft_movie_ok(&info, &_movie, device)) return nil;
    _data = file;
    _maxMbs = tgl_soft_caps(device).max_mbs;
    _lock = [[NSCondition alloc] init];
    _views = [NSHashTable weakObjectsHashTable];
    _cap = kQueued;
    _seekMs = -1;
    _wantPicture = YES;
    for (i = 0; i < kQueued; i++)
        if (!(_ring[i] = tgl_swframe_new())) return nil;
    if (!(_shown = tgl_swframe_new())) return nil;
    return self;
}

- (void)dealloc
{
    int i;
    for (i = 0; i < kQueued; i++) tgl_swframe_free(_ring[i]);
    tgl_swframe_free(_shown);
    tgl_mp4_movie_free(&_movie);
}

- (void)start
{
    if (_link || _stopped) return;
    [NSThread detachNewThreadSelector:@selector(decodeThread) toTarget:self withObject:nil];
    _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(step:)];
    [_link addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];      /* goes on while the chat scrolls */
}

- (double)clockLocked { return _running ? _baseMs + (CACurrentMediaTime() - _baseHost) * 1000.0 : _baseMs; }

/* ---- the decoding thread ---- */

- (void)decodeThread
{
    tgl_swdec *dec;
    tgl_swframe *spare = tgl_swframe_new();
    const uint8_t *file = [_data bytes];
    int next = 0, pace = TGL_PACE_ALL, errors = 0, got = 0, i;
    int64_t last = -1;
    double from = 0, step = _movie.nv > 1 ? (double)_movie.duration_ms / _movie.nv : 33;
    BOOL drained = NO;
    [NSThread setThreadPriority:0.2];
    dec = tgl_swdec_open(_movie.avcc, _movie.navcc, _maxMbs);
    for (;;) @autoreleasepool {
        double clock, t0, spent = 0;
        unsigned decoded = 0, skipped = 0;
        BOOL running, sought = NO;
        int late, r;
        [_lock lock];
        while (!_quit && _seekMs < 0 && (_queued >= _cap || _decodeDone)) [_lock wait];
        if (_quit) { [_lock unlock]; break; }
        if (_seekMs >= 0) {
            from = _seekMs;
            _seekMs = -1;
            _queued = 0;
            _decodeDone = NO;
            sought = YES;
        }
        clock = [self clockLocked];
        running = _running;
        if (!dec || !spare) { _broken = YES; _decodeDone = YES; [_lock unlock]; continue; }
        [_lock unlock];
        if (sought) {
            tgl_swdec_flush(dec);
            next = tgl_mp4_key_before(&_movie, (int64_t)from);
            drained = NO;
            last = -1;
            pace = TGL_PACE_ALL;
        }
        late = running && next < _movie.nv ? (int)(clock - _movie.v[next].pts_ms) : 0;
        if (late > TGL_PACE_JUMP_MS) {
            int k = tgl_mp4_key_before(&_movie, (int64_t)clock);
            if (k > next) {                            /* give up on what is over, go on from a key picture */
                tgl_swdec_flush(dec);
                skipped += (unsigned)(k - next);
                next = k;
                last = -1;
                late = (int)(clock - _movie.v[next].pts_ms);
            }
        }
        pace = tgl_soft_pace(late, pace);
        t0 = CACurrentMediaTime();
        if (next < _movie.nv) {
            const tgl_mp4_sample *s = &_movie.v[next++];
            int p = pace;
            if (s->pts_ms < from && p < TGL_PACE_NONREF) p = TGL_PACE_NONREF;     /* on the way to a seek target */
            r = tgl_swdec_send(dec, file + s->off, s->size, s->pts_ms, p);
            errors = r == TGL_OK ? 0 : errors + 1;
        } else {
            (void)tgl_swdec_send(dec, NULL, 0, 0, pace);
            drained = YES;
        }
        spent = CACurrentMediaTime() - t0;
        for (;;) {
            t0 = CACurrentMediaTime();
            r = tgl_swdec_receive(dec, spare);
            spent += CACurrentMediaTime() - t0;
            if (r != 1) break;
            got++;
            decoded++;
            if (last >= 0 && spare->pts - last > step * 1.6 && spare->pts >= from)
                skipped += (unsigned)((spare->pts - last) / step - 0.5);
            last = spare->pts;
            if (spare->pts + step <= from) continue;       /* before the seek target */
            [_lock lock];
            while (!_quit && _seekMs < 0 && _queued >= _cap) [_lock wait];
            if (!_quit && _seekMs < 0) {
                int at = (_head + _queued) % kQueued;
                tgl_swframe *swap = _ring[at];
                _ring[at] = spare;
                spare = swap;
                _queued++;
            }
            r = _quit || _seekMs >= 0;
            [_lock unlock];
            if (r) break;
        }
        [_lock lock];
        _decoded += decoded;
        _skipped += skipped;
        _decodeSeconds += spent;
        if (_seekMs < 0) {
            if (drained) _decodeDone = YES;
            if ((drained && !got) || (errors >= 30 && !got)) { _broken = YES; _decodeDone = YES; }
        }
        [_lock unlock];
    }
    tgl_swdec_close(dec);
    tgl_swframe_free(spare);
    [_lock lock];
    for (i = 0; i < kQueued; i++) { tgl_swframe_free(_ring[i]); _ring[i] = NULL; }
    [_lock unlock];
}

/* ---- the sound: requests run in order on the audio queue ---- */

- (unsigned)nextSoundSeq { @synchronized (self) { _soundOver = NO; _clockSound = nil; return ++_soundSeq; } }

- (void)soundFrom:(double)ms
{
    unsigned seq = [self nextSoundSeq];
    if (!_movie.na) return;
    _soundWanted = YES;
    _soundAskedHost = CACurrentMediaTime();
    dispatch_async(TGLAudioQueue(), ^{
        TGLSoftSound *s;
        [_sound close];
        _sound = nil;
        @synchronized (self) { if (seq != _soundSeq) return; }
        s = [[TGLSoftSound alloc] init];
        if ([s openWithMovie:&_movie data:_data from:ms]) _sound = s;
        @synchronized (self) {
            if (seq != _soundSeq) return;
            _clockSound = _sound;
            _soundOver = _sound == nil;
        }
    });
}

- (void)dropSound
{
    (void)[self nextSoundSeq];
    _soundWanted = NO;
    dispatch_async(TGLAudioQueue(), ^{
        [_sound close];
        _sound = nil;
    });
}

/* ---- controls ---- */

- (void)play
{
    double at;
    if (_running || _stopped) return;
    [_lock lock];
    at = _baseMs;
    _baseHost = CACurrentMediaTime();
    _running = YES;
    [_lock unlock];
    _endSent = NO;
    if (!_soundWanted) { [self soundFrom:at]; return; }
    _soundAskedHost = CACurrentMediaTime();
    {
        unsigned seq;
        @synchronized (self) { seq = _soundSeq; }
        dispatch_async(TGLAudioQueue(), ^{                  /* after the session activation queued by the owner */
            @synchronized (self) { if (seq != _soundSeq) return; }
            if (_sound && _sound->_paused) {
                _sound->_paused = NO;
                if (AudioQueueStart(_sound->_queue, NULL) != noErr) {         /* after an interruption: a new one */
                    [_sound close];
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (self->_running) [self soundFrom:[self position] * 1000.0];
                    });
                }
            }
        });
    }
}

- (void)pause
{
    unsigned seq;
    if (!_running) return;
    [_lock lock];
    _baseMs = [self clockLocked];
    _running = NO;
    [_lock unlock];
    @synchronized (self) { seq = _soundSeq; }
    dispatch_async(TGLAudioQueue(), ^{
        @synchronized (self) { if (seq != _soundSeq) return; }
        if (_sound && _sound->_queue) {
            _sound->_paused = YES;
            (void)AudioQueuePause(_sound->_queue);
        }
    });
}

- (void)seek:(NSTimeInterval)seconds
{
    double ms = seconds * 1000.0;
    if (_stopped) return;
    if (ms < 0) ms = 0;
    if (ms > _movie.duration_ms) ms = _movie.duration_ms;
    [_lock lock];
    _baseMs = ms;
    _baseHost = CACurrentMediaTime();
    _seekMs = ms;
    _queued = 0;
    _decodeDone = NO;
    [_lock signal];
    [_lock unlock];
    _wantPicture = YES;
    _endSent = NO;
    if (_running) [self soundFrom:ms];
    else [self dropSound];
}

- (void)stop
{
    unsigned frames, dropped;
    double seconds;
    if (_stopped) return;
    _stopped = YES;
    [_link invalidate];                 /* also lets go of the link's hold on this object */
    _link = nil;
    [self dropSound];
    [_lock lock];
    _quit = YES;
    _running = NO;
    frames = _decoded;
    dropped = _skipped;
    seconds = _decodeSeconds;
    [_lock signal];
    [_lock unlock];
    tgl_swframe_drop(_shown);
    _hasShown = NO;
    self.ready = nil;
    self.ended = nil;
    self.failed = nil;
    [[TGLDiagnostics shared] count:@"video.sw.frames" by:(NSInteger)frames];
    [[TGLDiagnostics shared] count:@"video.sw.ms" by:(NSInteger)(seconds * 1000.0)];
    [[TGLDiagnostics shared] count:@"video.sw.drop" by:(NSInteger)dropped];
}

- (void)memoryWarning
{
    [_lock lock];
    _cap = 1;
    [_lock unlock];
}

- (NSTimeInterval)position
{
    double ms;
    [_lock lock];
    ms = [self clockLocked];
    [_lock unlock];
    if (ms > _movie.duration_ms) ms = _movie.duration_ms;
    return ms > 0 ? ms / 1000.0 : 0;
}

- (NSTimeInterval)duration { return _movie.duration_ms / 1000.0; }

- (void)addView:(id<TGLSoftVideoView>)view
{
    [_views addObject:view];
    if (_hasShown) [view showFrame:_shown rotation:_movie.rotation];
}

/* ---- once a screen refresh: follow the sound, show what is due ---- */

- (void)step:(CADisplayLink *)link
{
    double now = CACurrentMediaTime(), sound = -1, clock;
    BOOL over = NO, changed = NO, done, broken;
    TGLSoftSound *run;
    @synchronized (self) { run = _clockSound; over = _soundOver; }
    if (run) {
        sound = [run positionMs];
        /* every buffer played and nothing left to feed: from here the pictures go on alone */
        over = over || (run->_next >= run->_count && run->_inFlight == 0);
    }
    [_lock lock];
    if (_running && _movie.na && !over) {
        if (sound >= 0) { _baseMs = sound; _baseHost = now; }
        else if (now - _soundAskedHost < 1.5) _baseHost = now;        /* wait for the sound to start */
    }
    clock = [self clockLocked];
    if (_queued && (_wantPicture || _ring[_head]->pts <= clock)) {
        int taken = 0;
        do {
            tgl_swframe *swap = _shown;
            _shown = _ring[_head];
            _ring[_head] = swap;
            _head = (_head + 1) % kQueued;
            _queued--;
            taken++;
        } while (_queued && _ring[_head]->pts <= clock);
        _skipped += (unsigned)(taken - 1);
        _wantPicture = NO;
        _hasShown = changed = YES;
        [_lock signal];
    }
    done = _decodeDone && !_queued && _seekMs < 0;
    broken = _broken;
    [_lock unlock];
    if (broken && !_announced) {
        void (^f)(void) = self.failed;
        _announced = YES;
        if (f) f();
        return;
    }
    if (changed && [UIApplication sharedApplication].applicationState != UIApplicationStateBackground)
        for (id<TGLSoftVideoView> v in [_views allObjects]) [v showFrame:_shown rotation:_movie.rotation];
    if (changed && !_announced) {
        void (^r)(void) = self.ready;
        _announced = YES;
        if (r) r();
        return;
    }
    if (_running && done && !_endSent && (!_movie.na || over) && clock + 50 >= _movie.duration_ms) {
        void (^e)(void) = self.ended;
        _endSent = YES;
        if (e) e();
    }
}

@end
