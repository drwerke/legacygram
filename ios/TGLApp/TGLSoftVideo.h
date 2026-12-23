/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSoftVideo: plays one video with the CPU decoder (tgl_swdec) when the hardware refuses it. Owned by TGLVideoPlayer, which keeps
 * the audio session and the states; views show it through TGLVideoSurface. Main thread API.
 *
 * The sound (AAC, decoded by the system in an Audio Queue, fed from memory) is the clock and is never touched; the pictures are
 * decoded on a low priority thread into a few buffers and, when late, the decoder leaves out what tgl_soft_pace says. */
#import <Foundation/Foundation.h>
#include "tgl_mp4.h"
#include "tgl_swdec.h"

@protocol TGLSoftVideoView <NSObject>
/* Main thread. rotation: 0, 90, 180, 270 clockwise. */
- (void)showFrame:(const tgl_swframe *)frame rotation:(int)rotation;
@end

@interface TGLSoftVideo : NSObject
/* nil when the file cannot be read or is beyond what the CPU of this device can keep up with. */
- (id)initWithData:(NSData *)file device:(tgl_vdev)device;
/* Exactly one of ready / failure comes first; ended comes each time the last picture and the sound are over. */
@property (nonatomic, copy) void (^ready)(void);
@property (nonatomic, copy) void (^ended)(void);
@property (nonatomic, copy) void (^failed)(void);
- (void)start;                      /* begins decoding; the picture and sound stand still until -play */
- (void)play;
- (void)pause;
- (void)seek:(NSTimeInterval)seconds;
- (void)stop;                       /* final: frees the pictures and the sound, reports the figures */
- (void)memoryWarning;
- (NSTimeInterval)position;
- (NSTimeInterval)duration;
- (void)addView:(id<TGLSoftVideoView>)view;       /* weakly held; gets the current picture at once */
@end
