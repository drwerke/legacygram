/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLRoundRecorder: records a round video message with AVCaptureSession and AVAssetWriter (hardware H.264 Baseline, AAC mono),
 * a square cut from the middle of the camera picture, at most 60 seconds. Upright; the front camera is mirrored in the preview
 * only. Main thread API, the delegate is called on the main thread. The reasons of an end are those of the voice recorder.
 * Anything that could take the app out of front (a call, resign active, background, an interruption) stops camera and microphone
 * at once and drops what was recorded. */
#import <UIKit/UIKit.h>
#import "TGLVoiceRecorder.h"
#import "TGLVideoPrep.h"

@class TGLRoundRecorder;
@protocol TGLRoundRecorderDelegate <NSObject>
- (void)roundRecorderDidStart:(TGLRoundRecorder *)recorder;
/* The finished video is the delegate's (its file too). */
- (void)roundRecorder:(TGLRoundRecorder *)recorder didFinishWithVideo:(TGLOutVideo *)video;
- (void)roundRecorder:(TGLRoundRecorder *)recorder didEndWithReason:(TGLVoiceRecorderEnd)reason;
@end

@interface TGLRoundRecorder : NSObject
+ (TGLRoundRecorder *)sharedRecorder;
+ (NSInteger)cameraCount;
@property (nonatomic, weak) id<TGLRoundRecorderDelegate> delegate;
@property (nonatomic, readonly) BOOL busy;
@property (nonatomic, readonly) NSInteger elapsedMs;
@property (nonatomic, readonly) BOOL limitReached;
/* The live picture (a square view with a round mask); nil while idle. */
@property (nonatomic, readonly, strong) UIView *preview;
- (BOOL)start;
- (void)finish;
- (void)cancelWithReason:(TGLVoiceRecorderEnd)reason;
- (void)switchCamera;
@end

/* What lies over the chat while recording: dimmed background, the round preview, the ring of the 60 seconds and, with two
 * cameras, the button that changes camera. */
@interface TGLRoundOverlay : UIView
- (id)initWithRecorder:(TGLRoundRecorder *)recorder;
- (void)setElapsedMs:(NSInteger)ms;
@end
