/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The camera of a video call: the front one when there is one (the 3GS has only the rear one), NV12 frames handed to the video
 * engine on a queue of its own, and a preview view. It runs only between -start and -stop (TGLCalls calls -stop when the app
 * leaves the foreground). Main thread, except the capture callback. */
#import <UIKit/UIKit.h>

@interface TGLCallCamera : NSObject
+ (TGLCallCamera *)shared;
+ (NSInteger)cameraCount;
- (void)start;
- (void)stop;
- (void)switchCamera;
@property (nonatomic, readonly) BOOL running;
@property (nonatomic, readonly, strong) UIView *preview;     /* nil while stopped */
/* Clockwise degrees the other side must turn our picture by; changes are reported to rotationChanged on the main thread. */
@property (nonatomic, readonly) int rotation;
@property (nonatomic, copy) void (^rotationChanged)(int rotation);
@end
