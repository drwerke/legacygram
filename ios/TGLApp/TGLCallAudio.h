/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCallAudio: the sound card side of a call. It owns the audio session (PlayAndRecord, voice chat mode when the system has it) and ONE
 * voice-processing I/O unit (echo cancellation; a plain Remote I/O unit when the system has no voice processing), and moves samples between
 * that unit and the C engine (core/tgl_callaudio.h) through its lock-free rings: the callbacks never block, allocate or call Objective-C.
 * The unit is asked for 16 kHz mono (what the engine uses); when the hardware refuses, it works at 48, 44.1 or 8 kHz and converts with
 * core/tgl_resample.h on the audio thread.
 *
 * Everything that touches the session or the unit runs on TGLAudioQueue() (the one serial queue of the voice recorder and player), so the
 * methods below may be called from any thread except that queue. Earpiece is the default route; -setSpeakerOn: overrides it.
 * Events (interruption, route change, failure) are posted on the main thread as TGLCallAudioDidChangeNotification with the event number
 * under the key "event"; TGLCalls decides what a call does about them. */
#import <Foundation/Foundation.h>

typedef NS_ENUM(NSInteger, TGLCallAudioEvent) {
    TGLCallAudioEventInterruptionBegan = 1,          /* a phone call, an alarm, Siri: the unit was stopped */
    TGLCallAudioEventInterruptionEndedResume,        /* the system says we may continue: call -resume */
    TGLCallAudioEventInterruptionEndedNoResume,
    TGLCallAudioEventRouteChanged,                   /* headphones, Bluetooth or the dock: the unit was rebuilt, ask -externalRoute */
    TGLCallAudioEventFailed                          /* the unit could not be built or started */
};
extern NSString *const TGLCallAudioDidChangeNotification;

@interface TGLCallAudio : NSObject
+ (TGLCallAudio *)shared;
/* Starts (or keeps) the unit for this engine (a tgl_callaudio *, not retained: -stopAndWait must run before it is freed). Any thread. */
- (void)startWithEngine:(void *)engine rate:(int)rate;
- (void)stop;                                        /* asynchronous */
- (void)setRingback:(BOOL)on;                        /* the ringing tone in the caller's ear, while the other phone rings. Any thread, cheap to repeat */
- (void)stopAndWait;                                 /* returns when the unit is gone; never from the audio queue */
- (void)resume;                                      /* after an interruption that allowed it */
@property (nonatomic, assign) BOOL speakerOn;        /* YES: loudspeaker, NO: earpiece (headphones and Bluetooth win by themselves) */
@property (nonatomic, readonly) BOOL running;
@property (nonatomic, readonly) BOOL externalRoute;  /* headphones, Bluetooth, AirPlay, a dock */
/* The microphone delivered nothing but zeros for more than 3 s: on iOS 6 (no permission API) that is how a refusal looks. */
@property (nonatomic, readonly) BOOL inputLooksDead;
@end
