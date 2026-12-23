/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The other side's picture: an OpenGL ES 2 view that turns the decoder's YUV planes into RGB in a shader, rotated as the sender
 * says and fitted into its bounds. It pulls pictures from the video engine on a display link and draws nothing while the app is not
 * in front (GL in the background is fatal). Main thread. */
#import <UIKit/UIKit.h>

@interface TGLCallVideoView : UIView
@property (nonatomic, assign) BOOL drawing;       /* YES: look for new pictures */
@end
