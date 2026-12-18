/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLStatusTitleView: navigation bar title with an optional spinner at its left ("Connecting...", "Waiting for network...").
 * Main thread only. */
#import <UIKit/UIKit.h>

@interface TGLStatusTitleView : UIView
- (void)setText:(NSString *)text spinning:(BOOL)spinning;
/* Title text and spinner for the current connection state; `title` is shown when connected. */
- (void)showConnectionStateWithTitle:(NSString *)title;
@end
