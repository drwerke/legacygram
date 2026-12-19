/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLVoiceRecorder: records a voice message from the microphone (Audio Queue Services, 16 kHz mono int16) and encodes it with
 * core/tgl_voice.h while recording. Main thread API; the delegate is called on the main thread.
 *
 * Threads: the audio callback only copies the samples it is given and hands them to ONE serial queue; the encoder, the session and
 * the queue itself are touched on that queue only. Nothing is ever written to disk (no PCM, no OGG): the file exists in memory only,
 * is handed to the delegate in an NSMutableData the receiver wipes, and the encoder wipes what it holds when freed.
 *
 * The microphone is open ONLY between a successful -start and the end of -finish / -cancel. Anything that could leave the app (an
 * interruption such as a call, the application resigning active or entering the background, the media services being reset)
 * cancels the recording: it is thrown away, the microphone is closed and the audio session is given back, with the "notify others"
 * option so that music paused by us resumes. The category that was active before is restored. */
#import <Foundation/Foundation.h>

typedef NS_ENUM(NSInteger, TGLVoiceRecorderEnd) {
    TGLVoiceEndDone = 0,        /* delivered through -voiceRecorder:didFinishWithData: */
    TGLVoiceEndTooShort,        /* under about a second: nothing is sent, the screen shows a hint */
    TGLVoiceEndCancelled,       /* by the user (slide), by -cancel */
    TGLVoiceEndInterrupted,     /* call, background, media services reset: thrown away */
    TGLVoiceEndDenied,          /* the user did not allow the microphone */
    TGLVoiceEndNoMicrophone,    /* the device has no input (iPod touch / iPad without a headset) */
    TGLVoiceEndFailed,          /* the session or the queue could not be started (microphone in use) */
    TGLVoiceEndInCall           /* a call is in progress: the microphone belongs to it */
};

@class TGLVoiceRecorder;
@protocol TGLVoiceRecorderDelegate <NSObject>
/* The microphone is open and samples are being recorded (the red dot and the timer start now). */
- (void)voiceRecorderDidStart:(TGLVoiceRecorder *)recorder;
/* A complete file. `ogg` is yours: wipe it when done (TGLChats -sendVoiceData: does). `wave` is the 63-byte Telegram waveform. */
- (void)voiceRecorder:(TGLVoiceRecorder *)recorder didFinishWithData:(NSMutableData *)ogg durationMs:(NSInteger)ms waveform:(NSData *)wave;
/* Anything other than a finished file. Also called when -cancel was asked for (reason Cancelled), so the screen always gets an end. */
- (void)voiceRecorder:(TGLVoiceRecorder *)recorder didEndWithReason:(TGLVoiceRecorderEnd)reason;
@end

@interface TGLVoiceRecorder : NSObject
+ (TGLVoiceRecorder *)sharedRecorder;
@property (nonatomic, weak) id<TGLVoiceRecorderDelegate> delegate;
/* YES from -start until the end callback (the screen must not start another recording meanwhile). */
@property (nonatomic, readonly) BOOL busy;
/* Milliseconds recorded so far and the loudness of the last moments, 0..1 (cheap: two atomic reads). */
@property (nonatomic, readonly) NSInteger elapsedMs;
@property (nonatomic, readonly) float level;
/* YES when the recording reached the length limit (10 minutes): the screen should call -finish. */
@property (nonatomic, readonly) BOOL limitReached;
/* Begins: asks for the microphone permission where the system has that question (iOS 7 and later; on iOS 6 the system asks by
 * itself the first time the microphone is used), sets the session up and starts the queue. The answer is asynchronous:
 * -voiceRecorderDidStart: or the end callback. Returns NO (and calls nothing) when busy. */
- (BOOL)start;
/* Stops and delivers the file (or TooShort). If the start was not complete yet it is simply abandoned (Cancelled). */
- (void)finish;
/* Stops and throws everything away. */
- (void)cancelWithReason:(TGLVoiceRecorderEnd)reason;
@end
