/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPinBar: the strip under the navigation bar with one pinned message; a tap shows it in the chat, the cross hides the strip
 * for us only. Main thread only. */
#import <UIKit/UIKit.h>

#define TGL_PIN_BAR_HEIGHT 44

@interface TGLPinBar : UIControl
@property (nonatomic, readonly) UIButton *closeButton;
/* index counts from the newest (0) of count pinned messages. */
- (void)setText:(NSString *)text index:(NSUInteger)index count:(NSUInteger)count;
@end
