/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLVideoSurface: the moving picture of what TGLVideoPlayer is playing, whichever decoder does it (an AVPlayerLayer for the
 * hardware, OpenGL ES 2 for the CPU). The owner puts it on screen only while the current video is the one of that place. */
#import <UIKit/UIKit.h>

@interface TGLVideoSurface : UIView
/* fill: the picture covers the view (cropped), else it fits inside. round: clipped to the inscribed circle. */
- (id)initWithFrame:(CGRect)frame fill:(BOOL)fill round:(BOOL)round;
- (void)update;                /* call when the player changed (the surface does not observe) */
@end
